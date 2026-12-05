#include "kandao-panorama-source.hpp"

#include "core/kandao-panorama-hub.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <QImage>

#include <atomic>

namespace {

struct KandaoPanoramaSource {
    obs_source_t *source = nullptr;
    int subscription = 0;
    std::atomic<bool> showing{false};
};

void outputPanorama(obs_source_t *source, const QImage &panorama)
{
    if (!source || panorama.isNull()) {
        return;
    }
    const QImage rgba = panorama.convertToFormat(QImage::Format_RGBA8888);
    obs_source_frame frame = {};
    frame.data[0] = const_cast<uint8_t *>(rgba.constBits());
    frame.linesize[0] = static_cast<uint32_t>(rgba.bytesPerLine());
    frame.width = static_cast<uint32_t>(rgba.width());
    frame.height = static_cast<uint32_t>(rgba.height());
    frame.format = VIDEO_FORMAT_RGBA;
    frame.full_range = true;
    frame.timestamp = os_gettime_ns();
    obs_source_output_video(source, &frame); // OBS copies the pixels
}

const char *kandaoPanoramaGetName(void *)
{
    return obs_module_text("KandaoPano.SourceName");
}

void *kandaoPanoramaCreate(obs_data_t *, obs_source_t *source)
{
    auto *ctx = new KandaoPanoramaSource();
    ctx->source = source;
    // Each panorama is shown as it arrives (2-5 fps): no timestamp buffering.
    obs_source_set_async_unbuffered(source, true);
    ctx->subscription = netdev::KandaoPanoramaHub::instance().subscribe(
        [source](const QImage &pano) { outputPanorama(source, pano); });
    return ctx;
}

void kandaoPanoramaDestroy(void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    netdev::KandaoPanoramaHub &hub = netdev::KandaoPanoramaHub::instance();
    hub.unsubscribe(ctx->subscription); // waits for a publish in progress
    if (ctx->showing.exchange(false)) {
        hub.removeDemand();
    }
    delete ctx;
}

// Showing = in a visible scene, in the preview, or held by the reference camera dock.
void kandaoPanoramaShow(void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    if (ctx->showing.exchange(true)) {
        return;
    }
    netdev::KandaoPanoramaHub &hub = netdev::KandaoPanoramaHub::instance();
    hub.addDemand();
    outputPanorama(ctx->source, hub.lastPanorama()); // the last one now, not at the next snapshot
}

void kandaoPanoramaHide(void *data)
{
    auto *ctx = static_cast<KandaoPanoramaSource *>(data);
    if (ctx->showing.exchange(false)) {
        netdev::KandaoPanoramaHub::instance().removeDemand();
    }
}

obs_properties_t *kandaoPanoramaProperties(void *)
{
    obs_properties_t *props = obs_properties_create();
    obs_property_t *info =
        obs_properties_add_text(props, "info", obs_module_text("KandaoPano.Info"), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(info, true);
    return props;
}

} // namespace

void registerKandaoPanoramaSource()
{
    obs_source_info info = {};
    info.id = "kandao_panorama_source";
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_DO_NOT_DUPLICATE;
    info.get_name = kandaoPanoramaGetName;
    info.create = kandaoPanoramaCreate;
    info.destroy = kandaoPanoramaDestroy;
    info.show = kandaoPanoramaShow;
    info.hide = kandaoPanoramaHide;
    info.get_properties = kandaoPanoramaProperties;
    info.icon_type = OBS_ICON_TYPE_CAMERA;
    obs_register_source(&info);
}
