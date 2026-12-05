#include "output/hdx-srt-sender.hpp"

#include "plugin-support.h"

#include <obs-module.h>
#include <obs.h>

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cstring>

namespace netdev {

namespace {

QString appendSrtLatency(const QString &rawUrl, int latencyMs)
{
    QString urlStr = rawUrl.trimmed();
    if (urlStr.isEmpty() || !urlStr.startsWith(QStringLiteral("srt://"), Qt::CaseInsensitive)) {
        return urlStr;
    }
    const int clamped = std::clamp(latencyMs, 20, 2000);
    if (urlStr.contains(QStringLiteral("latency="), Qt::CaseInsensitive)) {
        return urlStr;
    }
    const QChar sep = urlStr.contains(QLatin1Char('?')) ? QLatin1Char('&') : QLatin1Char('?');
    // FFmpeg libsrt expects latency in microseconds
    return urlStr + sep + QStringLiteral("latency=%1&mode=caller").arg(clamped * 1000);
}

struct LiveSrtSlot {
    obs_output_t *output = nullptr;
    obs_view_t *view = nullptr;
    video_t *viewVideo = nullptr;
    HdxOutputConfig config;
    QString effectiveUrl;
    QString lastError;
    bool running = false;

    void stop()
    {
        if (output) {
            if (obs_output_active(output)) {
                obs_output_stop(output);
            }
            obs_output_release(output);
            output = nullptr;
        }
        if (view) {
            obs_view_set_source(view, 0, nullptr);
            obs_view_remove(view);
            obs_view_destroy(view);
            view = nullptr;
            viewVideo = nullptr;
        }
        running = false;
    }

    bool start(HdxOutputChannel channel, const HdxOutputConfig &cfg, obs_source_t *explicitTarget, QString *errorOut)
    {
        stop();
        config = cfg;
        lastError.clear();

        const QString url = appendSrtLatency(cfg.srtUrl, cfg.srtLatencyMs);
        if (url.isEmpty()) {
            lastError = QStringLiteral("URL SRT vacia.");
            if (errorOut) *errorOut = lastError;
            return false;
        }
        effectiveUrl = url;

        const bool isDvi2 = (channel == HdxOutputChannel::Dvi2);
        obs_video_info baseOvi = {};
        if (!obs_get_video_info(&baseOvi)) {
            lastError = QStringLiteral("OBS no tiene contexto de video activo.");
            if (errorOut) *errorOut = lastError;
            return false;
        }

        video_t *videoToUse = obs_get_video();
        obs_source_t *ownedTarget = nullptr;
        obs_source_t *target = explicitTarget;
        if (!target && !cfg.sourceName.trimmed().isEmpty()) {
            ownedTarget = obs_get_source_by_name(cfg.sourceName.trimmed().toUtf8().constData());
            target = ownedTarget;
            if (!target) {
                lastError = QStringLiteral("Fuente OBS no encontrada: %1").arg(cfg.sourceName);
                if (errorOut) *errorOut = lastError;
                return false;
            }
        }

        if (target) {
            view = obs_view_create();
            obs_view_set_source(view, 0, target);
            obs_video_info viewOvi = baseOvi;
            if (isDvi2) {
                // DM642 #1 hardware limit: <= 1280x720 @ 30fps
                viewOvi.output_width = std::min<uint32_t>(baseOvi.output_width, 1280);
                viewOvi.output_height = std::min<uint32_t>(baseOvi.output_height, 720);
                viewOvi.fps_num = 30;
                viewOvi.fps_den = 1;
            }
            viewVideo = obs_view_add2(view, &viewOvi);
            if (!viewVideo) {
                if (ownedTarget) obs_source_release(ownedTarget);
                stop();
                lastError = QStringLiteral("No se pudo crear vista dedicada de video (obs_view_add2).");
                if (errorOut) *errorOut = lastError;
                return false;
            }
            videoToUse = viewVideo;
        }
        if (ownedTarget) {
            obs_source_release(ownedTarget);
        }

        obs_data_t *settings = obs_data_create();
        obs_data_set_string(settings, "url", url.toUtf8().constData());
        obs_data_set_string(settings, "format_name", "mpegts");
        obs_data_set_string(settings, "format_mime_type", "video/MP2T");
        obs_data_set_string(settings, "video_encoder", "libx264");
        obs_data_set_int(settings, "video_bitrate", std::clamp(cfg.bitrateKbps, 300, 20000));
        obs_data_set_int(settings, "gop_size", isDvi2 ? 30 : 50);

        if (isDvi2) {
            // DM642 #1 requires H.264 Baseline, 0 B-frames, 1 reference frame, <= 720p
            obs_data_set_string(settings, "video_settings",
                                "preset=ultrafast tune=zerolatency profile=baseline bf=0 refs=1 x264-params=bframes=0:ref=1:keyint=30:scenecut=0");
            if (!target && (baseOvi.output_width > 1280 || baseOvi.output_height > 720)) {
                obs_data_set_bool(settings, "rescale", true);
                obs_data_set_int(settings, "scale_width", 1280);
                obs_data_set_int(settings, "scale_height", 720);
            }
        } else {
            // DaVinci #2 (h264hpdec) supports Baseline/Main/High up to 1080p
            obs_data_set_string(settings, "video_settings",
                                "preset=ultrafast tune=zerolatency profile=main bf=0");
        }

        if (cfg.enableAudio && !isDvi2) {
            obs_data_set_string(settings, "audio_encoder", "aac");
            obs_data_set_int(settings, "audio_bitrate", std::clamp(cfg.audioBitrateKbps, 64, 256));
        } else {
            obs_data_set_string(settings, "audio_encoder", "");
            obs_data_set_int(settings, "audio_bitrate", 0);
        }

        const QString outName = isDvi2 ? QStringLiteral("PhoenixHDX_DVI2_SRT") : QStringLiteral("PhoenixHDX_DVI1_SRT");
        output = obs_output_create("ffmpeg_output", outName.toUtf8().constData(), settings, nullptr);
        obs_data_release(settings);

        if (!output) {
            stop();
            lastError = QStringLiteral("No se pudo crear ffmpeg_output en OBS Studio.");
            if (errorOut) *errorOut = lastError;
            return false;
        }

        obs_output_set_media(output, videoToUse, obs_get_audio());
        if (!obs_output_start(output)) {
            const char *obsErr = obs_output_get_last_error(output);
            lastError = obsErr && obsErr[0] ? QString::fromUtf8(obsErr)
                                            : QStringLiteral("No se pudo iniciar la salida SRT hacia %1").arg(url);
            stop();
            if (errorOut) *errorOut = lastError;
            return false;
        }

        running = true;
        obs_log(LOG_INFO, "[obs-network-device] Salida PhoenixHDX %s iniciada -> %s",
                isDvi2 ? "DVI 2" : "DVI 1", url.toUtf8().constData());
        return true;
    }

    QJsonObject toJson(const char *label) const
    {
        QJsonObject o;
        const bool active = output && obs_output_active(output);
        o.insert(QStringLiteral("channel"), QString::fromLatin1(label));
        o.insert(QStringLiteral("running"), active);
        o.insert(QStringLiteral("srtUrl"), effectiveUrl);
        o.insert(QStringLiteral("sourceName"), config.sourceName);
        o.insert(QStringLiteral("bitrateKbps"), config.bitrateKbps);
        o.insert(QStringLiteral("srtLatencyMs"), config.srtLatencyMs);
        if (!lastError.isEmpty()) {
            o.insert(QStringLiteral("lastError"), lastError);
        }
        return o;
    }
};

} // namespace

struct HdxOutputManager::Impl {
    mutable QMutex mutex;
    QString configPath;
    HdxManagerSettings settings;
    LiveSrtSlot dvi1;
    LiveSrtSlot dvi2;

    void load()
    {
        if (configPath.isEmpty()) return;
        QFile f(configPath);
        if (!f.open(QIODevice::ReadOnly)) return;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (!doc.isObject()) return;
        const QJsonObject o = doc.object();
        settings.hdxUrl = o.value(QStringLiteral("hdxUrl")).toString();
        settings.passwordOrToken = o.value(QStringLiteral("passwordOrToken")).toString();
        settings.dvi1SrtUrl = o.value(QStringLiteral("dvi1SrtUrl")).toString();
        settings.dvi2SrtUrl = o.value(QStringLiteral("dvi2SrtUrl")).toString();
        settings.dvi1BitrateKbps = o.value(QStringLiteral("dvi1BitrateKbps")).toInt(4000);
        settings.dvi2BitrateKbps = o.value(QStringLiteral("dvi2BitrateKbps")).toInt(2000);
        settings.srtLatencyMs = o.value(QStringLiteral("srtLatencyMs")).toInt(80);
        settings.enableAudio = o.value(QStringLiteral("enableAudio")).toBool(true);
    }

    void save() const
    {
        if (configPath.isEmpty()) return;
        QDir().mkpath(QFileInfo(configPath).absolutePath());
        QFile f(configPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
        QJsonObject o;
        o.insert(QStringLiteral("hdxUrl"), settings.hdxUrl);
        o.insert(QStringLiteral("passwordOrToken"), settings.passwordOrToken);
        o.insert(QStringLiteral("dvi1SrtUrl"), settings.dvi1SrtUrl);
        o.insert(QStringLiteral("dvi2SrtUrl"), settings.dvi2SrtUrl);
        o.insert(QStringLiteral("dvi1BitrateKbps"), settings.dvi1BitrateKbps);
        o.insert(QStringLiteral("dvi2BitrateKbps"), settings.dvi2BitrateKbps);
        o.insert(QStringLiteral("srtLatencyMs"), settings.srtLatencyMs);
        o.insert(QStringLiteral("enableAudio"), settings.enableAudio);
        f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    }
};

HdxOutputManager::HdxOutputManager() : m_impl(std::make_unique<Impl>()) {}
HdxOutputManager::~HdxOutputManager() = default;

HdxOutputManager &HdxOutputManager::instance()
{
    static HdxOutputManager inst;
    return inst;
}

void HdxOutputManager::initialize(const QString &configDir)
{
    QMutexLocker lk(&m_impl->mutex);
    m_impl->configPath = QDir(configDir).filePath(QStringLiteral("hdx-outputs.json"));
    m_impl->load();
}

void HdxOutputManager::shutdown()
{
    stopAll();
}

HdxManagerSettings HdxOutputManager::settings() const
{
    QMutexLocker lk(&m_impl->mutex);
    return m_impl->settings;
}

void HdxOutputManager::saveSettings(const HdxManagerSettings &s)
{
    QMutexLocker lk(&m_impl->mutex);
    m_impl->settings = s;
    m_impl->save();
}

bool HdxOutputManager::start(HdxOutputChannel channel, const HdxOutputConfig &cfg, QString *errorOut)
{
    QMutexLocker lk(&m_impl->mutex);
    LiveSrtSlot &slot = (channel == HdxOutputChannel::Dvi2) ? m_impl->dvi2 : m_impl->dvi1;
    return slot.start(channel, cfg, nullptr, errorOut);
}

void HdxOutputManager::stop(HdxOutputChannel channel)
{
    QMutexLocker lk(&m_impl->mutex);
    LiveSrtSlot &slot = (channel == HdxOutputChannel::Dvi2) ? m_impl->dvi2 : m_impl->dvi1;
    slot.stop();
}

void HdxOutputManager::stopAll()
{
    QMutexLocker lk(&m_impl->mutex);
    m_impl->dvi1.stop();
    m_impl->dvi2.stop();
}

bool HdxOutputManager::isRunning(HdxOutputChannel channel) const
{
    QMutexLocker lk(&m_impl->mutex);
    const LiveSrtSlot &slot = (channel == HdxOutputChannel::Dvi2) ? m_impl->dvi2 : m_impl->dvi1;
    return slot.output && obs_output_active(slot.output);
}

QJsonObject HdxOutputManager::statusJson() const
{
    QMutexLocker lk(&m_impl->mutex);
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("hdxUrl"), m_impl->settings.hdxUrl);
    o.insert(QStringLiteral("dvi1"), m_impl->dvi1.toJson("dvi1"));
    o.insert(QStringLiteral("dvi2"), m_impl->dvi2.toJson("dvi2"));
    return o;
}

// ============================================================================
// Dedicated Source/Scene Filter: "Enviar a PhoenixHDX (DVI 1 / DVI 2)"
// ============================================================================

namespace {

struct HdxOutputFilterCtx {
    obs_source_t *filterSource = nullptr;
    LiveSrtSlot slot;
    bool enabled = false;
};

const char *hdxFilterGetName(void *)
{
    return "Enviar a PhoenixHDX (DVI 1 / DVI 2)";
}

void hdxFilterApply(HdxOutputFilterCtx *ctx, obs_data_t *settings)
{
    if (!ctx || !settings) return;
    const bool enable = obs_data_get_bool(settings, "enabled");
    const bool isDvi2 = (obs_data_get_int(settings, "channel") == 2);
    const QString srtUrl = QString::fromUtf8(obs_data_get_string(settings, "srt_url")).trimmed();
    const int bitrate = static_cast<int>(obs_data_get_int(settings, "bitrate_kbps"));
    const int latency = static_cast<int>(obs_data_get_int(settings, "srt_latency_ms"));
    const bool audio = obs_data_get_bool(settings, "enable_audio");

    ctx->enabled = enable;
    if (!enable || srtUrl.isEmpty()) {
        ctx->slot.stop();
        return;
    }

    obs_source_t *parent = obs_filter_get_parent(ctx->filterSource);
    if (!parent) {
        return;
    }

    HdxOutputConfig cfg;
    cfg.srtUrl = srtUrl;
    cfg.bitrateKbps = bitrate > 0 ? bitrate : (isDvi2 ? 2000 : 4000);
    cfg.srtLatencyMs = latency > 0 ? latency : 80;
    cfg.enableAudio = audio;

    QString err;
    if (!ctx->slot.start(isDvi2 ? HdxOutputChannel::Dvi2 : HdxOutputChannel::Dvi1, cfg, parent, &err)) {
        obs_log(LOG_WARNING, "[obs-network-device] Filtro PhoenixHDX fallo al iniciar: %s", err.toUtf8().constData());
    }
}

void *hdxFilterCreate(obs_data_t *settings, obs_source_t *source)
{
    auto *ctx = new HdxOutputFilterCtx();
    ctx->filterSource = source;
    hdxFilterApply(ctx, settings);
    return ctx;
}

void hdxFilterDestroy(void *data)
{
    auto *ctx = static_cast<HdxOutputFilterCtx *>(data);
    ctx->slot.stop();
    delete ctx;
}

void hdxFilterUpdate(void *data, obs_data_t *settings)
{
    hdxFilterApply(static_cast<HdxOutputFilterCtx *>(data), settings);
}

void hdxFilterGetDefaults(obs_data_t *settings)
{
    obs_data_set_default_bool(settings, "enabled", false);
    obs_data_set_default_int(settings, "channel", 1);
    obs_data_set_default_int(settings, "bitrate_kbps", 3500);
    obs_data_set_default_int(settings, "srt_latency_ms", 80);
    obs_data_set_default_bool(settings, "enable_audio", true);
}

bool hdxFilterFetchClicked(obs_properties_t *, obs_property_t *, void *data)
{
    auto *ctx = static_cast<HdxOutputFilterCtx *>(data);
    if (!ctx || !ctx->filterSource) return false;
    obs_data_t *s = obs_source_get_settings(ctx->filterSource);
    const QString hdxUrl = QString::fromUtf8(obs_data_get_string(s, "hdx_url"));
    const QString secret = QString::fromUtf8(obs_data_get_string(s, "hdx_secret"));
    const bool isDvi2 = (obs_data_get_int(s, "channel") == 2);
    const HdxRxInfo info = HdxClient::fetchRxInfo(hdxUrl, secret, 5000);
    if (info.ok) {
        const QString url = isDvi2 ? info.dvi2SrtUrl : info.dvi1SrtUrl;
        if (!url.isEmpty()) {
            obs_data_set_string(s, "srt_url", url.toUtf8().constData());
        }
        obs_data_set_int(s, "srt_latency_ms", info.srtLatencyMs);
    }
    obs_data_release(s);
    return true;
}

obs_properties_t *hdxFilterGetProperties(void *data)
{
    obs_properties_t *props = obs_properties_create();
    obs_properties_add_bool(props, "enabled", "Activar envio SRT a PhoenixHDX");
    obs_property_t *ch = obs_properties_add_list(props, "channel", "Salida destino", OBS_COMBO_TYPE_LIST,
                                                 OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(ch, "DVI 1 (DaVinci #2 - hasta 1080p + AAC)", 1);
    obs_property_list_add_int(ch, "DVI 2 (DM642 #1 - 720p Baseline 1-ref)", 2);
    obs_properties_add_text(props, "hdx_url", "IP / URL PhoenixHDX (para autocompletar)", OBS_TEXT_DEFAULT);
    obs_properties_add_text(props, "hdx_secret", "Clave admin o Token Bearer HDX", OBS_TEXT_PASSWORD);
    obs_properties_add_button2(props, "fetch_rx", "Consultar URLs (/api/v1/rx)", hdxFilterFetchClicked, data);
    obs_properties_add_text(props, "srt_url", "URL SRT destino", OBS_TEXT_DEFAULT);
    obs_properties_add_int(props, "bitrate_kbps", "Bitrate video (kbps)", 500, 15000, 250);
    obs_properties_add_int(props, "srt_latency_ms", "Latencia SRT (ms)", 20, 1000, 10);
    obs_properties_add_bool(props, "enable_audio", "Enviar audio AAC (solo DVI 1)");
    return props;
}

void hdxFilterVideoRender(void *data, gs_effect_t *)
{
    auto *ctx = static_cast<HdxOutputFilterCtx *>(data);
    obs_source_skip_video_filter(ctx->filterSource);
}

} // namespace

void registerHdxOutputFilter()
{
    obs_source_info info = {};
    info.id = "hdx_output_filter";
    info.type = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_VIDEO;
    info.get_name = hdxFilterGetName;
    info.create = hdxFilterCreate;
    info.destroy = hdxFilterDestroy;
    info.update = hdxFilterUpdate;
    info.get_defaults = hdxFilterGetDefaults;
    info.get_properties = hdxFilterGetProperties;
    info.video_render = hdxFilterVideoRender;
    obs_register_source(&info);
}

} // namespace netdev
