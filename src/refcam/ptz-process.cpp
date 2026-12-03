#include "refcam/ptz-process.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace netdev::refcam {

namespace {

std::string fmt(const char *f, double a, double b = 0.0, double c = 0.0)
{
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b, c);
    return buf;
}

PtzPose clampPose(PtzPose p, const PtzLimitsBox &l)
{
    p.pan = std::clamp(p.pan, l.panMin, l.panMax);
    p.tilt = std::clamp(p.tilt, l.tiltMin, l.tiltMax);
    p.zoom = std::clamp(p.zoom, l.zoomMin, l.zoomMax);
    return p;
}

} // namespace

// ---------------------------------------------------------------------------
// FovCalibrator
// ---------------------------------------------------------------------------

FovCalibrator::FovCalibrator(FovCalibrationParams params) : m_p(std::move(params))
{
    if (m_p.zooms.empty()) {
        m_p.zooms.push_back(0.0);
    }
}

PtzPose FovCalibrator::poseFor(bool second) const
{
    PtzPose p = m_base;
    p.zoom = m_p.zooms[m_zoomIdx];
    p.hasZoom = true;
    const double half = 0.5 * m_delta * (second ? 1.0 : -1.0);
    if (m_axis == 0) {
        const double lo = m_p.limits.panMin + 0.5 * m_delta;
        const double hi = m_p.limits.panMax - 0.5 * m_delta;
        p.pan = std::clamp(m_base.pan, std::min(lo, hi), std::max(lo, hi)) + half;
    } else {
        const double lo = m_p.limits.tiltMin + 0.5 * m_delta;
        const double hi = m_p.limits.tiltMax - 0.5 * m_delta;
        p.tilt = std::clamp(m_base.tilt, std::min(lo, hi), std::max(lo, hi)) + half;
    }
    return p;
}

PtzStep FovCalibrator::begin(const PtzPose &current)
{
    m_start = current;
    m_base = m_p.useBasePose ? m_p.basePose : current;
    m_zoomIdx = 0;
    m_axis = 0;
    m_attempt = 0;
    m_delta = m_p.initialDelta;
    m_samples.clear();
    m_panOnlyCount = 0;
    m_lastPanGain = 0.0;
    m_lastTiltGain = 0.0;
    m_log.clear();
    m_finished = false;
    return startMeasurement();
}

PtzStep FovCalibrator::startMeasurement()
{
    m_phase = 0;
    return PtzStep::move(poseFor(false), std::string("Measuring field of view (") + (m_axis == 0 ? "pan" : "tilt") +
                                             fmt(") at zoom %.2f, step %.3f", m_p.zooms[m_zoomIdx], m_delta));
}

PtzStep FovCalibrator::afterMove(const PtzPose &reported)
{
    if (m_phase == 4) {
        m_finished = true;
        return PtzStep::done("Field of view measured");
    }
    if (m_phase == 0) {
        m_repA = reported;
        m_phase = 1;
        return PtzStep::capture("capture A");
    }
    m_repB = reported;
    m_phase = 3;
    return PtzStep::capture("capture B");
}

PtzStep FovCalibrator::afterCapture(const GrayFrame &frame)
{
    if (m_phase == 1) {
        m_frameA = frame;
        m_phase = 2;
        return PtzStep::move(poseFor(true), "second position");
    }

    const ShiftResult sh = phaseCorrelate(m_frameA, frame, m_p.workWidth, m_p.minResponse);
    const double commanded = m_delta;
    double actual = (m_axis == 0) ? (m_repB.pan - m_repA.pan) : (m_repB.tilt - m_repA.tilt);
    if (!(std::abs(actual) > 0.25 * commanded) || std::abs(actual) > 4.0 * commanded) {
        actual = commanded; // camera did not report a fresh position: trust the command
    }
    const double shift = (frame.width > 0 && frame.height > 0)
                             ? ((m_axis == 0) ? sh.dx / frame.width : sh.dy / frame.height)
                             : 0.0;
    const char *axisName = (m_axis == 0) ? "pan" : "tilt";

    ++m_attempt;
    if (!sh.ok) {
        m_log.push_back(std::string(axisName) + fmt(" zoom %.2f: no reliable correlation (response %.3f)",
                                                    m_p.zooms[m_zoomIdx], sh.response));
        if (m_attempt < m_p.maxAttempts) {
            m_delta *= 0.5;
            return startMeasurement();
        }
        return finishOrNext();
    }
    if (std::abs(shift) < m_p.minShift && m_attempt < m_p.maxAttempts) {
        const double f = std::clamp(m_p.targetShift / std::max(std::abs(shift), 0.004), 1.5, 5.0);
        m_delta *= f;
        return startMeasurement();
    }
    if (std::abs(shift) > m_p.maxShift && m_attempt < m_p.maxAttempts) {
        m_delta *= m_p.targetShift / std::abs(shift);
        return startMeasurement();
    }
    if (std::abs(shift) < 0.5 * m_p.minShift) {
        m_log.push_back(std::string(axisName) + fmt(" zoom %.2f: image did not move (%.4f)", m_p.zooms[m_zoomIdx], shift));
        return finishOrNext();
    }

    const double gain = shift / actual;
    m_log.push_back(std::string(axisName) + fmt(" zoom %.2f: gain %.4f", m_p.zooms[m_zoomIdx], gain) +
                    fmt(" (shift %.3f, response %.3f)", shift, sh.response));
    if (m_axis == 0) {
        m_pendingPanGain = gain;
        m_lastPanGain = gain;
        if (!m_p.measureTilt) {
            ++m_panOnlyCount;
            return finishOrNext();
        }
        m_axis = 1;
        m_attempt = 0;
        // Tilt usually covers fewer units per view than pan; start conservative.
        m_delta = (m_lastTiltGain != 0.0) ? m_p.targetShift / std::abs(m_lastTiltGain) * 0.6
                                          : m_p.targetShift / std::abs(gain) * 0.5;
        return startMeasurement();
    }
    m_lastTiltGain = gain;
    m_samples.push_back(FovSample{m_p.zooms[m_zoomIdx], m_pendingPanGain, gain});
    return finishOrNext();
}

PtzStep FovCalibrator::finishOrNext()
{
    // Move on to the next zoom (pan axis first).
    ++m_zoomIdx;
    m_axis = 0;
    m_attempt = 0;
    m_pendingPanGain = 0.0;
    if (m_zoomIdx < m_p.zooms.size()) {
        const double prevZoom = m_p.zooms[m_zoomIdx - 1];
        const double nextZoom = m_p.zooms[m_zoomIdx];
        if (m_lastPanGain != 0.0) {
            // Predict from the last gain (FOV shrinks when zooming in): start at half.
            m_delta = m_p.targetShift / std::abs(m_lastPanGain) * (nextZoom > prevZoom ? 0.5 : 1.0);
        } else {
            m_delta = m_p.initialDelta;
        }
        return startMeasurement();
    }
    m_model.setSamples(m_samples);
    if (!m_model.isValid() && !(m_p.measureTilt == false && m_panOnlyCount > 0)) {
        return PtzStep::failed("Could not measure the field of view: the PTZ image did not show a usable "
                               "translation. Point the PTZ at a textured, static area and retry.");
    }
    if (m_p.restoreStartPose) {
        m_phase = 4;
        PtzPose back = m_start;
        back.hasZoom = true;
        return PtzStep::move(back, "Returning to the start position");
    }
    m_finished = true;
    return PtzStep::done("Field of view measured");
}

double FovCalibrator::progress() const
{
    if (m_finished) {
        return 1.0;
    }
    const double perZoom = 1.0 / static_cast<double>(m_p.zooms.size());
    return std::min(0.99, (static_cast<double>(m_zoomIdx) + 0.5 * m_axis) * perZoom);
}

// ---------------------------------------------------------------------------
// VisualServo
// ---------------------------------------------------------------------------

VisualServo::VisualServo(const FovModel &fov, ServoParams params) : m_fov(fov), m_p(std::move(params)) {}

void VisualServo::setStartPose(const PtzPose &pose)
{
    m_hasStart = true;
    m_startPose = pose;
}

PtzStep VisualServo::begin(const PtzPose &current)
{
    m_pose = current;
    m_converged = false;
    m_iter = 0;
    m_lost = 0;
    m_hasPrev = false;
    if (!m_fov.isValid()) {
        return PtzStep::failed("PTZ field of view is not calibrated yet");
    }
    const double z = m_p.setZoom ? m_p.zoom : current.zoom;
    m_gx = m_fov.panGain(z);
    m_gy = m_fov.tiltGain(z);
    if (m_hasStart) {
        PtzPose p = m_startPose;
        p.zoom = z;
        p.hasZoom = m_p.setZoom;
        return PtzStep::move(clampPose(p, m_p.limits), "Moving to the predicted position");
    }
    if (m_p.setZoom && (!current.hasZoom || std::abs(current.zoom - m_p.zoom) > 0.005)) {
        PtzPose p = current;
        p.zoom = m_p.zoom;
        p.hasZoom = true;
        return PtzStep::move(clampPose(p, m_p.limits), "Setting calibration zoom");
    }
    return PtzStep::capture("Looking for the target");
}

PtzStep VisualServo::afterMove(const PtzPose &reported)
{
    const double z = m_pose.zoom;
    m_pose = reported;
    if (!reported.hasZoom) {
        m_pose.zoom = m_p.setZoom ? m_p.zoom : z;
    }
    return PtzStep::capture("Looking for the target");
}

PtzStep VisualServo::afterCapture(const GrayFrame &frame)
{
    const BlobResult b = detectBrightBlob(frame, m_p.blob);
    m_lastBlob = b;
    if (!b.found || b.ambiguous) {
        ++m_lost;
        if (m_lost >= m_p.maxLostFrames) {
            return PtzStep::failed(b.found ? "Several bright points in the PTZ image; cannot tell which is the target"
                                           : "Target not visible in the PTZ image (" + b.reason + ")");
        }
        return PtzStep::capture("Target not found, retrying");
    }
    m_lost = 0;

    // Secant (Broyden-like) correction of the gains from the motion just observed.
    if (m_hasPrev) {
        const double dPan = m_pose.pan - m_prevPose.pan;
        const double dTilt = m_pose.tilt - m_prevPose.tilt;
        const double dx = b.x - m_prevBlob.x;
        const double dy = b.y - m_prevBlob.y;
        if (std::abs(dPan) > 1e-4 && std::abs(dx) > 0.02) {
            const double g = dx / dPan;
            if (g * m_gx > 0 && std::abs(g / m_gx) > 0.25 && std::abs(g / m_gx) < 4.0) {
                m_gx = (m_gx < 0 ? -1.0 : 1.0) * std::sqrt(std::abs(g * m_gx));
            }
        }
        if (std::abs(dTilt) > 1e-4 && std::abs(dy) > 0.02) {
            const double g = dy / dTilt;
            if (g * m_gy > 0 && std::abs(g / m_gy) > 0.25 && std::abs(g / m_gy) < 4.0) {
                m_gy = (m_gy < 0 ? -1.0 : 1.0) * std::sqrt(std::abs(g * m_gy));
            }
        }
    }

    const double ex = b.x - 0.5;
    const double ey = b.y - 0.5;
    m_lastError = std::max(std::abs(ex), std::abs(ey));
    if (std::abs(ex) <= m_p.tolerance && std::abs(ey) <= m_p.tolerance) {
        m_converged = true;
        return PtzStep::done(fmt("Target centered (error %.2f%% of the view, %.0f moves)", m_lastError * 100.0,
                                 static_cast<double>(m_iter)));
    }
    if (m_iter >= m_p.maxIterations) {
        return PtzStep::failed(fmt("Did not converge after %.0f moves (error %.1f%% of the view)",
                                   static_cast<double>(m_iter), m_lastError * 100.0));
    }
    ++m_iter;

    double sx = std::clamp(-ex, -m_p.maxStepFraction, m_p.maxStepFraction);
    double sy = std::clamp(-ey, -m_p.maxStepFraction, m_p.maxStepFraction);
    PtzPose next = m_pose;
    next.pan += sx / m_gx;
    next.tilt += sy / m_gy;
    next.hasZoom = false;
    next = clampPose(next, m_p.limits);
    m_prevBlob = Vec2{b.x, b.y};
    m_prevPose = m_pose;
    m_hasPrev = true;
    return PtzStep::move(next, fmt("Centering: error %.1f%% / %.1f%%", ex * 100.0, ey * 100.0));
}

double VisualServo::progress() const
{
    if (m_converged) {
        return 1.0;
    }
    return std::clamp(1.0 - m_lastError / 0.5, 0.0, 0.95);
}

PtzPose centerOnImagePoint(const PtzPose &current, double x, double y, const FovModel &fov,
                           const PtzLimitsBox &limits)
{
    PtzPose p = current;
    if (!fov.isValid()) {
        return p;
    }
    p.pan += (0.5 - x) / fov.panGain(current.zoom);
    p.tilt += (0.5 - y) / fov.tiltGain(current.zoom);
    p.hasZoom = false;
    return clampPose(p, limits);
}

} // namespace netdev::refcam
