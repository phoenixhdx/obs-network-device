#include "output/hdx-srt-sender.hpp"

#include "plugin-support.h"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QUrl>

#include <algorithm>
#include <map>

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
    return urlStr + sep + QStringLiteral("latency=%1&mode=caller").arg(clamped * 1000);
}

QString slotKey(const QString &deviceId, HdxOutputChannel ch)
{
    return deviceId + (ch == HdxOutputChannel::Dvi2 ? QStringLiteral(":dvi2") : QStringLiteral(":dvi1"));
}

struct LiveSrtSlot {
    obs_output_t *output = nullptr;
    obs_view_t *view = nullptr;
    video_t *viewVideo = nullptr;
    HdxOutputConfig config;
    QString effectiveUrl;
    QString lastError;
    bool running = false;

    ~LiveSrtSlot() { stop(); }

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

    bool start(const QString &tag, HdxOutputChannel channel, const HdxOutputConfig &cfg, obs_source_t *explicitTarget,
               QString *errorOut)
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
            obs_data_set_string(settings, "video_settings",
                                "preset=ultrafast tune=zerolatency profile=baseline bf=0 refs=1 x264-params=bframes=0:ref=1:keyint=30:scenecut=0");
            if (!target && (baseOvi.output_width > 1280 || baseOvi.output_height > 720)) {
                obs_data_set_bool(settings, "rescale", true);
                obs_data_set_int(settings, "scale_width", 1280);
                obs_data_set_int(settings, "scale_height", 720);
            }
        } else {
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

        const QString outName = QStringLiteral("PhoenixHDX_%1_%2").arg(tag, isDvi2 ? QStringLiteral("DVI2") : QStringLiteral("DVI1"));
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
        obs_log(LOG_INFO, "[obs-network-device] Salida PhoenixHDX [%s] %s iniciada -> %s",
                tag.toUtf8().constData(), isDvi2 ? "DVI 2" : "DVI 1", url.toUtf8().constData());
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

QJsonObject profileToJson(const HdxDeviceProfile &p)
{
    QJsonObject o;
    o.insert(QStringLiteral("id"), p.id);
    o.insert(QStringLiteral("name"), p.name);
    o.insert(QStringLiteral("hdxUrl"), p.hdxUrl);
    o.insert(QStringLiteral("passwordOrToken"), p.passwordOrToken);
    o.insert(QStringLiteral("onvifServiceUrl"), p.onvifServiceUrl);
    o.insert(QStringLiteral("dvi1SrtUrl"), p.dvi1SrtUrl);
    o.insert(QStringLiteral("dvi1SourceName"), p.dvi1SourceName);
    o.insert(QStringLiteral("dvi1BitrateKbps"), p.dvi1BitrateKbps);
    o.insert(QStringLiteral("dvi2SrtUrl"), p.dvi2SrtUrl);
    o.insert(QStringLiteral("dvi2SourceName"), p.dvi2SourceName);
    o.insert(QStringLiteral("dvi2BitrateKbps"), p.dvi2BitrateKbps);
    o.insert(QStringLiteral("srtLatencyMs"), p.srtLatencyMs);
    o.insert(QStringLiteral("enableAudio"), p.enableAudio);
    o.insert(QStringLiteral("obsCameraSourceName"), p.obsCameraSourceName);
    o.insert(QStringLiteral("obsPcSourceName"), p.obsPcSourceName);
    o.insert(QStringLiteral("obsAudioSourceName"), p.obsAudioSourceName);
    return o;
}

HdxDeviceProfile profileFromJson(const QJsonObject &o)
{
    HdxDeviceProfile p;
    p.id = o.value(QStringLiteral("id")).toString();
    p.name = o.value(QStringLiteral("name")).toString();
    p.hdxUrl = o.value(QStringLiteral("hdxUrl")).toString();
    p.passwordOrToken = o.value(QStringLiteral("passwordOrToken")).toString();
    p.onvifServiceUrl = o.value(QStringLiteral("onvifServiceUrl")).toString();
    p.dvi1SrtUrl = o.value(QStringLiteral("dvi1SrtUrl")).toString();
    p.dvi1SourceName = o.value(QStringLiteral("dvi1SourceName")).toString();
    p.dvi1BitrateKbps = o.value(QStringLiteral("dvi1BitrateKbps")).toInt(4000);
    p.dvi2SrtUrl = o.value(QStringLiteral("dvi2SrtUrl")).toString();
    p.dvi2SourceName = o.value(QStringLiteral("dvi2SourceName")).toString();
    p.dvi2BitrateKbps = o.value(QStringLiteral("dvi2BitrateKbps")).toInt(2000);
    p.srtLatencyMs = o.value(QStringLiteral("srtLatencyMs")).toInt(80);
    p.enableAudio = o.value(QStringLiteral("enableAudio")).toBool(true);
    p.obsCameraSourceName = o.value(QStringLiteral("obsCameraSourceName")).toString();
    p.obsPcSourceName = o.value(QStringLiteral("obsPcSourceName")).toString();
    p.obsAudioSourceName = o.value(QStringLiteral("obsAudioSourceName")).toString();
    if (p.id.isEmpty()) {
        p.id = HdxOutputManager::makeDeviceId(!p.name.isEmpty() ? p.name : p.hdxUrl);
    }
    if (p.name.isEmpty()) {
        p.name = p.hdxUrl.isEmpty() ? p.id : QUrl(HdxClient::normalizeBaseUrl(p.hdxUrl)).host();
    }
    return p;
}

} // namespace

struct HdxOutputManager::Impl {
    mutable QMutex mutex;
    QString configPath;
    QList<HdxDeviceProfile> devices;
    std::map<QString, std::unique_ptr<LiveSrtSlot>> slotsMap;

    void load()
    {
        if (configPath.isEmpty()) return;
        QFile f(configPath);
        if (!f.open(QIODevice::ReadOnly)) return;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (!doc.isObject()) return;
        const QJsonObject root = doc.object();
        devices.clear();
        if (root.contains(QStringLiteral("devices")) && root.value(QStringLiteral("devices")).isArray()) {
            const QJsonArray arr = root.value(QStringLiteral("devices")).toArray();
            for (const QJsonValue v : arr) {
                if (v.isObject()) {
                    devices.append(profileFromJson(v.toObject()));
                }
            }
        } else if (root.contains(QStringLiteral("hdxUrl")) || root.contains(QStringLiteral("dvi1SrtUrl"))) {
            // Migrate legacy single-HDX config
            devices.append(profileFromJson(root));
        }
    }

    void save() const
    {
        if (configPath.isEmpty()) return;
        QDir().mkpath(QFileInfo(configPath).absolutePath());
        QFile f(configPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
        QJsonArray arr;
        for (const auto &d : devices) {
            arr.append(profileToJson(d));
        }
        QJsonObject root;
        root.insert(QStringLiteral("devices"), arr);
        f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    }

    LiveSrtSlot *findSlot(const QString &deviceId, HdxOutputChannel ch) const
    {
        const auto it = slotsMap.find(slotKey(deviceId, ch));
        return it != slotsMap.end() ? it->second.get() : nullptr;
    }

    LiveSrtSlot &getOrCreateSlot(const QString &deviceId, HdxOutputChannel ch)
    {
        const QString k = slotKey(deviceId, ch);
        auto &ptr = slotsMap[k];
        if (!ptr) {
            ptr = std::make_unique<LiveSrtSlot>();
        }
        return *ptr;
    }
};

HdxOutputManager::HdxOutputManager() : m_impl(std::make_unique<Impl>()) {}
HdxOutputManager::~HdxOutputManager() = default;

HdxOutputManager &HdxOutputManager::instance()
{
    static HdxOutputManager inst;
    return inst;
}

QString HdxOutputManager::makeDeviceId(const QString &nameOrUrl)
{
    QString raw = nameOrUrl.trimmed().toLower();
    if (raw.startsWith(QStringLiteral("http://")) || raw.startsWith(QStringLiteral("https://"))) {
        const QUrl u(raw);
        if (!u.host().isEmpty()) raw = u.host();
    }
    QString out;
    for (const QChar c : raw) {
        if (c.isLetterOrNumber() || c == QLatin1Char('-') || c == QLatin1Char('_')) {
            out.append(c);
        } else if (!out.isEmpty() && !out.endsWith(QLatin1Char('_'))) {
            out.append(QLatin1Char('_'));
        }
    }
    while (out.endsWith(QLatin1Char('_'))) out.chop(1);
    return out.isEmpty() ? QStringLiteral("hdx_default") : (QStringLiteral("hdx_") + out);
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

QList<HdxDeviceProfile> HdxOutputManager::devices() const
{
    QMutexLocker lk(&m_impl->mutex);
    return m_impl->devices;
}

bool HdxOutputManager::findDevice(const QString &idOrNameOrUrl, HdxDeviceProfile &out) const
{
    QMutexLocker lk(&m_impl->mutex);
    const QString q = idOrNameOrUrl.trimmed();
    if (m_impl->devices.isEmpty()) return false;
    if (q.isEmpty()) {
        out = m_impl->devices.first();
        return true;
    }
    const QString normUrl = HdxClient::normalizeBaseUrl(q);
    for (const auto &d : m_impl->devices) {
        if (d.id.compare(q, Qt::CaseInsensitive) == 0 ||
            d.name.compare(q, Qt::CaseInsensitive) == 0 ||
            HdxClient::normalizeBaseUrl(d.hdxUrl).compare(normUrl, Qt::CaseInsensitive) == 0) {
            out = d;
            return true;
        }
    }
    return false;
}

QString HdxOutputManager::upsertDevice(const HdxDeviceProfile &profile)
{
    QMutexLocker lk(&m_impl->mutex);
    HdxDeviceProfile p = profile;
    if (p.id.isEmpty()) {
        p.id = makeDeviceId(!p.hdxUrl.isEmpty() ? p.hdxUrl : p.name);
    }
    if (p.name.isEmpty()) {
        const QString h = QUrl(HdxClient::normalizeBaseUrl(p.hdxUrl)).host();
        p.name = h.isEmpty() ? p.id : h;
    }
    for (int i = 0; i < m_impl->devices.size(); ++i) {
        if (m_impl->devices[i].id == p.id ||
            (!p.hdxUrl.isEmpty() &&
             HdxClient::normalizeBaseUrl(m_impl->devices[i].hdxUrl) == HdxClient::normalizeBaseUrl(p.hdxUrl))) {
            p.id = m_impl->devices[i].id;
            m_impl->devices[i] = p;
            m_impl->save();
            return p.id;
        }
    }
    m_impl->devices.append(p);
    m_impl->save();
    return p.id;
}

static void removeObsSourceEverywhere(const QString &sourceName)
{
    if (sourceName.trimmed().isEmpty()) return;
    obs_source_t *target = obs_get_source_by_name(sourceName.toUtf8().constData());
    if (!target) return;

    struct RemoveCtx {
        obs_source_t *target = nullptr;
    } rctx{target};

    obs_enum_scenes(
        [](void *param, obs_source_t *sceneSrc) -> bool {
            auto *rc = static_cast<RemoveCtx *>(param);
            obs_scene_t *scene = obs_scene_from_source(sceneSrc);
            if (!scene) return true;
            obs_scene_enum_items(
                scene,
                [](obs_scene_t *, obs_sceneitem_t *item, void *p2) -> bool {
                    auto *rc2 = static_cast<RemoveCtx *>(p2);
                    if (obs_sceneitem_get_source(item) == rc2->target) {
                        obs_sceneitem_remove(item);
                    }
                    return true;
                },
                rc);
            return true;
        },
        &rctx);

    obs_source_remove(target);
    obs_source_release(target);
}

static bool createOrUpdateObsSourceInCurrentScene(const char *sourceId, const QString &sourceName, obs_data_t *settings)
{
    if (sourceName.trimmed().isEmpty() || !settings) return false;
    obs_source_t *existing = obs_get_source_by_name(sourceName.toUtf8().constData());
    if (existing) {
        obs_source_update(existing, settings);
        obs_source_release(existing);
        return true;
    }
    obs_source_t *created = obs_source_create(sourceId, sourceName.toUtf8().constData(), settings, nullptr);
    if (!created) return false;
    obs_source_t *sceneSrc = obs_frontend_get_current_scene();
    if (sceneSrc) {
        obs_scene_t *scene = obs_scene_from_source(sceneSrc);
        if (scene) {
            obs_scene_add(scene, created);
        }
        obs_source_release(sceneSrc);
    }
    obs_source_release(created);
    return true;
}

void HdxOutputManager::removeDevice(const QString &deviceId)
{
    QString camName, pcName, audName;
    {
        QMutexLocker lk(&m_impl->mutex);
        if (auto *s1 = m_impl->findSlot(deviceId, HdxOutputChannel::Dvi1)) s1->stop();
        if (auto *s2 = m_impl->findSlot(deviceId, HdxOutputChannel::Dvi2)) s2->stop();
        m_impl->slotsMap.erase(slotKey(deviceId, HdxOutputChannel::Dvi1));
        m_impl->slotsMap.erase(slotKey(deviceId, HdxOutputChannel::Dvi2));
        for (int i = 0; i < m_impl->devices.size(); ++i) {
            if (m_impl->devices[i].id == deviceId) {
                camName = m_impl->devices[i].obsCameraSourceName;
                pcName = m_impl->devices[i].obsPcSourceName;
                audName = m_impl->devices[i].obsAudioSourceName;
                m_impl->devices.removeAt(i);
                break;
            }
        }
        m_impl->save();
    }
    // Remove all OBS sources created for this HDX so they vanish from scene & Audio Mixer
    removeObsSourceEverywhere(camName);
    removeObsSourceEverywhere(pcName);
    removeObsSourceEverywhere(audName);
}

QJsonObject HdxOutputManager::provisionInObs(const QString &deviceId)
{
    QJsonObject out;
    HdxDeviceProfile p;
    if (!findDevice(deviceId, p)) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("Equipo PhoenixHDX no encontrado."));
        return out;
    }

    const HdxFullProfile fp = HdxClient::fetchFullProfile(p.hdxUrl, p.passwordOrToken, 5000);
    if (!fp.ok) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), fp.error);
        return out;
    }

    if (!fp.rx.dvi1SrtUrl.isEmpty()) p.dvi1SrtUrl = fp.rx.dvi1SrtUrl;
    if (!fp.rx.dvi2SrtUrl.isEmpty()) p.dvi2SrtUrl = fp.rx.dvi2SrtUrl;
    if (fp.rx.srtLatencyMs > 0) p.srtLatencyMs = fp.rx.srtLatencyMs;
    const QString onvifUrl = !p.onvifServiceUrl.isEmpty() ? p.onvifServiceUrl : fp.onvifServiceUrl;
    if (p.onvifServiceUrl.isEmpty()) p.onvifServiceUrl = onvifUrl;

    QJsonArray createdList;

    // 1) EagleEye ONVIF Camera (Video + PTZ + Audio in OBS Mixer)
    if (!fp.cameraRtspUrl.isEmpty()) {
        const QString camName = QStringLiteral("%1 · Camara EagleEye").arg(p.name);
        QString mediaUrl = onvifUrl;
        mediaUrl.replace(QStringLiteral("/onvif/device_service"), QStringLiteral("/onvif/media_service"));
        QString ptzUrl = onvifUrl;
        ptzUrl.replace(QStringLiteral("/onvif/device_service"), QStringLiteral("/onvif/ptz_service"));
        obs_data_t *s = obs_data_create();
        obs_data_set_string(s, "device_name", camName.toUtf8().constData());
        obs_data_set_string(s, "device_service_url", onvifUrl.toUtf8().constData());
        obs_data_set_string(s, "media_service_url", mediaUrl.toUtf8().constData());
        obs_data_set_string(s, "ptz_service_url", ptzUrl.toUtf8().constData());
        obs_data_set_string(s, "profile_token", "Profile_cam_main");
        obs_data_set_string(s, "rtsp_uri", fp.cameraRtspUrl.toUtf8().constData());
        obs_data_set_string(s, "rtsp_transport", "tcp");
        obs_data_set_string(s, "latency_mode", "ultra");
        obs_data_set_bool(s, "low_latency", true);
        // Keep audio disabled on EagleEye video source so ffmpeg_source uses allowed_media_types=video
        // (~55ms latency instead of ~150ms A/V sync buffer); HDX audio is provisioned as its own source.
        obs_data_set_bool(s, "enable_audio", false);
        obs_data_set_bool(s, "has_ptz", true);
        obs_data_set_bool(s, "auto_reconnect", true);
        if (createOrUpdateObsSourceInCurrentScene("network_device_source", camName, s)) {
            p.obsCameraSourceName = camName;
            createdList.append(camName);
        }
        obs_data_release(s);
    }

    // 2) Capturadora DVI-In (/api/v1/av/pc)
    if (fp.pcCaptureEnabled && !fp.pcCaptureRtspUrl.isEmpty()) {
        const QString pcName = QStringLiteral("%1 · Capturadora DVI-In").arg(p.name);
        obs_data_t *s = obs_data_create();
        obs_data_set_string(s, "device_name", pcName.toUtf8().constData());
        obs_data_set_string(s, "rtsp_uri", fp.pcCaptureRtspUrl.toUtf8().constData());
        obs_data_set_string(s, "rtsp_transport", "tcp");
        obs_data_set_string(s, "latency_mode", "ultra");
        obs_data_set_bool(s, "low_latency", true);
        obs_data_set_bool(s, "enable_audio", false);
        obs_data_set_bool(s, "has_ptz", false);
        obs_data_set_bool(s, "auto_reconnect", true);
        if (createOrUpdateObsSourceInCurrentScene("network_device_source", pcName, s)) {
            p.obsPcSourceName = pcName;
            createdList.append(pcName);
        }
        obs_data_release(s);
    }

    // 3) Dedicated HDX Microphones audio source (/api/v1/av/audio -> OBS Audio Mixer)
    if (!fp.audioRtspUrl.isEmpty()) {
        const QString audName = QStringLiteral("%1 · Microfonos HDX").arg(p.name);
        obs_data_t *s = obs_data_create();
        obs_data_set_bool(s, "is_local_file", false);
        obs_data_set_string(s, "input", fp.audioRtspUrl.toUtf8().constData());
        obs_data_set_int(s, "buffering_mb", 0);
        obs_data_set_bool(s, "hw_decode", false);
        obs_data_set_bool(s, "restart_on_activate", true);
        if (createOrUpdateObsSourceInCurrentScene("ffmpeg_source", audName, s)) {
            p.obsAudioSourceName = audName;
            createdList.append(audName);
        }
        obs_data_release(s);
    }

    upsertDevice(p);

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("deviceId"), p.id);
    out.insert(QStringLiteral("createdSources"), createdList);
    out.insert(QStringLiteral("cameraRtspUrl"), fp.cameraRtspUrl);
    out.insert(QStringLiteral("pcCaptureEnabled"), fp.pcCaptureEnabled);
    out.insert(QStringLiteral("pcCaptureRtspUrl"), fp.pcCaptureRtspUrl);
    out.insert(QStringLiteral("audioRtspUrl"), fp.audioRtspUrl);
    out.insert(QStringLiteral("dvi1SrtUrl"), p.dvi1SrtUrl);
    out.insert(QStringLiteral("dvi2SrtUrl"), p.dvi2SrtUrl);
    out.insert(QStringLiteral("dvi2Enabled"), fp.rx.dvi2Enabled);
    if (!fp.audioMatrix.isEmpty()) {
        out.insert(QStringLiteral("audioMatrix"), fp.audioMatrix);
    }
    return out;
}

bool HdxOutputManager::start(const QString &deviceId, HdxOutputChannel channel, const HdxOutputConfig &cfg,
                             QString *errorOut)
{
    QMutexLocker lk(&m_impl->mutex);
    const QString id = deviceId.isEmpty() ? QStringLiteral("hdx_default") : deviceId;
    LiveSrtSlot &slot = m_impl->getOrCreateSlot(id, channel);
    return slot.start(id, channel, cfg, nullptr, errorOut);
}

void HdxOutputManager::stop(const QString &deviceId, HdxOutputChannel channel)
{
    QMutexLocker lk(&m_impl->mutex);
    if (auto *s = m_impl->findSlot(deviceId, channel)) {
        s->stop();
    }
}

void HdxOutputManager::stopDevice(const QString &deviceId)
{
    QMutexLocker lk(&m_impl->mutex);
    if (auto *s1 = m_impl->findSlot(deviceId, HdxOutputChannel::Dvi1)) s1->stop();
    if (auto *s2 = m_impl->findSlot(deviceId, HdxOutputChannel::Dvi2)) s2->stop();
}

void HdxOutputManager::stopAll()
{
    QMutexLocker lk(&m_impl->mutex);
    for (auto &kv : m_impl->slotsMap) {
        if (kv.second) kv.second->stop();
    }
}

bool HdxOutputManager::isRunning(const QString &deviceId, HdxOutputChannel channel) const
{
    QMutexLocker lk(&m_impl->mutex);
    const auto *s = m_impl->findSlot(deviceId, channel);
    return s && s->output && obs_output_active(s->output);
}

QJsonObject HdxOutputManager::statusJson() const
{
    QMutexLocker lk(&m_impl->mutex);
    QJsonArray devArr;
    int activeCount = 0;
    for (const auto &d : m_impl->devices) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), d.id);
        o.insert(QStringLiteral("name"), d.name);
        o.insert(QStringLiteral("hdxUrl"), d.hdxUrl);
        const auto *s1 = m_impl->findSlot(d.id, HdxOutputChannel::Dvi1);
        const auto *s2 = m_impl->findSlot(d.id, HdxOutputChannel::Dvi2);
        QJsonObject j1 = s1 ? s1->toJson("dvi1") : QJsonObject{{QStringLiteral("channel"), QStringLiteral("dvi1")}, {QStringLiteral("running"), false}, {QStringLiteral("srtUrl"), d.dvi1SrtUrl}, {QStringLiteral("sourceName"), d.dvi1SourceName}};
        QJsonObject j2 = s2 ? s2->toJson("dvi2") : QJsonObject{{QStringLiteral("channel"), QStringLiteral("dvi2")}, {QStringLiteral("running"), false}, {QStringLiteral("srtUrl"), d.dvi2SrtUrl}, {QStringLiteral("sourceName"), d.dvi2SourceName}};
        if (j1.value(QStringLiteral("running")).toBool()) activeCount++;
        if (j2.value(QStringLiteral("running")).toBool()) activeCount++;
        o.insert(QStringLiteral("dvi1"), j1);
        o.insert(QStringLiteral("dvi2"), j2);
        devArr.append(o);
    }

    QJsonObject out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("deviceCount"), devArr.size());
    out.insert(QStringLiteral("activeOutputs"), activeCount);
    out.insert(QStringLiteral("devices"), devArr);
    return out;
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
    const QString tag = QString::fromUtf8(obs_source_get_name(parent));
    if (!ctx->slot.start(tag, isDvi2 ? HdxOutputChannel::Dvi2 : HdxOutputChannel::Dvi1, cfg, parent, &err)) {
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
