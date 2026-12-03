#pragma once

#include "facetrack/face-tracker.hpp"
#include "refcam/fov-model.hpp"
#include "refcam/ptz-process.hpp"
#include "refcam/refcam-types.hpp"

#include <array>
#include <deque>

namespace netdev::facetrack {

// Closed-loop PTZ control that keeps a framing target centered. Works in ONVIF pan/tilt
// units: every observation is converted (by the session) into the absolute pan/tilt the
// camera should point at, measured at the time the frame was SHOT (pose history), so the
// stream delay does not feed back into the loop (Smith-predictor style). The target
// direction is filtered (constant velocity Kalman), extrapolated to "now" and followed
// with feed-forward of its velocity + proportional correction, a dead zone with
// hysteresis (no hunting around the center), speed and acceleration limits.
struct ControllerParams {
    double kp = 1.6;              // 1/s: velocity per unit of pointing error
    double ki = 0.6;              // 1/s^2: integral of the error (removes the lag of a wrong speed scale)
    double maxIntegralViews = 0.25; // views/s the integral term may add
    double deadZoneEnter = 0.035; // fraction of the view: below this the camera holds
    double deadZoneExit = 0.09;   // fraction of the view: above this it moves again ...
    double deadZoneExitSec = 0.3; // ... for at least this long (one noisy detection is not enough)
    double maxSpeedViews = 1.0;   // max pan/tilt speed, views per second
    double maxAccelViews = 3.0;   // views per second^2
    double feedforward = 1.0;     // fraction of the target's own angular velocity followed
    // Walking or standing? Decided on the displacement of the filtered target over
    // `motionWindowSec` (robust to detection noise), with hysteresis.
    double movingSpeedViews = 0.12; // views/s above which the person counts as walking ...
    double stillSpeedViews = 0.06;  // ... until the speed falls below this
    double motionWindowSec = 1.0;
    double movingConfirmSec = 0.25; // instantaneous speed above movingSpeedViews for this long = walking
    double targetAccelViews = 3.0; // Kalman process noise (views/s^2)
    double measNoiseViews = 0.012; // detection noise (fraction of the view)
    // Zoom
    double zoomKp = 1.0;          // zoom units per second per zoom unit of error
    double zoomMaxRate = 0.25;    // zoom units per second
    double zoomDeadEnter = 0.08;  // |ln(fov ratio)| below which zoom holds
    double zoomDeadExit = 0.22;   // |ln(fov ratio)| above which zoom moves again
    double zoomInMaxError = 0.15; // only zoom in while the pointing error is below this (views)
    double zoomAccel = 1.0;       // zoom units per second^2
};

struct ControlOutput {
    double vPan = 0.0;  // ONVIF units per second
    double vTilt = 0.0;
    double vZoom = 0.0; // zoom units per second
    bool holding = true;     // pan/tilt inside the dead zone
    bool zoomHolding = true;
    double errPanViews = 0.0; // pointing error at "now" (fraction of the view)
    double errTiltViews = 0.0;
};

class PtzFaceController {
public:
    explicit PtzFaceController(ControllerParams p = ControllerParams()) : m_p(p) {}

    const ControllerParams &params() const { return m_p; }
    void setParams(const ControllerParams &p) { m_p = p; }
    void reset();
    bool hasTarget() const { return m_has; }

    // Absolute pan/tilt the camera should point at, observed at scene time `t`, the zoom
    // that would frame it, and the view size (ONVIF units) at the zoom of that frame.
    void observe(double t, double pan, double tilt, double zoomGoal, double hfovUnits, double vfovUnits);

    // Command for "now" given the camera's current (predicted) pose.
    ControlOutput update(double tNow, const refcam::PtzPose &camera, const refcam::FovModel &fov,
                         double zoomMin = 0.0, double zoomMax = 1.0);

    // Predicted target direction at time t (for drawing).
    bool predictedTarget(double t, double &pan, double &tilt) const;
    const ControlOutput &lastOutput() const { return m_last; }
    double targetPanVelocity() const { return m_kp.v; }

private:
    ControllerParams m_p;
    bool m_has = false;
    double m_tObs = 0.0;
    Kalman1D m_kp, m_kt;
    double m_zoomGoal = 0.0;
    bool m_hasZoomGoal = false;
    bool m_holding = true;
    bool m_targetMoving = false;
    double m_outsideSince = -1.0;
    double m_fastSince = -1.0;
    double m_speedViews = 0.0; // target speed over the motion window (views/s)
    std::deque<std::array<double, 3>> m_track; // (t, pan, tilt) filtered target history
    bool m_zoomHolding = true;
    double m_vPan = 0.0, m_vTilt = 0.0, m_vZoom = 0.0;
    double m_iPan = 0.0, m_iTilt = 0.0; // integral terms (units/s)
    double m_tLast = 0.0;
    bool m_hasLast = false;
    ControlOutput m_last;
};

// Turns controller velocities into ONVIF commands, rate-limited:
//  - Continuous: ContinuousMove with normalized speeds (-1..1). The camera's speed at 1.0
//    (ONVIF units per second) is unknown and differs per model (and often per zoom), so it
//    is estimated online from GetStatus while a constant command runs.
//  - Absolute: small AbsoluteMove steps towards pose + velocity * lookahead, for cameras
//    whose ContinuousMove is jerky or unsupported.
struct DriveParams {
    bool absoluteSteps = false;
    double panUnitsPerSec = 0.6;  // initial guess of the speed at ContinuousMove 1.0
    double tiltUnitsPerSec = 0.6;
    double zoomUnitsPerSec = 0.5;
    bool estimateSpeed = true;
    double minInterval = 0.15;    // s between commands
    double resendInterval = 1.0;  // s: refresh an unchanged non-zero command (camera timeouts)
    double minChange = 0.004;     // normalized speed change worth a new command (absolute part)
    double minChangeRel = 0.12;   // ... or this fraction of the current speed, whichever is larger
    double minSpeed = 0.01;       // |speed| below this is sent as 0
    double lookahead = 0.6;       // s (absolute mode): how far ahead each AbsoluteMove aims
};

struct DriveCommand {
    enum class Kind { None, Continuous, Absolute, Stop };
    Kind kind = Kind::None;
    double pan = 0.0, tilt = 0.0, zoom = 0.0; // Continuous: normalized speeds
    refcam::PtzPose target;                   // Absolute
    double speed = 1.0;                       // Absolute: normalized pan/tilt speed (0..1)
};

class PtzVelocityDriver {
public:
    explicit PtzVelocityDriver(DriveParams p = DriveParams()) : m_p(p) {}
    const DriveParams &params() const { return m_p; }
    void setParams(const DriveParams &p) { m_p = p; }
    void reset();

    DriveCommand drive(double t, const ControlOutput &v, const refcam::PtzPose &camera,
                       const refcam::PtzLimitsBox *limits = nullptr);
    DriveCommand stop(double t);
    // Feed GetStatus results (speed estimation).
    void onPose(double t, const refcam::PtzPose &p);
    // Displacement (ONVIF units) the commands sent between t0 and t1 should have produced
    // (integral of the commanded speeds x the estimated speed scale).
    void expectedDisplacement(double t0, double t1, double &dp, double &dt, double &dz) const;
    double panScale() const { return m_panScale; }
    double tiltScale() const { return m_tiltScale; }

private:
    DriveParams m_p;
    double m_panScale = 0.6, m_tiltScale = 0.6, m_zoomScale = 0.5;
    bool m_scalesInit = false;
    double m_sp = 0.0, m_st = 0.0, m_sz = 0.0; // last sent speeds
    double m_tSent = -1e9;
    double m_tCmdChange = -1e9;
    bool m_moving = false;
    refcam::PtzPose m_lastTarget;
    bool m_hasPose = false;
    double m_tPose = 0.0;
    refcam::PtzPose m_pose;
    struct SentSpeed {
        double t, pan, tilt, zoom;
    };
    std::deque<SentSpeed> m_history; // commanded normalized speeds over time (speed estimation)
    void record(double t);
    double integrate(double a, double b, int axis) const;
};

} // namespace netdev::facetrack
