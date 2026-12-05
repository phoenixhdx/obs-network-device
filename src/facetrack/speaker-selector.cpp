#include "facetrack/speaker-selector.hpp"

#include <cmath>

namespace netdev::facetrack {

namespace {

double wrap01(double u)
{
    u = std::fmod(u, 1.0);
    return u < 0.0 ? u + 1.0 : u;
}

// Signed shortest step from a to b on the circle, in (-0.5, 0.5].
double circularDelta(double a, double b)
{
    double d = wrap01(b) - wrap01(a);
    if (d > 0.5) {
        d -= 1.0;
    } else if (d <= -0.5) {
        d += 1.0;
    }
    return d;
}

} // namespace

double circularDistance(double u0, double u1)
{
    return std::fabs(circularDelta(u0, u1));
}

void SpeakerSelector::reset()
{
    m_haveDir = false;
    m_lastSwitch = -1e9;
}

int SpeakerSelector::update(double t, bool speaking, double u, const std::vector<Box> &faces,
                            const std::vector<double> &trackedU)
{
    if (!speaking) {
        m_haveDir = false; // a pause starts a new hold
        return -1;
    }
    const double tol = m_p.toleranceDeg / 360.0;
    if (!m_haveDir || circularDistance(u, m_dirU) > tol) {
        m_haveDir = true;
        m_dirU = wrap01(u);
        m_since = t;
        return -1;
    }
    m_dirU = wrap01(m_dirU + 0.3 * circularDelta(m_dirU, u)); // DOA jitters a few degrees
    if (t - m_since < m_p.holdSec || t - m_lastSwitch < m_p.cooldownSec) {
        return -1;
    }
    for (double tu : trackedU) {
        if (circularDistance(tu, m_dirU) <= tol) {
            return -1; // already on that person
        }
    }
    // Several faces in that direction (one behind the other): the biggest is the nearest.
    int best = -1;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i) {
        const Box &b = faces[static_cast<size_t>(i)];
        if (circularDistance(b.cx(), m_dirU) <= tol && (best < 0 || b.w > faces[static_cast<size_t>(best)].w)) {
            best = i;
        }
    }
    if (best >= 0) {
        m_lastSwitch = t;
    }
    return best;
}

} // namespace netdev::facetrack
