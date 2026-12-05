#include "facetrack/face-settings.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>

namespace netdev {

FaceTrackingSettings loadFaceTrackingSettings(const QString &path)
{
    FaceTrackingSettings s;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return s;
    }
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    s.detector = o.value(QStringLiteral("detector")).toString() == QStringLiteral("scrfd") ? facetrack::DetectorKind::Scrfd
                                                                                         : facetrack::DetectorKind::YuNet;
    s.detectorModel = o.value(QStringLiteral("detectorModel")).toString();
    s.embedder = o.value(QStringLiteral("recognizer")).toString() == QStringLiteral("arcface")
                     ? facetrack::EmbedderKind::ArcFace
                     : facetrack::EmbedderKind::SFace;
    s.embedderModel = o.value(QStringLiteral("recognizerModel")).toString();
    s.runtimeLibrary = o.value(QStringLiteral("runtimeLibrary")).toString();
    s.preferGpu = o.value(QStringLiteral("preferGpu")).toBool(false);
    s.threads = std::clamp(o.value(QStringLiteral("threads")).toInt(2), 1, 16);
    s.matchThreshold = o.value(QStringLiteral("matchThreshold")).toDouble(0.0);
    s.framing = facetrack::framingModeFromName(o.value(QStringLiteral("framing")).toString().toUtf8().constData());
    s.keepTrackingOnProgram = o.value(QStringLiteral("keepTrackingOnProgram")).toBool(true);
    s.absoluteSteps = o.value(QStringLiteral("absoluteSteps")).toBool(false);
    s.maxSpeedViews = std::clamp(o.value(QStringLiteral("maxSpeedViews")).toDouble(1.0), 0.1, 5.0);
    s.searchTimeoutSec = std::clamp(o.value(QStringLiteral("searchTimeoutSec")).toDouble(15.0), 2.0, 600.0);
    s.referenceFps = std::clamp(o.value(QStringLiteral("referenceFps")).toInt(6), 1, 30);
    s.ptzFps = std::clamp(o.value(QStringLiteral("ptzFps")).toInt(10), 1, 30);
    s.referenceDetectWidth = std::clamp(o.value(QStringLiteral("referenceDetectWidth")).toInt(640), 160, 1920);
    s.ptzDetectWidth = std::clamp(o.value(QStringLiteral("ptzDetectWidth")).toInt(320), 160, 1920);
    s.showPtzView = o.value(QStringLiteral("showPtzView")).toBool(true);
    s.defaultLatencyMs = std::clamp(o.value(QStringLiteral("defaultLatencyMs")).toInt(300), 0, 5000);
    s.followSpeaker = o.value(QStringLiteral("followSpeaker")).toBool(false);
    s.speakerHoldMs = std::clamp(o.value(QStringLiteral("speakerHoldMs")).toInt(800), 200, 5000);
    s.speakerCooldownMs = std::clamp(o.value(QStringLiteral("speakerCooldownMs")).toInt(4000), 0, 60000);
    s.speakerToleranceDeg = std::clamp(o.value(QStringLiteral("speakerToleranceDeg")).toDouble(15.0), 3.0, 60.0);
    s.speakerAutoBias = o.value(QStringLiteral("speakerAutoBias")).toBool(true);
    const QJsonObject lat = o.value(QStringLiteral("ptzLatencyMs")).toObject();
    for (auto it = lat.begin(); it != lat.end(); ++it) {
        s.ptzLatencyMs.insert(it.key(), std::clamp(it.value().toInt(300), 0, 5000));
    }
    return s;
}

bool saveFaceTrackingSettings(const QString &path, const FaceTrackingSettings &s)
{
    QJsonObject o;
    o.insert(QStringLiteral("detector"), s.detector == facetrack::DetectorKind::Scrfd ? QStringLiteral("scrfd")
                                                                                       : QStringLiteral("yunet"));
    o.insert(QStringLiteral("detectorModel"), s.detectorModel);
    o.insert(QStringLiteral("recognizer"), s.embedder == facetrack::EmbedderKind::ArcFace ? QStringLiteral("arcface")
                                                                                          : QStringLiteral("sface"));
    o.insert(QStringLiteral("recognizerModel"), s.embedderModel);
    o.insert(QStringLiteral("runtimeLibrary"), s.runtimeLibrary);
    o.insert(QStringLiteral("preferGpu"), s.preferGpu);
    o.insert(QStringLiteral("threads"), s.threads);
    o.insert(QStringLiteral("matchThreshold"), s.matchThreshold);
    o.insert(QStringLiteral("framing"), QString::fromLatin1(facetrack::framingModeName(s.framing)));
    o.insert(QStringLiteral("keepTrackingOnProgram"), s.keepTrackingOnProgram);
    o.insert(QStringLiteral("absoluteSteps"), s.absoluteSteps);
    o.insert(QStringLiteral("maxSpeedViews"), s.maxSpeedViews);
    o.insert(QStringLiteral("searchTimeoutSec"), s.searchTimeoutSec);
    o.insert(QStringLiteral("referenceFps"), s.referenceFps);
    o.insert(QStringLiteral("ptzFps"), s.ptzFps);
    o.insert(QStringLiteral("referenceDetectWidth"), s.referenceDetectWidth);
    o.insert(QStringLiteral("ptzDetectWidth"), s.ptzDetectWidth);
    o.insert(QStringLiteral("showPtzView"), s.showPtzView);
    o.insert(QStringLiteral("defaultLatencyMs"), s.defaultLatencyMs);
    o.insert(QStringLiteral("followSpeaker"), s.followSpeaker);
    o.insert(QStringLiteral("speakerHoldMs"), s.speakerHoldMs);
    o.insert(QStringLiteral("speakerCooldownMs"), s.speakerCooldownMs);
    o.insert(QStringLiteral("speakerToleranceDeg"), s.speakerToleranceDeg);
    o.insert(QStringLiteral("speakerAutoBias"), s.speakerAutoBias);
    QJsonObject lat;
    for (auto it = s.ptzLatencyMs.begin(); it != s.ptzLatencyMs.end(); ++it) {
        lat.insert(it.key(), it.value());
    }
    o.insert(QStringLiteral("ptzLatencyMs"), lat);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        return false;
    }
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    return f.commit();
}

} // namespace netdev
