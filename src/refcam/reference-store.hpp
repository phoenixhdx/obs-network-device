#pragma once

#include "refcam/fov-model.hpp"
#include "refcam/mapping-model.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace netdev {

// A PTZ associated with a reference camera. Identified by its persistent camera key
// (manufacturer/model/serial, or host as fallback), not by the OBS source, so the
// calibration survives renaming / re-adding the source.
struct ReferencePtzLink {
    QString cameraKey;
    QString fallbackHostKey;
    QString displayName;
    QString color;                 // #rrggbb used for the overlay and the button
    QStringList extraSourceUuids;  // other OBS sources that show this PTZ (NDI, RTSP...)
};

struct ReferenceCameraConfig {
    QString id;          // stable id generated at creation (calibration folder name)
    QString name;
    QString sourceUuid;  // OBS source used as the reference (any video source)
    QString sourceName;  // fallback lookup when the UUID changed (new scene collection)
    QString sourceKind;  // obs source id (v4l2_input, dshow_input, ffmpeg_source, ...)
    QVector<ReferencePtzLink> ptzs;
    int selectedPtz = 0;
    bool avoidProgram = false;
    double depthBlend = 0.0;
};

// Files (under the plugin config folder):
//   reference/references.json                         reference cameras and their PTZs
//   reference/calibrations/<refId>/<cameraKey>.json   one calibration per (reference, PTZ)
//   cameras/<cameraKey>/fov-model.json                PTZ field of view vs zoom
class ReferenceStore {
public:
    ReferenceStore(QString referenceDir, QString camerasDir);

    QVector<ReferenceCameraConfig> loadReferences() const;
    bool saveReferences(const QVector<ReferenceCameraConfig> &refs) const;

    bool saveCalibration(const refcam::PairCalibration &cal) const;
    bool loadCalibration(const QString &referenceId, const QString &cameraKey, const QString &fallbackKey,
                         refcam::PairCalibration &out) const;
    bool removeCalibration(const QString &referenceId, const QString &cameraKey) const;

    bool saveFovModel(const QString &cameraKey, const refcam::FovModel &model) const;
    bool loadFovModel(const QString &cameraKey, const QString &fallbackKey, refcam::FovModel &out) const;

    const QString &referenceDir() const { return m_refDir; }

    static QString newReferenceId();
    static QString defaultColor(int index);

private:
    QString calibrationPath(const QString &referenceId, const QString &cameraKey) const;
    QString fovPath(const QString &cameraKey) const;

    QString m_refDir;
    QString m_camerasDir;
};

} // namespace netdev
