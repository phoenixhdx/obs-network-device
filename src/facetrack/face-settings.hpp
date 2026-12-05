#pragma once

#include "facetrack/face-engine.hpp"
#include "facetrack/face-framing.hpp"

#include <QMap>
#include <QString>

namespace netdev {

// Face tracking settings (reference/face-tracking.json in the plugin config folder).
struct FaceTrackingSettings {
    // Engine. Empty model paths = the bundled YuNet / SFace models.
    facetrack::DetectorKind detector = facetrack::DetectorKind::YuNet;
    QString detectorModel;
    facetrack::EmbedderKind embedder = facetrack::EmbedderKind::SFace;
    QString embedderModel;
    QString runtimeLibrary;
    bool preferGpu = false;
    int threads = 2;
    double matchThreshold = 0.0; // <= 0: model default

    // Behaviour
    facetrack::FramingMode framing = facetrack::FramingMode::CloseUp;
    // A camera whose tracking the operator started explicitly keeps moving while it is on
    // Program (the "Don't move the camera on Program" option only blocks NEW moves). When
    // false, tracking holds while the camera is on Program and resumes when it leaves.
    bool keepTrackingOnProgram = true;
    bool absoluteSteps = false; // AbsoluteMove steps instead of ContinuousMove
    double maxSpeedViews = 1.0;
    double searchTimeoutSec = 15.0;
    int referenceFps = 6;
    int ptzFps = 10;
    int referenceDetectWidth = 640;
    int ptzDetectWidth = 320;
    bool showPtzView = true;
    QMap<QString, int> ptzLatencyMs; // per PTZ camera key: PTZ source delay
    int defaultLatencyMs = 300;

    // Follow the speaker (360 Kandao reference + its DOA): start tracking the face the voice
    // comes from. Hold/cooldown/tolerance as in facetrack::SpeakerParams.
    bool followSpeaker = false;
    int speakerHoldMs = 800;
    int speakerCooldownMs = 4000;
    double speakerToleranceDeg = 15.0;
    bool speakerAutoBias = true; // learn the DOA offset from the faces

    int latencyFor(const QString &cameraKey) const { return ptzLatencyMs.value(cameraKey, defaultLatencyMs); }
};

FaceTrackingSettings loadFaceTrackingSettings(const QString &path);
bool saveFaceTrackingSettings(const QString &path, const FaceTrackingSettings &s);

} // namespace netdev
