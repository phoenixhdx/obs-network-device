#include "obs-source-helpers.hpp"

#include "core/obs-frame-capture.hpp"
#include "onvif/onvif-client.hpp"

#include <obs-frontend-api.h>
#include <obs.h>

#include <QPointer>

#include <algorithm>

namespace netdev {

namespace {

bool enumVideoSource(void *param, obs_source_t *src)
{
    auto *out = static_cast<QVector<ObsVideoSourceInfo> *>(param);
    if (!src) {
        return true;
    }
    const uint32_t flags = obs_source_get_output_flags(src);
    if (!(flags & OBS_SOURCE_VIDEO)) {
        return true;
    }
    const char *uuid = obs_source_get_uuid(src);
    const char *name = obs_source_get_name(src);
    const char *id = obs_source_get_id(src);
    if (!uuid || !name) {
        return true;
    }
    out->push_back(ObsVideoSourceInfo{QString::fromUtf8(uuid), QString::fromUtf8(name),
                                      QString::fromUtf8(id ? id : "")});
    return true;
}

struct WalkContext {
    QSet<QString> *out = nullptr;
    int depth = 0;
};

void walkScene(obs_scene_t *scene, WalkContext &ctx);

bool walkItem(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
    auto *ctx = static_cast<WalkContext *>(param);
    if (!item || !obs_sceneitem_visible(item)) {
        return true;
    }
    obs_source_t *src = obs_sceneitem_get_source(item);
    if (!src) {
        return true;
    }
    if (obs_sceneitem_is_group(item)) {
        if (ctx->depth < 8) {
            ++ctx->depth;
            obs_sceneitem_group_enum_items(item, walkItem, ctx);
            --ctx->depth;
        }
        return true;
    }
    if (obs_scene_t *nested = obs_scene_from_source(src)) {
        if (ctx->depth < 8) {
            ++ctx->depth;
            walkScene(nested, *ctx);
            --ctx->depth;
        }
        return true;
    }
    if (const char *uuid = obs_source_get_uuid(src)) {
        ctx->out->insert(QString::fromUtf8(uuid));
    }
    return true;
}

void walkScene(obs_scene_t *scene, WalkContext &ctx)
{
    if (scene) {
        obs_scene_enum_items(scene, walkItem, &ctx);
    }
}

void collectFromSceneSource(obs_source_t *sceneSource, QSet<QString> &out)
{
    if (!sceneSource) {
        return;
    }
    WalkContext ctx;
    ctx.out = &out;
    walkScene(obs_scene_from_source(sceneSource), ctx);
}

} // namespace

QVector<ObsVideoSourceInfo> listObsVideoSources()
{
    QVector<ObsVideoSourceInfo> out;
    obs_enum_sources(enumVideoSource, &out);
    std::sort(out.begin(), out.end(), [](const ObsVideoSourceInfo &a, const ObsVideoSourceInfo &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    return out;
}

QString resolveObsSourceUuid(const QString &uuid, const QString &name)
{
    if (!uuid.isEmpty()) {
        if (obs_source_t *src = obs_get_source_by_uuid(uuid.toUtf8().constData())) {
            obs_source_release(src);
            return uuid;
        }
    }
    if (!name.isEmpty()) {
        if (obs_source_t *src = obs_get_source_by_name(name.toUtf8().constData())) {
            const QString u = QString::fromUtf8(obs_source_get_uuid(src));
            obs_source_release(src);
            return u;
        }
    }
    return QString();
}

QString obsSourceName(const QString &uuid)
{
    QString name;
    if (obs_source_t *src = uuid.isEmpty() ? nullptr : obs_get_source_by_uuid(uuid.toUtf8().constData())) {
        name = QString::fromUtf8(obs_source_get_name(src));
        obs_source_release(src);
    }
    return name;
}

void collectLiveSourceUuids(QSet<QString> &program, QSet<QString> &preview)
{
    program.clear();
    preview.clear();
    obs_source_t *prog = obs_frontend_get_current_scene();
    collectFromSceneSource(prog, program);
    obs_source_release(prog);
    if (obs_frontend_preview_program_mode_active()) {
        obs_source_t *prev = obs_frontend_get_current_preview_scene();
        collectFromSceneSource(prev, preview);
        obs_source_release(prev);
    }
}

ObsSourceShowingRef::~ObsSourceShowingRef()
{
    clear();
}

void ObsSourceShowingRef::set(const QString &uuid)
{
    if (uuid == m_uuid && m_weak) {
        return;
    }
    clear();
    obs_source_t *src = uuid.isEmpty() ? nullptr : obs_get_source_by_uuid(uuid.toUtf8().constData());
    if (!src) {
        return;
    }
    obs_source_inc_showing(src);
    m_weak = obs_source_get_weak_source(src);
    m_uuid = uuid;
    obs_source_release(src);
}

void ObsSourceShowingRef::clear()
{
    if (m_weak) {
        auto *weak = static_cast<obs_weak_source_t *>(m_weak);
        if (obs_source_t *src = obs_weak_source_get_source(weak)) {
            obs_source_dec_showing(src);
            obs_source_release(src);
        }
        obs_weak_source_release(weak);
        m_weak = nullptr;
    }
    m_uuid.clear();
}

void grabPtzFrame(OnvifClient *client, const PtzCameraEntry &cam, QObject *context,
                  std::function<void(const QImage &)> cb)
{
    if (!context || !cb) {
        return;
    }
    if (client && !cam.snapshotUri.trimmed().isEmpty()) {
        QPointer<QObject> guard(context);
        const QString uuid = cam.sourceUuid;
        client->fetchSnapshotToCallback(cam.snapshotUri, cam.username, cam.password,
                                        [guard, uuid, cb](bool ok, const QImage &img, const QString &) {
                                            if (!guard) {
                                                return;
                                            }
                                            if (ok && !img.isNull()) {
                                                cb(img);
                                            } else {
                                                captureObsSourceFrameAsync(uuid, guard.data(), cb);
                                            }
                                        });
        return;
    }
    captureObsSourceFrameAsync(cam.sourceUuid, context, std::move(cb));
}

} // namespace netdev
