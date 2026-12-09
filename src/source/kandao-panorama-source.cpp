#include "kandao-panorama-source.hpp"

#include "core/kandao-panorama-hub.hpp"
#include "core/sync-overlay-state.hpp"
#include "core/zero-latency-rtsp-reader.hpp"

#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <obs-module.h>
#include <util/platform.h>

#include <QEventLoop>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr int kDirectReaderWidth = 1280;
constexpr int kDirectReaderHeight = 720;

// OBS effect shader (translated automatically to Metal / D3D11 / GLSL by libobs).
// Performs the exact equirectangular dual-fisheye stitch of FisheyeStitcher on GPU,
// including flip180, mirrorH, and horizontal yaw centering.
constexpr const char *kStitchEffectSource = R"(
uniform float4x4 ViewProj;
uniform texture2d tex_left;
uniform texture2d tex_right;

uniform float2 size1;
uniform float2 size2;
uniform float2 center1;
uniform float2 center2;
uniform float radius1;
uniform float radius2;
uniform float roll1;
uniform float roll2;
uniform float half_fov;
uniform float yaw_off;
uniform float half_blend;
uniform float lat_top;
uniform float lat_bottom;
uniform float invert_x;
uniform float invert_y;

sampler_state linearClamp {
    Filter   = Linear;
    AddressU = Clamp;
    AddressV = Clamp;
};

struct VertData {
    float4 pos : POSITION;
    float2 uv  : TEXCOORD0;
};

VertData VSDefault(VertData v_in)
{
    VertData v_out;
    v_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);
    v_out.uv  = v_in.uv;
    return v_out;
}

float4 PSStitch(VertData v_in) : TARGET
{
    float u = (invert_x > 0.5) ? (1.0 - v_in.uv.x) : v_in.uv.x;
    float v = (invert_y > 0.5) ? (1.0 - v_in.uv.y) : v_in.uv.y;

    float lat = lat_top + v * (lat_bottom - lat_top);
    float cosLat = cos(lat);
    float sinLat = sin(lat);

    float lon = (u * 6.28318530718) - 3.14159265359 + yaw_off;
    float x = cosLat * sin(lon);
    float y = sinLat;
    float z = cosLat * cos(lon);

    // Lens 1 (+Z)
    float theta1 = acos(clamp(z, -1.0, 1.0));
    float rho1 = (theta1 / half_fov) * radius1;
    float phi1 = atan2(y, x) + roll1;
    float2 uv1 = float2(
        (center1.x + rho1 * cos(phi1)) / size1.x,
        (center1.y - rho1 * sin(phi1)) / size1.y
    );
    bool valid1 = (theta1 <= half_fov) &&
                  (uv1.x >= 0.0) && (uv1.x <= 1.0) &&
                  (uv1.y >= 0.0) && (uv1.y <= 1.0);

    // Lens 2 (-Z)
    float theta2 = acos(clamp(-z, -1.0, 1.0));
    float rho2 = (theta2 / half_fov) * radius2;
    float phi2 = atan2(y, -x) + roll2;
    float2 uv2 = float2(
        (center2.x + rho2 * cos(phi2)) / size2.x,
        (center2.y - rho2 * sin(phi2)) / size2.y
    );
    bool valid2 = (theta2 <= half_fov) &&
                  (uv2.x >= 0.0) && (uv2.x <= 1.0) &&
                  (uv2.y >= 0.0) && (uv2.y <= 1.0);

    float4 c1 = tex_left.Sample(linearClamp, saturate(uv1));
    float4 c2 = tex_right.Sample(linearClamp, saturate(uv2));

    if (valid1 && valid2) {
        float t = saturate(((theta2 - theta1) + half_blend) / max(0.0001, 2.0 * half_blend));
        float w1 = t * t * (3.0 - 2.0 * t);
        return float4(lerp(c2.rgb, c1.rgb, w1), 1.0);
    }
    if (valid1) {
        return float4(c1.rgb, 1.0);
    }
    if (valid2) {
        return float4(c2.rgb, 1.0);
    }
    return float4(0.0, 0.0, 0.0, 1.0);
}

technique Draw
{
    pass
    {
        vertex_shader = VSDefault(v_in);
        pixel_shader  = PSStitch(v_in);
    }
}
)";

double normalizeYawSigned(double deg)
{
    double r = std::fmod(deg, 360.0);
    if (r > 180.0) r -= 360.0;
    if (r < -180.0) r += 360.0;
    return r;
}

void writeCalibToObsData(obs_data_t *s, const netdev::FisheyeCalibration &c)
{
    obs_data_set_bool(s, "flip_180", c.flip180);
    obs_data_set_bool(s, "mirror_h", c.mirrorH);
    obs_data_set_double(s, "yaw_offset", normalizeYawSigned(c.yawOffsetDeg));
    obs_data_set_double(s, "fov_deg", c.fovDeg);
    obs_data_set_double(s, "r1", c.r1);
    obs_data_set_double(s, "r2", c.r2);
    obs_data_set_double(s, "cx1", c.cx1);
    obs_data_set_double(s, "cy1", c.cy1);
    obs_data_set_double(s, "cx2", c.cx2);
    obs_data_set_double(s, "cy2", c.cy2);
    obs_data_set_double(s, "roll1_deg", c.roll1Deg);
    obs_data_set_double(s, "roll2_deg", c.roll2Deg);
    obs_data_set_double(s, "blend_deg", c.blendDeg);
    obs_data_set_double(s, "crop_top", c.cropTop);
    obs_data_set_double(s, "crop_bottom", c.cropBottom);
}

netdev::FisheyeCalibration readCalibFromObsData(obs_data_t *s, const netdev::FisheyeCalibration &base)
{
    netdev::FisheyeCalibration c = base;
    if (!s) {
        return c;
    }
    c.flip180 = obs_data_get_bool(s, "flip_180");
    c.mirrorH = obs_data_get_bool(s, "mirror_h");
    c.yawOffsetDeg = obs_data_get_double(s, "yaw_offset");
    c.fovDeg = obs_data_get_double(s, "fov_deg");
    c.r1 = obs_data_get_double(s, "r1");
    c.r2 = obs_data_get_double(s, "r2");
    c.cx1 = obs_data_get_double(s, "cx1");
    c.cy1 = obs_data_get_double(s, "cy1");
    c.cx2 = obs_data_get_double(s, "cx2");
    c.cy2 = obs_data_get_double(s, "cy2");
    c.roll1Deg = obs_data_get_double(s, "roll1_deg");
    c.roll2Deg = obs_data_get_double(s, "roll2_deg");
    c.blendDeg = obs_data_get_double(s, "blend_deg");
    c.cropTop = obs_data_get_double(s, "crop_top");
    c.cropBottom = obs_data_get_double(s, "crop_bottom");
    c.sanitize();
    return c;
}

struct DirectFrameSlot {
    std::mutex mutex;
    std::vector<uint8_t> rgba;
    uint32_t width = 0;
    uint32_t height = 0;
    bool dirty = false;
    bool hasFrame = false;

    gs_texture_t *tex = nullptr;
    uint32_t texW = 0;
    uint32_t texH = 0;
};

struct KandaoPanoramaSource {
    obs_source_t *source = nullptr;
    int subscription = 0;
    std::atomic<bool> showing{false};
    bool useDirectZeroQueue = false;
    QString rtspTransport = QStringLiteral("tcp");

    // Zero-queue ffmpeg -threads 1 readers (TCP by default, with live stall/FPS logging)
    netdev::ZeroLatencyRtspReader readerLeft;
    netdev::ZeroLatencyRtspReader readerRight;
    DirectFrameSlot directLeft;
    DirectFrameSlot directRight;

    // Fallback OBS private RTSP child decoders (used only if ffmpeg CLI is not installed)
    std::mutex childMutex;
    obs_source_t *childLeft = nullptr;
    obs_source_t *childRight = nullptr;
    QString activeRtspLeft;
    QString activeRtspRight;
    QString activeTransport = QStringLiteral("tcp");
    netdev::FisheyeCalibration activeCalib;
    uint64_t appliedRevision = 0;

    // GPU resources (graphics thread only)
    gs_effect_t *stitchEffect = nullptr;
    bool stitchEffectFailed = false;
    gs_texrender_t *texrenderLeft = nullptr;
    gs_texrender_t *texrenderRight = nullptr;

    // Fallback HTTP snapshot panorama (shown while RTSP connects or if RTSP is offline)
    std::mutex fallbackMutex;
    QImage pendingFallback;
    bool fallbackDirty = false;
    gs_texture_t *fallbackTex = nullptr;
    uint32_t fallbackW = 0;
    uint32_t fallbackH = 0;
    gs_texture_t *timecodeTex = nullptr;
};

obs_source_t *createPrivateRtspChild(obs_source_t *parent,
                                     const char *name,
                                     const QString &rtspUrl,
                                     const QString &transport)
{
    if (rtspUrl.trimmed().isEmpty()) {
        return nullptr;
    }
    const QString ffOpts = QStringLiteral(
                               "rtsp_transport=%1 timeout=5000000 allowed_media_types=video "
                               "fflags=nobuffer+discardcorrupt flags=low_delay max_delay=0 "
                               "reorder_queue_size=0 flush_packets=1 analyzeduration=0 probesize=32768 fpsprobesize=0")
                               .arg(transport);

    obs_data_t *data = obs_data_create();
    obs_data_set_bool(data, "is_local_file", false);
    const QByteArray urlUtf8 = rtspUrl.trimmed().toUtf8();
    obs_data_set_string(data, "input", urlUtf8.constData());
    obs_data_set_bool(data, "hw_decode", false);
    obs_data_set_int(data, "buffering_mb", 0);
    obs_data_set_int(data, "reconnect_delay_sec", 2);
    obs_data_set_bool(data, "restart_on_activate", false);
    obs_data_set_bool(data, "close_when_inactive", false);
    obs_data_set_bool(data, "clear_on_media_end", false);
    obs_data_set_string(data, "ffmpeg_options", ffOpts.toUtf8().constData());

    obs_source_t *child = obs_source_create_private("ffmpeg_source", name, data);
    obs_data_release(data);

    if (child) {
        obs_source_set_audio_mixers(child, 0);
        obs_source_set_async_unbuffered(child, true);
        obs_source_set_async_decoupled(child, true);
        obs_source_add_active_child(parent, child);
    }
    return child;
}

void releaseChild(obs_source_t *parent, obs_source_t *&child)
{
    if (child) {
        obs_source_remove_active_child(parent, child);
        obs_source_release(child);
        child = nullptr;
    }
}

void uploadDirectSlot(DirectFrameSlot &slot)
{
    std::vector<uint8_t> copy;
    uint32_t w = 0;
    uint32_t h = 0;
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        if (!slot.dirty || slot.rgba.empty() || slot.width == 0 || slot.height == 0) {
            return;
        }
        copy = slot.rgba;
        w = slot.width;
        h = slot.height;
        slot.dirty = false;
    }
    if (!slot.tex || slot.texW != w || slot.texH != h) {
        if (slot.tex) {
            gs_texture_destroy(slot.tex);
            slot.tex = nullptr;
        }
        const uint8_t *ptr = copy.data();
        slot.tex = gs_texture_create(w, h, GS_RGBA, 1, &ptr, GS_DYNAMIC);
        slot.texW = w;
        slot.texH = h;
    } else {
        gs_texture_set_image(slot.tex, copy.data(), w * 4u, false);
    }
}

void syncStreamConfig(KandaoPanoramaSource *ctx)
{
    const netdev::KandaoStreamConfig cfg = netdev::KandaoPanoramaHub::instance().streamConfig();
    const bool transportChanged = (ctx->rtspTransport != ctx->activeTransport);
    if (!transportChanged && cfg.revision == ctx->appliedRevision &&
        ((ctx->useDirectZeroQueue && (ctx->readerLeft.isRunning() || cfg.rtspLeft.isEmpty())) ||
         (!ctx->useDirectZeroQueue && (ctx->childLeft != nullptr || cfg.rtspLeft.isEmpty())))) {
        return;
    }

    bool needLeft = false;
    bool needRight = false;
    QString newLeftUrl;
    QString newRightUrl;
    QString proto;

    {
        std::lock_guard<std::mutex> lock(ctx->childMutex);
        ctx->activeCalib = cfg.calibration;
        ctx->appliedRevision = cfg.revision;
        proto = ctx->rtspTransport;

        if (cfg.rtspLeft != ctx->activeRtspLeft || transportChanged) {
            ctx->activeRtspLeft = cfg.rtspLeft;
            needLeft = true;
            newLeftUrl = cfg.rtspLeft;
        }
        if (cfg.rtspRight != ctx->activeRtspRight || transportChanged) {
            ctx->activeRtspRight = cfg.rtspRight;
            needRight = true;
            newRightUrl = cfg.rtspRight;
        }
        ctx->activeTransport = proto;
    }

    if (ctx->useDirectZeroQueue) {
        if (needLeft) {
            if (newLeftUrl.isEmpty()) {
                ctx->readerLeft.stop();
            } else {
                ctx->readerLeft.setLogCallback([](const QString &msg) {
                    blog(LOG_INFO, "[obs-network-device] [Kandao360-L] %s", msg.toUtf8().constData());
                });
                ctx->readerLeft.start(
                    newLeftUrl, kDirectReaderWidth, kDirectReaderHeight,
                    [ctx](const uint8_t *rgba, uint32_t w, uint32_t h) {
                        std::lock_guard<std::mutex> lock(ctx->directLeft.mutex);
                        const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
                        ctx->directLeft.rgba.resize(bytes);
                        std::memcpy(ctx->directLeft.rgba.data(), rgba, bytes);
                        ctx->directLeft.width = w;
                        ctx->directLeft.height = h;
                        ctx->directLeft.dirty = true;
                        ctx->directLeft.hasFrame = true;
                    },
                    proto);
            }
        }
        if (needRight) {
            if (newRightUrl.isEmpty()) {
                ctx->readerRight.stop();
            } else {
                ctx->readerRight.setLogCallback([](const QString &msg) {
                    blog(LOG_INFO, "[obs-network-device] [Kandao360-R] %s", msg.toUtf8().constData());
                });
                ctx->readerRight.start(
                    newRightUrl, kDirectReaderWidth, kDirectReaderHeight,
                    [ctx](const uint8_t *rgba, uint32_t w, uint32_t h) {
                        std::lock_guard<std::mutex> lock(ctx->directRight.mutex);
                        const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
                        ctx->directRight.rgba.resize(bytes);
                        std::memcpy(ctx->directRight.rgba.data(), rgba, bytes);
                        ctx->directRight.width = w;
                        ctx->directRight.height = h;
                        ctx->directRight.dirty = true;
                        ctx->directRight.hasFrame = true;
                    },
                    proto);
            }
        }
        return;
    }

    // Fallback: private OBS ffmpeg_source children
    obs_source_t *oldLeft = nullptr;
    obs_source_t *oldRight = nullptr;
    if (needLeft) {
        obs_source_t *fresh = createPrivateRtspChild(ctx->source, "kandao_pano_rtsp_left", newLeftUrl, proto);
        {
            std::lock_guard<std::mutex> lock(ctx->childMutex);
            oldLeft = ctx->childLeft;
            ctx->childLeft = fresh;
        }
        releaseChild(ctx->source, oldLeft);
    }

    if (needRight) {
        obs_source_t *fresh = createPrivateRtspChild(ctx->source, "kandao_pano_rtsp_right", newRightUrl, proto);
        {
            std::lock_guard<std::mutex> lock(ctx->childMutex);
            oldRight = ctx->childRight;
            ctx->childRight = fresh;
        }
        releaseChild(ctx->source, oldRight);
    }
}

gs_texture_t *renderChildToTexrender(obs_source_t *child, gs_texrender_t *&tr, uint32_t &outW, uint32_t &outH)
{
    if (!child) {
        return nullptr;
    }
    const uint32_t w = obs_source_get_width(child);
    const uint32_t h = obs_source_get_height(child);
    if (w == 0 || h == 0) {
        return nullptr;
    }
    if (!tr) {
        tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        if (!tr) {
            return nullptr;
        }
    }
    gs_texrender_reset(tr);
    if (!gs_texrender_begin(tr, w, h)) {
        return nullptr;
    }
    vec4 clearColor;
    vec4_zero(&clearColor);
    gs_clear(GS_CLEAR_COLOR, &clearColor, 0.0f, 0);
    gs_ortho(0.0f, static_cast<float>(w), 0.0f, static_cast<float>(h), -100.0f, 100.0f);
    obs_source_video_render(child);
    gs_texrender_end(tr);

    outW = w;
    outH = h;
    return gs_texrender_get_texture(tr);
}

void ensureFallbackTexture(KandaoPanoramaSource *ctx)
{
    QImage img;
    {
        std::lock_guard<std::mutex> lock(ctx->fallbackMutex);
        if (!ctx->fallbackDirty || ctx->pendingFallback.isNull()) {
            return;
        }
        img = ctx->pendingFallback.convertToFormat(QImage::Format_RGBA8888);
        ctx->fallbackDirty = false;
    }
    if (img.isNull()) {
        return;
    }
    const uint32_t w = static_cast<uint32_t>(img.width());
    const uint32_t h = static_cast<uint32_t>(img.height());
    if (!ctx->fallbackTex || ctx->fallbackW != w || ctx->fallbackH != h) {
        if (ctx->fallbackTex) {
            gs_texture_destroy(ctx->fallbackTex);
            ctx->fallbackTex = nullptr;
        }
        const uint8_t *ptr = img.constBits();
        ctx->fallbackTex = gs_texture_create(w, h, GS_RGBA, 1, &ptr, GS_DYNAMIC);
        ctx->fallbackW = w;
        ctx->fallbackH = h;
    } else {
        gs_texture_set_image(ctx->fallbackTex, img.constBits(), static_cast<uint32_t>(img.bytesPerLine()), false);
    }
}

const char *kandaoPanoramaGetName(void *)
{
    return obs_module_text("KandaoPano.SourceName");
}

void kandaoPanoramaDefaults(obs_data_t *settings)
{
    const netdev::KandaoStreamConfig cfg = netdev::KandaoPanoramaHub::instance().streamConfig();
    obs_data_set_default_string(settings, "rtsp_transport", "tcp");
    obs_data_set_default_bool(settings, "flip_180", cfg.calibration.flip180);
    obs_data_set_default_bool(settings, "mirror_h", cfg.calibration.mirrorH);
    obs_data_set_default_double(settings, "yaw_offset", normalizeYawSigned(cfg.calibration.yawOffsetDeg));
    obs_data_set_default_double(settings, "fov_deg", cfg.calibration.fovDeg);
    obs_data_set_default_double(settings, "r1", cfg.calibration.r1);
    obs_data_set_default_double(settings, "r2", cfg.calibration.r2);
    obs_data_set_default_double(settings, "cx1", cfg.calibration.cx1);
    obs_data_set_default_double(settings, "cy1", cfg.calibration.cy1);
    obs_data_set_default_double(settings, "cx2", cfg.calibration.cx2);
    obs_data_set_default_double(settings, "cy2", cfg.calibration.cy2);
    obs_data_set_default_double(settings, "roll1_deg", cfg.calibration.roll1Deg);
    obs_data_set_default_double(settings, "roll2_deg", cfg.calibration.roll2Deg);
    obs_data_set_default_double(settings, "blend_deg", cfg.calibration.blendDeg);
    obs_data_set_default_double(settings, "crop_top", cfg.calibration.cropTop);
    obs_data_set_default_double(settings, "crop_bottom", cfg.calibration.cropBottom);
}

void kandaoPanoramaUpdate(void *data, obs_data_t *settings)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    if (!ctx || !settings) {
        return;
    }
    const QString proto = QString::fromUtf8(obs_data_get_string(settings, "rtsp_transport")).trimmed().toLower();
    ctx->rtspTransport = (proto == QLatin1String("udp")) ? QStringLiteral("udp") : QStringLiteral("tcp");

    const netdev::KandaoStreamConfig cur = netdev::KandaoPanoramaHub::instance().streamConfig();
    const netdev::FisheyeCalibration updated = readCalibFromObsData(settings, cur.calibration);
    {
        std::lock_guard<std::mutex> lock(ctx->childMutex);
        ctx->activeCalib = updated;
    }
    netdev::KandaoPanoramaHub::instance().updateCalibrationFromSource(updated);
    syncStreamConfig(ctx);
}

void *kandaoPanoramaCreate(obs_data_t *settings, obs_source_t *source)
{
    auto *ctx = new KandaoPanoramaSource();
    ctx->source = source;
    ctx->useDirectZeroQueue = netdev::ZeroLatencyRtspReader::isAvailable();
    if (ctx->useDirectZeroQueue) {
        blog(LOG_INFO, "[obs-network-device] Kandao 360 using Zero-Queue RTSP reader (%s)",
             netdev::ZeroLatencyRtspReader::findFfmpegBinary().toUtf8().constData());
    }

    ctx->subscription = netdev::KandaoPanoramaHub::instance().subscribe([ctx](const QImage &pano) {
        if (pano.isNull()) {
            return;
        }
        std::lock_guard<std::mutex> lock(ctx->fallbackMutex);
        ctx->pendingFallback = pano;
        ctx->fallbackDirty = true;
    });

    const QImage initial = netdev::KandaoPanoramaHub::instance().lastPanorama();
    if (!initial.isNull()) {
        std::lock_guard<std::mutex> lock(ctx->fallbackMutex);
        ctx->pendingFallback = initial;
        ctx->fallbackDirty = true;
    }

    // If this source has never had custom calibration saved yet, seed OBS data from hub.
    if (settings && !obs_data_has_user_value(settings, "fov_deg")) {
        const netdev::KandaoStreamConfig cfg = netdev::KandaoPanoramaHub::instance().streamConfig();
        writeCalibToObsData(settings, cfg.calibration);
    }

    kandaoPanoramaUpdate(ctx, settings);
    return ctx;
}

void kandaoPanoramaDestroy(void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    netdev::KandaoPanoramaHub &hub = netdev::KandaoPanoramaHub::instance();
    hub.unsubscribe(ctx->subscription);
    if (ctx->showing.exchange(false)) {
        hub.removeDemand();
    }
    hub.setRtspActive(false);

    ctx->readerLeft.stop();
    ctx->readerRight.stop();

    obs_source_t *left = nullptr;
    obs_source_t *right = nullptr;
    {
        std::lock_guard<std::mutex> lock(ctx->childMutex);
        left = ctx->childLeft;
        right = ctx->childRight;
        ctx->childLeft = nullptr;
        ctx->childRight = nullptr;
    }
    releaseChild(ctx->source, left);
    releaseChild(ctx->source, right);

    obs_enter_graphics();
    if (ctx->directLeft.tex) {
        gs_texture_destroy(ctx->directLeft.tex);
        ctx->directLeft.tex = nullptr;
    }
    if (ctx->directRight.tex) {
        gs_texture_destroy(ctx->directRight.tex);
        ctx->directRight.tex = nullptr;
    }
    if (ctx->texrenderLeft) {
        gs_texrender_destroy(ctx->texrenderLeft);
        ctx->texrenderLeft = nullptr;
    }
    if (ctx->texrenderRight) {
        gs_texrender_destroy(ctx->texrenderRight);
        ctx->texrenderRight = nullptr;
    }
    if (ctx->stitchEffect) {
        gs_effect_destroy(ctx->stitchEffect);
        ctx->stitchEffect = nullptr;
    }
    if (ctx->fallbackTex) {
        gs_texture_destroy(ctx->fallbackTex);
        ctx->fallbackTex = nullptr;
    }
    if (ctx->timecodeTex) {
        gs_texture_destroy(ctx->timecodeTex);
        ctx->timecodeTex = nullptr;
    }
    obs_leave_graphics();

    delete ctx;
}

void kandaoPanoramaShow(void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    if (ctx->showing.exchange(true)) {
        return;
    }
    netdev::KandaoPanoramaHub::instance().addDemand();
}

void kandaoPanoramaHide(void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    if (ctx->showing.exchange(false)) {
        netdev::KandaoPanoramaHub::instance().removeDemand();
    }
}

uint32_t kandaoPanoramaGetWidth(void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    std::lock_guard<std::mutex> lock(ctx->childMutex);
    return static_cast<uint32_t>(std::max(64, ctx->activeCalib.outWidth));
}

uint32_t kandaoPanoramaGetHeight(void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    std::lock_guard<std::mutex> lock(ctx->childMutex);
    return static_cast<uint32_t>(std::max(64, ctx->activeCalib.outHeight));
}

void kandaoPanoramaVideoTick(void *data, float)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    syncStreamConfig(ctx);
}

void kandaoPanoramaVideoRender(void *data, gs_effect_t *)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);

    obs_source_t *left = nullptr;
    obs_source_t *right = nullptr;
    netdev::FisheyeCalibration cal;
    {
        std::lock_guard<std::mutex> lock(ctx->childMutex);
        left = ctx->childLeft ? obs_source_get_ref(ctx->childLeft) : nullptr;
        right = ctx->childRight ? obs_source_get_ref(ctx->childRight) : nullptr;
        cal = ctx->activeCalib;
    }

    const uint32_t outW = static_cast<uint32_t>(std::max(64, cal.outWidth));
    const uint32_t outH = static_cast<uint32_t>(std::max(64, cal.outHeight));

    if (!ctx->stitchEffect && !ctx->stitchEffectFailed) {
        char *err = nullptr;
        ctx->stitchEffect = gs_effect_create(kStitchEffectSource, "kandao_fisheye_stitch.effect", &err);
        if (!ctx->stitchEffect) {
            ctx->stitchEffectFailed = true;
            blog(LOG_ERROR, "[obs-network-device] Failed to compile Kandao GPU stitch shader: %s",
                 err ? err : "unknown error");
        }
        bfree(err);
    }

    uint32_t w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    gs_texture_t *texLeft = nullptr;
    gs_texture_t *texRight = nullptr;

    if (ctx->useDirectZeroQueue) {
        uploadDirectSlot(ctx->directLeft);
        uploadDirectSlot(ctx->directRight);
        if (ctx->directLeft.tex && ctx->directRight.tex) {
            texLeft = ctx->directLeft.tex;
            w1 = ctx->directLeft.texW;
            h1 = ctx->directLeft.texH;
            texRight = ctx->directRight.tex;
            w2 = ctx->directRight.texW;
            h2 = ctx->directRight.texH;
        }
    } else {
        texLeft = renderChildToTexrender(left, ctx->texrenderLeft, w1, h1);
        texRight = renderChildToTexrender(right, ctx->texrenderRight, w2, h2);
    }

    if (left) {
        obs_source_release(left);
    }
    if (right) {
        obs_source_release(right);
    }

    if (texLeft && texRight && ctx->stitchEffect) {
        netdev::KandaoPanoramaHub::instance().setRtspActive(true);
        gs_effect_t *fx = ctx->stitchEffect;

        const float fw1 = static_cast<float>(w1);
        const float fh1 = static_cast<float>(h1);
        const float fw2 = static_cast<float>(w2);
        const float fh2 = static_cast<float>(h2);

        const float refDim1 = std::max(fw1, fh1);
        const float refDim2 = std::max(fw2, fh2);

        vec2 s1 = {fw1, fh1};
        vec2 s2 = {fw2, fh2};
        vec2 c1 = {static_cast<float>(cal.cx1) * fw1, static_cast<float>(cal.cy1) * fh1};
        vec2 c2 = {static_cast<float>(cal.cx2) * fw2, static_cast<float>(cal.cy2) * fh2};

        const float radius1 = static_cast<float>(cal.r1) * refDim1;
        const float radius2 = static_cast<float>(cal.r2) * refDim2;
        const float roll1 = static_cast<float>(cal.roll1Deg * kDegToRad);
        const float roll2 = static_cast<float>(cal.roll2Deg * kDegToRad);
        const float halfFov = static_cast<float>((cal.fovDeg * 0.5) * kDegToRad);
        const float yawOff = static_cast<float>(cal.yawOffsetDeg * kDegToRad);
        const float halfBlend = static_cast<float>(std::max(0.001, (cal.blendDeg * 0.5) * kDegToRad));
        const float latTop = static_cast<float>((0.5 - cal.cropTop) * kPi);
        const float latBottom = static_cast<float>((-0.5 + cal.cropBottom) * kPi);
        const float invertX = (cal.flip180 != cal.mirrorH) ? 1.0f : 0.0f;
        const float invertY = cal.flip180 ? 1.0f : 0.0f;

        gs_effect_set_texture(gs_effect_get_param_by_name(fx, "tex_left"), texLeft);
        gs_effect_set_texture(gs_effect_get_param_by_name(fx, "tex_right"), texRight);
        gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "size1"), &s1);
        gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "size2"), &s2);
        gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "center1"), &c1);
        gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "center2"), &c2);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "radius1"), radius1);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "radius2"), radius2);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "roll1"), roll1);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "roll2"), roll2);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "half_fov"), halfFov);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "yaw_off"), yawOff);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "half_blend"), halfBlend);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "lat_top"), latTop);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "lat_bottom"), latBottom);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "invert_x"), invertX);
        gs_effect_set_float(gs_effect_get_param_by_name(fx, "invert_y"), invertY);

        while (gs_effect_loop(fx, "Draw")) {
            gs_draw_sprite(texLeft, 0, outW, outH);
        }
        netdev::drawSyncTimecodeOverlay(ctx->timecodeTex, outW, outH, QStringLiteral("Kandao 360°"), 0);
        return;
    }

    netdev::KandaoPanoramaHub::instance().setRtspActive(false);
    // Fallback: draw the latest HTTP snapshot stitched panorama while RTSP connects.
    ensureFallbackTexture(ctx);
    if (ctx->fallbackTex) {
        gs_effect_t *defaultFx = obs_get_base_effect(OBS_EFFECT_DEFAULT);
        gs_eparam_t *imageParam = gs_effect_get_param_by_name(defaultFx, "image");
        gs_effect_set_texture(imageParam, ctx->fallbackTex);
        while (gs_effect_loop(defaultFx, "Draw")) {
            gs_draw_sprite(ctx->fallbackTex, 0, outW, outH);
        }
    }
}

void kandaoPanoramaEnumActiveSources(void *data, obs_source_enum_proc_t enumCallback, void *param)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    obs_source_t *left = nullptr;
    obs_source_t *right = nullptr;
    {
        std::lock_guard<std::mutex> lock(ctx->childMutex);
        left = ctx->childLeft ? obs_source_get_ref(ctx->childLeft) : nullptr;
        right = ctx->childRight ? obs_source_get_ref(ctx->childRight) : nullptr;
    }
    if (left) {
        enumCallback(ctx->source, left, param);
        obs_source_release(left);
    }
    if (right) {
        enumCallback(ctx->source, right, param);
        obs_source_release(right);
    }
}

bool onImportFactoryCalibClicked(obs_properties_t *, obs_property_t *, void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    if (!ctx || !ctx->source) {
        return false;
    }

    const netdev::KandaoStreamConfig cfg = netdev::KandaoPanoramaHub::instance().streamConfig();
    QString base = cfg.baseUrl.trimmed();
    if (base.isEmpty() && !cfg.rtspLeft.isEmpty()) {
        const QUrl u(cfg.rtspLeft);
        if (!u.host().isEmpty()) {
            base = QStringLiteral("http://%1:8088").arg(u.host());
        }
    }
    if (base.isEmpty()) {
        blog(LOG_WARNING, "[obs-network-device] Cannot import factory calibration: Kandao IP/baseUrl not configured");
        return false;
    }
    if (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }

    QNetworkAccessManager nam;
    QNetworkRequest req{QUrl(base + QStringLiteral("/api/kandao/calibration"))};
    req.setTransferTimeout(3000);
    QEventLoop loop;
    QNetworkReply *reply = nam.get(req);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(3500, &loop, &QEventLoop::quit);
    loop.exec();

    if (!reply->isFinished() || reply->error() != QNetworkReply::NoError) {
        blog(LOG_WARNING, "[obs-network-device] Factory calibration HTTP error: %s",
             reply->errorString().toUtf8().constData());
        reply->abort();
        reply->deleteLater();
        return false;
    }

    const QByteArray body = reply->readAll();
    reply->deleteLater();

    const QJsonDocument doc = QJsonDocument::fromJson(body);
    const QJsonObject root = doc.object();
    const QJsonObject rec = root.value(QStringLiteral("recommended")).toObject();
    if (!root.value(QStringLiteral("ok")).toBool(false) || rec.isEmpty()) {
        blog(LOG_WARNING, "[obs-network-device] Factory calibration JSON missing 'recommended'");
        return false;
    }

    obs_data_t *settings = obs_source_get_settings(ctx->source);
    if (!settings) {
        return false;
    }

    netdev::FisheyeCalibration cal = readCalibFromObsData(settings, cfg.calibration);
    cal.cx1 = rec.value(QStringLiteral("cx1")).toDouble(cal.cx1);
    cal.cy1 = rec.value(QStringLiteral("cy1")).toDouble(cal.cy1);
    cal.r1 = rec.value(QStringLiteral("r1")).toDouble(cal.r1);
    cal.roll1Deg = rec.value(QStringLiteral("roll1Deg")).toDouble(cal.roll1Deg);
    cal.cx2 = rec.value(QStringLiteral("cx2")).toDouble(cal.cx2);
    cal.cy2 = rec.value(QStringLiteral("cy2")).toDouble(cal.cy2);
    cal.r2 = rec.value(QStringLiteral("r2")).toDouble(cal.r2);
    cal.roll2Deg = rec.value(QStringLiteral("roll2Deg")).toDouble(cal.roll2Deg);
    cal.fovDeg = rec.value(QStringLiteral("fovDeg")).toDouble(cal.fovDeg);
    cal.sanitize();

    writeCalibToObsData(settings, cal);
    obs_source_update(ctx->source, settings);
    obs_data_release(settings);

    blog(LOG_INFO, "[obs-network-device] Imported Kandao factory calibration from %s",
         base.toUtf8().constData());
    return true; // refresh OBS properties UI sliders immediately
}

obs_properties_t *kandaoPanoramaProperties(void *)
{
    obs_properties_t *props = obs_properties_create();

    obs_property_t *info = obs_properties_add_text(
        props, "info",
        "Stitch 360° acelerado en GPU por RTSP (cola cero). Rotar 180°, espejar o desplazar horizontalmente "
        "actualiza automáticamente los puntos de referencia y la dirección de voz (DOA).",
        OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(info, true);

    obs_properties_add_button(props, "import_factory_calib",
                              "⬇ Importar calibración de fábrica (Kandao API)",
                              onImportFactoryCalibClicked);

    // Orientacion y encuadre
    obs_properties_add_bool(props, "flip_180", "Rotar 180° (cámara invertida)");
    obs_properties_add_bool(props, "mirror_h", "Espejo horizontal (Mirror)");
    obs_properties_add_float_slider(props, "yaw_offset", "Desplazamiento horizontal / Centrar vista (°)",
                                    -180.0, 180.0, 0.5);

    // Calibracion manual fina
    obs_properties_add_float_slider(props, "fov_deg", "FOV por lente (°)", 170.0, 230.0, 0.5);
    obs_properties_add_float_slider(props, "r1", "Radio Lente 1 (r1)", 0.35, 0.65, 0.002);
    obs_properties_add_float_slider(props, "r2", "Radio Lente 2 (r2)", 0.35, 0.65, 0.002);
    obs_properties_add_float_slider(props, "cx1", "Centro X Lente 1", 0.35, 0.65, 0.002);
    obs_properties_add_float_slider(props, "cy1", "Centro Y Lente 1", 0.35, 0.65, 0.002);
    obs_properties_add_float_slider(props, "cx2", "Centro X Lente 2", 0.35, 0.65, 0.002);
    obs_properties_add_float_slider(props, "cy2", "Centro Y Lente 2", 0.35, 0.65, 0.002);
    obs_properties_add_float_slider(props, "roll1_deg", "Roll Lente 1 (°)", -180.0, 180.0, 0.25);
    obs_properties_add_float_slider(props, "roll2_deg", "Roll Lente 2 (°)", -180.0, 180.0, 0.25);
    obs_properties_add_float_slider(props, "blend_deg", "Suavizado de costura / Blend (°)", 0.0, 40.0, 0.5);
    obs_properties_add_float_slider(props, "crop_top", "Recorte superior (techo)", 0.0, 0.45, 0.01);
    obs_properties_add_float_slider(props, "crop_bottom", "Recorte inferior (piso)", 0.0, 0.45, 0.01);

    // Transporte RTSP
    obs_property_t *proto = obs_properties_add_list(props, "rtsp_transport", "Transporte RTSP",
                                                    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(proto, "TCP (recomendado, sin pérdida de paquetes)", "tcp");
    obs_property_list_add_string(proto, "UDP (solo LAN sin pérdida)", "udp");

    return props;
}

} // namespace

void registerKandaoPanoramaSource()
{
    obs_source_info info = {};
    info.id = "kandao_panorama_source";
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_DO_NOT_DUPLICATE;
    info.get_name = kandaoPanoramaGetName;
    info.get_defaults = kandaoPanoramaDefaults;
    info.create = kandaoPanoramaCreate;
    info.destroy = kandaoPanoramaDestroy;
    info.update = kandaoPanoramaUpdate;
    info.show = kandaoPanoramaShow;
    info.hide = kandaoPanoramaHide;
    info.get_width = kandaoPanoramaGetWidth;
    info.get_height = kandaoPanoramaGetHeight;
    info.video_tick = kandaoPanoramaVideoTick;
    info.video_render = kandaoPanoramaVideoRender;
    info.enum_active_sources = kandaoPanoramaEnumActiveSources;
    info.get_properties = kandaoPanoramaProperties;
    info.icon_type = OBS_ICON_TYPE_CAMERA;
    obs_register_source(&info);
}
