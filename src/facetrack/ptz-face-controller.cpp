#include "facetrack/ptz-face-controller.hpp"

#include <algorithm>
#include <cmath>

namespace netdev::facetrack {

void PtzFaceController::reset()
{
    m_has = false;
    m_hasZoomGoal = false;
    m_holding = true;
    m_targetMoving = false;
    m_outsideSince = -1.0;
    m_speedViews = 0.0;
    m_track.clear();
    m_fastSince = -1.0;
    m_zoomHolding = true;
    m_vPan = m_vTilt = m_vZoom = 0.0;
    m_iPan = m_iTilt = 0.0;
    m_hasLast = false;
}

void PtzFaceController::observe(double t, double pan, double tilt, double zoomGoal, double hfovUnits, double vfovUnits)
{
    const double hv = std::max(1e-6, hfovUnits), vv = std::max(1e-6, vfovUnits);
    const double rP = std::pow(m_p.measNoiseViews * hv, 2.0);
    const double rT = std::pow(m_p.measNoiseViews * vv, 2.0);
    if (!m_has || t < m_tObs - 1e-9) {
        m_kp.init(pan, rP, std::pow(0.2 * hv, 2.0));
        m_kt.init(tilt, rT, std::pow(0.2 * vv, 2.0));
        m_has = true;
    } else {
        const double dt = t - m_tObs;
        m_kp.predict(dt, m_p.targetAccelViews * hv);
        m_kt.predict(dt, m_p.targetAccelViews * vv);
        m_kp.update(pan, rP);
        m_kt.update(tilt, rT);
    }
    m_tObs = t;
    // Speed over the motion window, from the filtered positions (views/s).
    m_track.push_back({t, m_kp.x, m_kt.x});
    while (m_track.size() > 2 && m_track[1][0] <= t - m_p.motionWindowSec) {
        m_track.pop_front();
    }
    const auto &old = m_track.front();
    const double span = t - old[0];
    m_speedViews = span >= 0.5 * m_p.motionWindowSec
                       ? std::hypot((m_kp.x - old[1]) / hv, (m_kt.x - old[2]) / vv) / span
                       : 0.0;
    if (!m_hasZoomGoal) {
        m_zoomGoal = zoomGoal;
        m_hasZoomGoal = true;
    } else {
        m_zoomGoal += 0.35 * (zoomGoal - m_zoomGoal); // detections jitter in size: smooth
    }
}

bool PtzFaceController::predictedTarget(double t, double &pan, double &tilt) const
{
    if (!m_has) {
        return false;
    }
    const double dt = std::clamp(t - m_tObs, 0.0, 1.0);
    pan = m_kp.x + m_kp.v * dt;
    tilt = m_kt.x + m_kt.v * dt;
    return true;
}

ControlOutput PtzFaceController::update(double tNow, const refcam::PtzPose &cam, const refcam::FovModel &fov,
                                        double zoomMin, double zoomMax)
{
    ControlOutput out;
    const double dt = m_hasLast ? std::clamp(tNow - m_tLast, 0.0, 0.5) : 0.0;
    m_tLast = tNow;
    m_hasLast = true;
    if (!m_has || !fov.isValid()) {
        // Nothing to follow: decelerate to a stop.
        m_vPan = m_vTilt = m_vZoom = 0.0;
        return out;
    }
    const double hv = std::max(1e-6, fov.hfovUnits(cam.zoom));
    const double vv = std::max(1e-6, fov.vfovUnits(cam.zoom));

    // Is the person walking? (velocity estimate, with hysteresis: detection noise alone
    // must not make a still person "move").
    const bool fresh = (tNow - m_tObs) < 1.0;
    const double vtP = fresh ? m_kp.v : 0.0, vtT = fresh ? m_kt.v : 0.0;
    const double targetSpeedViews = std::hypot(vtP / hv, vtT / vv);
    const double speed = fresh ? m_speedViews : 0.0;
    // Onset: the window speed, or the instantaneous (Kalman) speed sustained for a moment
    // (a single noisy detection makes a short velocity spike, walking does not).
    if (targetSpeedViews > m_p.movingSpeedViews) {
        if (m_fastSince < 0.0) {
            m_fastSince = tNow;
        }
    } else {
        m_fastSince = -1.0;
    }
    const bool sustained = m_fastSince >= 0.0 && tNow - m_fastSince >= m_p.movingConfirmSec;
    if (!m_targetMoving && (speed > m_p.movingSpeedViews || sustained)) {
        m_targetMoving = true;
    } else if (m_targetMoving && speed < m_p.stillSpeedViews && targetSpeedViews < m_p.stillSpeedViews) {
        m_targetMoving = false;
    }
    const bool moving = m_targetMoving;
    double tp = m_kp.x, tt = m_kt.x;
    if (moving) {
        predictedTarget(tNow, tp, tt); // extrapolate over the stream delay
    }
    const double ePan = tp - cam.pan, eTilt = tt - cam.tilt;
    out.errPanViews = ePan / hv;
    out.errTiltViews = eTilt / vv;
    const double r = std::hypot(out.errPanViews, out.errTiltViews);
    if (m_holding && r > m_p.deadZoneExit) {
        if (m_outsideSince < 0.0) {
            m_outsideSince = tNow;
        }
        if (tNow - m_outsideSince >= m_p.deadZoneExitSec || r > 2.5 * m_p.deadZoneExit) {
            m_holding = false;
        }
    } else if (m_holding) {
        m_outsideSince = -1.0;
    } else if (r < m_p.deadZoneEnter) {
        m_holding = true;
        m_outsideSince = -1.0;
    }
    double wantP = 0.0, wantT = 0.0;
    if (!m_holding || moving) {
        // Integral action while following (anti-windup: clamped, bled off when holding).
        const double iMaxP = m_p.maxIntegralViews * hv, iMaxT = m_p.maxIntegralViews * vv;
        m_iPan = std::clamp(m_iPan + m_p.ki * ePan * dt, -iMaxP, iMaxP);
        m_iTilt = std::clamp(m_iTilt + m_p.ki * eTilt * dt, -iMaxT, iMaxT);
    } else {
        const double bleed = std::exp(-dt / 0.5);
        m_iPan *= bleed;
        m_iTilt *= bleed;
    }
    if (!m_holding || moving) {
        // Outside the dead zone, or inside it while the person walks (glide with them
        // instead of stop-and-go). The target's velocity is only fed forward while it is
        // really moving: on a still person it is just detection noise.
        const double ff = moving ? m_p.feedforward : 0.0;
        wantP = ff * vtP + m_p.kp * ePan + m_iPan;
        wantT = ff * vtT + m_p.kp * eTilt + m_iTilt;
    }
    const double maxP = m_p.maxSpeedViews * hv, maxT = m_p.maxSpeedViews * vv;
    wantP = std::clamp(wantP, -maxP, maxP);
    wantT = std::clamp(wantT, -maxT, maxT);
    const double accP = m_p.maxAccelViews * hv * dt, accT = m_p.maxAccelViews * vv * dt;
    if (dt > 0.0) {
        m_vPan += std::clamp(wantP - m_vPan, -accP, accP);
        m_vTilt += std::clamp(wantT - m_vTilt, -accT, accT);
    } else {
        m_vPan = wantP;
        m_vTilt = wantT;
    }

    // Zoom: compare fields of view (log ratio), dead zone with hysteresis.
    double wantZ = 0.0;
    if (m_hasZoomGoal) {
        const double goal = std::clamp(m_zoomGoal, zoomMin, zoomMax);
        const double ratio = std::log(std::max(1e-9, fov.vfovUnits(cam.zoom)) / std::max(1e-9, fov.vfovUnits(goal)));
        if (m_zoomHolding && std::abs(ratio) > m_p.zoomDeadExit) {
            m_zoomHolding = false;
        } else if (!m_zoomHolding && std::abs(ratio) < m_p.zoomDeadEnter) {
            m_zoomHolding = true;
        }
        if (!m_zoomHolding) {
            wantZ = std::clamp(m_p.zoomKp * (goal - cam.zoom), -m_p.zoomMaxRate, m_p.zoomMaxRate);
            if (wantZ > 0.0 && r > m_p.zoomInMaxError) {
                wantZ = 0.0; // never zoom in while the face is off-center: it would leave the view
            }
        }
    }
    const double accZ = m_p.zoomAccel * dt;
    m_vZoom = dt > 0.0 ? m_vZoom + std::clamp(wantZ - m_vZoom, -accZ, accZ) : wantZ;

    out.vPan = m_vPan;
    out.vTilt = m_vTilt;
    out.vZoom = m_vZoom;
    out.holding = m_holding;
    out.zoomHolding = m_zoomHolding;
    m_last = out;
    return out;
}

void PtzVelocityDriver::reset()
{
    m_sp = m_st = m_sz = 0.0;
    m_tSent = -1e9;
    m_tCmdChange = -1e9;
    m_moving = false;
    m_hasPose = false;
    m_history.clear();
}

void PtzVelocityDriver::expectedDisplacement(double t0, double t1, double &dp, double &dt, double &dz) const
{
    dp = dt = dz = 0.0;
    if (t1 <= t0) {
        return;
    }
    const double sp = m_scalesInit ? m_panScale : m_p.panUnitsPerSec;
    const double st = m_scalesInit ? m_tiltScale : m_p.tiltUnitsPerSec;
    const double sz = m_scalesInit ? m_zoomScale : m_p.zoomUnitsPerSec;
    dp = sp * integrate(t0, t1, 0);
    dt = st * integrate(t0, t1, 1);
    dz = sz * integrate(t0, t1, 2);
}

DriveCommand PtzVelocityDriver::stop(double t)
{
    DriveCommand c;
    if (m_moving || m_sp != 0.0 || m_st != 0.0 || m_sz != 0.0) {
        c.kind = DriveCommand::Kind::Stop;
        m_tSent = t;
        m_tCmdChange = t;
    }
    m_sp = m_st = m_sz = 0.0;
    m_moving = false;
    record(t);
    return c;
}

void PtzVelocityDriver::record(double t)
{
    // A new command replaces whatever was planned after it (absolute moves plan their end).
    while (!m_history.empty() && m_history.back().t >= t) {
        m_history.pop_back();
    }
    m_history.push_back(SentSpeed{t, m_sp, m_st, m_sz});
    while (m_history.size() > 2 && m_history[1].t < t - 3.0) {
        m_history.pop_front();
    }
}

double PtzVelocityDriver::integrate(double a, double b, int axis) const
{
    double sum = 0.0;
    for (size_t i = 0; i < m_history.size(); ++i) {
        const double s0 = std::max(a, m_history[i].t);
        const double s1 = std::min(b, i + 1 < m_history.size() ? m_history[i + 1].t : b);
        if (s1 <= s0) {
            continue;
        }
        const double v = axis == 0 ? m_history[i].pan : (axis == 1 ? m_history[i].tilt : m_history[i].zoom);
        sum += v * (s1 - s0);
    }
    return sum;
}

DriveCommand PtzVelocityDriver::drive(double t, const ControlOutput &v, const refcam::PtzPose &cam,
                                      const refcam::PtzLimitsBox *limits)
{
    if (!m_scalesInit) {
        m_panScale = m_p.panUnitsPerSec;
        m_tiltScale = m_p.tiltUnitsPerSec;
        m_zoomScale = m_p.zoomUnitsPerSec;
        m_scalesInit = true;
    }
    DriveCommand c;
    if (t - m_tSent < m_p.minInterval) {
        return c;
    }
    const auto norm = [&](double vel, double scale) {
        double s = vel / std::max(1e-6, scale);
        s = std::clamp(s, -1.0, 1.0);
        return std::abs(s) < m_p.minSpeed ? 0.0 : s;
    };
    if (m_p.absoluteSteps) {
        // AbsoluteMove a short distance ahead (velocity x lookahead) at the speed the
        // controller wants; refreshed before the camera gets there, so it glides.
        const double sp = norm(v.vPan, m_panScale), st = norm(v.vTilt, m_tiltScale), sz = norm(v.vZoom, m_zoomScale);
        if (sp == 0.0 && st == 0.0 && sz == 0.0) {
            return stop(t);
        }
        const double change = std::max({std::abs(sp - m_sp), std::abs(st - m_st), std::abs(sz - m_sz)});
        const double level = std::max({std::abs(sp), std::abs(st), std::abs(sz), std::abs(m_sp), std::abs(m_st), std::abs(m_sz)});
        const double threshold = std::max(m_p.minChange, m_p.minChangeRel * level);
        if (change < threshold && t - m_tSent < 0.5 * m_p.lookahead) {
            return c;
        }
        refcam::PtzPose target = cam;
        target.pan += sp * m_panScale * m_p.lookahead;
        target.tilt += st * m_tiltScale * m_p.lookahead;
        target.zoom += sz * m_zoomScale * m_p.lookahead;
        target.hasZoom = sz != 0.0;
        if (limits) {
            target.pan = std::clamp(target.pan, limits->panMin, limits->panMax);
            target.tilt = std::clamp(target.tilt, limits->tiltMin, limits->tiltMax);
            target.zoom = std::clamp(target.zoom, limits->zoomMin, limits->zoomMax);
        }
        c.kind = DriveCommand::Kind::Absolute;
        c.target = target;
        c.speed = std::clamp(std::max(std::abs(sp), std::abs(st)), 0.05, 1.0);
        m_lastTarget = target;
        m_sp = sp;
        m_st = st;
        m_sz = sz;
        m_tSent = t;
        m_moving = true;
        record(t);
        // Planned end of the move (if no new command comes first).
        m_history.push_back(SentSpeed{t + m_p.lookahead, 0.0, 0.0, 0.0});
        return c;
    }
    const double sp = norm(v.vPan, m_panScale), st = norm(v.vTilt, m_tiltScale), sz = norm(v.vZoom, m_zoomScale);
    const bool zero = sp == 0.0 && st == 0.0 && sz == 0.0;
    if (zero) {
        return stop(t);
    }
    const double change = std::max({std::abs(sp - m_sp), std::abs(st - m_st), std::abs(sz - m_sz)});
    const double level = std::max({std::abs(sp), std::abs(st), std::abs(sz), std::abs(m_sp), std::abs(m_st), std::abs(m_sz)});
    const double threshold = std::max(m_p.minChange, m_p.minChangeRel * level);
    if (change < threshold && t - m_tSent < m_p.resendInterval) {
        return c;
    }
    c.kind = DriveCommand::Kind::Continuous;
    c.pan = sp;
    c.tilt = st;
    c.zoom = sz;
    if (change >= threshold) {
        m_tCmdChange = t;
    }
    m_sp = sp;
    m_st = st;
    m_sz = sz;
    m_tSent = t;
    m_moving = true;
    record(t);
    return c;
}

void PtzVelocityDriver::onPose(double t, const refcam::PtzPose &p)
{
    if (m_hasPose && m_p.estimateSpeed && m_scalesInit && !m_history.empty() &&
        m_history.front().t <= m_tPose) {
        const double dt = t - m_tPose;
        if (dt > 0.05 && dt < 1.5) {
            // Displacement reported by the camera vs the integral of the commanded speed.
            const auto learn = [&](double delta, int axis, double &scale) {
                const double expected = integrate(m_tPose, t, axis); // normalized speed x seconds
                if (std::abs(expected) < 0.012 || delta * expected <= 0.0) {
                    return;
                }
                const double ratio = std::clamp(delta / expected / scale, 0.5, 2.0);
                scale = std::clamp(scale * std::pow(ratio, 0.35), 0.02, 10.0);
            };
            learn(p.pan - m_pose.pan, 0, m_panScale);
            learn(p.tilt - m_pose.tilt, 1, m_tiltScale);
            if (p.hasZoom && m_pose.hasZoom) {
                learn(p.zoom - m_pose.zoom, 2, m_zoomScale);
            }
        }
    }
    m_pose = p;
    m_tPose = t;
    m_hasPose = true;
}

} // namespace netdev::facetrack
