#pragma once

#include "refcam/fov-model.hpp"
#include "refcam/image-ops.hpp"
#include "refcam/refcam-types.hpp"

#include <string>
#include <vector>

namespace netdev::refcam {

// A PTZ procedure written as a step machine so that the same code is driven by the real
// camera (PtzProcessRunner: ONVIF AbsoluteMove + GetStatus + frame grab, all async) and by
// the simulator in the unit tests (synchronous loop).
//
// Driver contract:
//   step = begin(currentPose)
//   loop:
//     Move    -> move to step.target, wait until settled, step = afterMove(reportedPose)
//     Capture -> grab a fresh PTZ frame,                  step = afterCapture(frame)
//     Done / Failed -> stop
struct PtzStep {
    enum class Kind { Move, Capture, Done, Failed };
    Kind kind = Kind::Failed;
    PtzPose target;
    std::string message;

    static PtzStep move(const PtzPose &p, std::string msg = {}) { return PtzStep{Kind::Move, p, std::move(msg)}; }
    static PtzStep capture(std::string msg = {}) { return PtzStep{Kind::Capture, PtzPose{}, std::move(msg)}; }
    static PtzStep done(std::string msg = {}) { return PtzStep{Kind::Done, PtzPose{}, std::move(msg)}; }
    static PtzStep failed(std::string msg) { return PtzStep{Kind::Failed, PtzPose{}, std::move(msg)}; }
};

class PtzProcess {
public:
    virtual ~PtzProcess() = default;
    virtual PtzStep begin(const PtzPose &current) = 0;
    virtual PtzStep afterMove(const PtzPose &reported) = 0;
    virtual PtzStep afterCapture(const GrayFrame &frame) = 0;
    virtual double progress() const { return 0.0; }
};

struct PtzLimitsBox {
    double panMin = -1.0;
    double panMax = 1.0;
    double tiltMin = -1.0;
    double tiltMax = 1.0;
    double zoomMin = 0.0;
    double zoomMax = 1.0;
};

// ---------------------------------------------------------------------------
// Field-of-view vs zoom calibration: at each zoom, move pan (then tilt) by a known
// amount and measure the image translation with phase correlation on the PTZ's own video.
// ---------------------------------------------------------------------------
struct FovCalibrationParams {
    std::vector<double> zooms{0.0, 0.25, 0.5, 0.75, 1.0};
    double targetShift = 0.12; // aim for a 12% image shift per measurement
    double minShift = 0.04;
    double maxShift = 0.30;
    double initialDelta = 0.02; // ONVIF units for the very first probe move
    int maxAttempts = 6;
    double minResponse = 0.06;
    int workWidth = 256;
    PtzLimitsBox limits;
    bool restoreStartPose = true;
    // false: measure only the pan gain (used to measure each panorama row's tilt).
    bool measureTilt = true;
    // Measure around this pose instead of the camera's current one.
    bool useBasePose = false;
    PtzPose basePose;
};

class FovCalibrator : public PtzProcess {
public:
    explicit FovCalibrator(FovCalibrationParams params = FovCalibrationParams());

    PtzStep begin(const PtzPose &current) override;
    PtzStep afterMove(const PtzPose &reported) override;
    PtzStep afterCapture(const GrayFrame &frame) override;
    double progress() const override;

    const FovModel &model() const { return m_model; }
    const std::vector<std::string> &log() const { return m_log; }
    // Last successfully measured pan gain (0 if none); the result of a pan-only run.
    double measuredPanGain() const { return m_lastPanGain; }

private:
    PtzPose poseFor(bool second) const;
    PtzStep startMeasurement();
    PtzStep finishOrNext();

    FovCalibrationParams m_p;
    PtzPose m_start;
    PtzPose m_base;
    size_t m_zoomIdx = 0;
    int m_axis = 0; // 0 = pan, 1 = tilt
    double m_delta = 0.0;
    int m_attempt = 0;
    int m_phase = 0; // 0 move A, 1 capture A, 2 move B, 3 capture B, 4 restoring
    PtzPose m_repA, m_repB;
    GrayFrame m_frameA;
    double m_pendingPanGain = 0.0;
    double m_lastPanGain = 0.0;
    double m_lastTiltGain = 0.0;
    std::vector<FovSample> m_samples;
    int m_panOnlyCount = 0;
    FovModel m_model;
    std::vector<std::string> m_log;
    bool m_finished = false;
};

// ---------------------------------------------------------------------------
// Visual servoing: center the bright target in the PTZ image.
// ---------------------------------------------------------------------------
struct ServoParams {
    BlobParams blob;
    double tolerance = 0.010;      // |error| in image fractions (1% of the view)
    int maxIterations = 12;
    double maxStepFraction = 0.40; // never move more than 40% of the view per iteration
    int maxLostFrames = 3;         // consecutive captures without a clean detection
    double zoom = 0.0;
    bool setZoom = true;
    PtzLimitsBox limits;
};

class VisualServo : public PtzProcess {
public:
    VisualServo(const FovModel &fov, ServoParams params);
    // Optional predicted pose to go to first (from a partial calibration).
    void setStartPose(const PtzPose &pose);

    PtzStep begin(const PtzPose &current) override;
    PtzStep afterMove(const PtzPose &reported) override;
    PtzStep afterCapture(const GrayFrame &frame) override;
    double progress() const override;

    bool converged() const { return m_converged; }
    const PtzPose &result() const { return m_pose; }
    int iterations() const { return m_iter; }
    double finalError() const { return m_lastError; }
    const BlobResult &lastBlob() const { return m_lastBlob; }

private:
    FovModel m_fov;
    ServoParams m_p;
    bool m_hasStart = false;
    PtzPose m_startPose;
    PtzPose m_pose;
    double m_gx = 0.0, m_gy = 0.0;
    bool m_hasPrev = false;
    Vec2 m_prevBlob;
    PtzPose m_prevPose;
    int m_lost = 0;
    int m_iter = 0;
    bool m_converged = false;
    double m_lastError = 1.0;
    BlobResult m_lastBlob;
};

// One-shot helper for the manual mode: pose that brings image point (x, y) of the PTZ
// view to its center.
PtzPose centerOnImagePoint(const PtzPose &current, double x, double y, const FovModel &fov,
                           const PtzLimitsBox &limits = PtzLimitsBox());

} // namespace netdev::refcam
