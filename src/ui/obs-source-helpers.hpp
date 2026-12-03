#pragma once

#include "core/device-types.hpp"

#include <QImage>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>

namespace netdev {

class OnvifClient;

struct ObsVideoSourceInfo {
    QString uuid;
    QString name;
    QString kind; // obs source id (v4l2_input, dshow_input, ffmpeg_source, ndi_source, ...)
};

// Every input source with video (USB/V4L2/DirectShow, media/RTSP/SRT, NDI, network devices...).
QVector<ObsVideoSourceInfo> listObsVideoSources();

// Resolves a stored reference source: by UUID, else by name. Returns the current UUID.
QString resolveObsSourceUuid(const QString &uuid, const QString &name);
QString obsSourceName(const QString &uuid);

// UUIDs of the sources visible on Program and (Studio Mode) on Preview, walking nested
// scenes and groups. Hidden scene items are ignored.
void collectLiveSourceUuids(QSet<QString> &program, QSet<QString> &preview);

// Keeps a source "showing" (activated) while a view displays it, so devices such as USB
// cameras deliver frames even if the source is not in the current scene.
class ObsSourceShowingRef {
public:
    ObsSourceShowingRef() = default;
    ~ObsSourceShowingRef();
    ObsSourceShowingRef(const ObsSourceShowingRef &) = delete;
    ObsSourceShowingRef &operator=(const ObsSourceShowingRef &) = delete;
    void set(const QString &uuid);
    void clear();
    const QString &uuid() const { return m_uuid; }

private:
    QString m_uuid;
    void *m_weak = nullptr;
};

// Fresh frame of a PTZ: ONVIF snapshot (no stream delay) when available, else the OBS source.
void grabPtzFrame(OnvifClient *client, const PtzCameraEntry &cam, QObject *context,
                  std::function<void(const QImage &)> cb);

} // namespace netdev
