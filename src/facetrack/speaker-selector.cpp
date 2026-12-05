#include "facetrack/speaker-selector.hpp"

#include <algorithm>
#include <cmath>

namespace netdev::facetrack {

namespace {

constexpr double kDecaySec = 2.0;    // speech evidence time constant
constexpr double kNobody = 0.15;     // "nobody there" weight: reflections, off-camera voices
constexpr double kSeatForget = 20.0; // s without being detected before a seat is dropped
constexpr size_t kMaxResiduals = 60;
constexpr size_t kMinResiduals = 12;
constexpr double kMaxBias = 45.0 / 360.0;

double wrap01(double u)
{
    u = std::fmod(u, 1.0);
    return u < 0.0 ? u + 1.0 : u;
}

double median(std::vector<double> v)
{
    if (v.empty()) {
        return 0.0;
    }
    const size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + static_cast<long>(mid), v.end());
    return v[mid];
}

} // namespace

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

double circularDistance(double u0, double u1)
{
    return std::fabs(circularDelta(u0, u1));
}

void SpeakerSelector::reset()
{
    for (Seat &s : m_seats) {
        s.score = 0.0;
    }
    m_lastT = -1.0;
    m_lastSwitch = -1e9;
    m_leader = -1;
}

void SpeakerSelector::resetBias()
{
    m_residuals.clear();
    m_bias = 0.0;
    m_spread = 0.0;
    m_biasReady = false;
}

void SpeakerSelector::updateSeats(double t, const std::vector<Box> &faces)
{
    for (Seat &s : m_seats) {
        s.faceIndex = -1;
    }
    // Greedy nearest match, in box sizes (a face moves a little while sitting).
    struct Pair {
        double d;
        int face;
        size_t seat;
    };
    std::vector<Pair> pairs;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i) {
        const Box &b = faces[static_cast<size_t>(i)];
        for (size_t k = 0; k < m_seats.size(); ++k) {
            const Seat &s = m_seats[k];
            const double du = circularDistance(s.u, b.cx()) / std::max(1e-4, std::max(s.w, b.w));
            const double dv = std::fabs(s.v - b.cy()) / std::max(1e-4, std::max(s.h, b.h));
            if (du <= 1.2 && dv <= 1.2) {
                pairs.push_back({du + dv, i, k});
            }
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) { return a.d < b.d; });
    std::vector<bool> faceUsed(faces.size(), false);
    for (const Pair &p : pairs) {
        Seat &s = m_seats[p.seat];
        if (faceUsed[static_cast<size_t>(p.face)] || s.faceIndex >= 0) {
            continue;
        }
        const Box &b = faces[static_cast<size_t>(p.face)];
        faceUsed[static_cast<size_t>(p.face)] = true;
        s.faceIndex = p.face;
        s.u = wrap01(s.u + 0.3 * circularDelta(s.u, b.cx()));
        s.v += 0.3 * (b.cy() - s.v);
        s.w += 0.3 * (b.w - s.w);
        s.h += 0.3 * (b.h - s.h);
        s.lastSeen = t;
    }
    for (int i = 0; i < static_cast<int>(faces.size()); ++i) {
        if (faceUsed[static_cast<size_t>(i)]) {
            continue;
        }
        const Box &b = faces[static_cast<size_t>(i)];
        Seat s;
        s.id = m_nextSeatId++;
        s.u = wrap01(b.cx());
        s.v = b.cy();
        s.w = b.w;
        s.h = b.h;
        s.lastSeen = t;
        s.faceIndex = i;
        m_seats.push_back(s);
    }
    m_seats.erase(std::remove_if(m_seats.begin(), m_seats.end(),
                                 [t](const Seat &s) { return t - s.lastSeen > kSeatForget; }),
                  m_seats.end());
}

// A sample clearly near one seat (and far from any other direction) measures the DOA error.
void SpeakerSelector::learnBias(double rawU)
{
    const double tol = m_p.toleranceDeg / 360.0;
    int nearest = -1;
    double d1 = 1.0;
    for (int k = 0; k < static_cast<int>(m_seats.size()); ++k) {
        const double d = circularDistance(rawU, m_seats[static_cast<size_t>(k)].u);
        if (d < d1) {
            d1 = d;
            nearest = k;
        }
    }
    if (nearest < 0 || d1 > 2.0 * tol) {
        return;
    }
    const double su = m_seats[static_cast<size_t>(nearest)].u;
    double d2 = 1.0;
    for (const Seat &s : m_seats) {
        if (circularDistance(s.u, su) > tol / 2.0) {
            d2 = std::min(d2, circularDistance(rawU, s.u));
        }
    }
    if (d2 < d1 + tol) {
        return; // between two people: says nothing about the error
    }
    m_residuals.push_back(circularDelta(rawU, su));
    if (m_residuals.size() > kMaxResiduals) {
        m_residuals.pop_front();
    }
    if (m_residuals.size() < kMinResiduals) {
        return;
    }
    const std::vector<double> r(m_residuals.begin(), m_residuals.end());
    const double med = median(r);
    std::vector<double> dev;
    dev.reserve(r.size());
    for (double x : r) {
        dev.push_back(std::fabs(x - med));
    }
    m_spread = median(dev);
    // Consistent residuals: a fixed offset (Yaw vs DOA zero). Scattered ones (a mirrored
    // angle, a wrong lens order) cannot be fixed by an offset: leave the DOA as it is.
    m_biasReady = m_spread <= tol;
    m_bias = m_biasReady ? std::clamp(med, -kMaxBias, kMaxBias) : 0.0;
}

int SpeakerSelector::update(double t, bool speaking, double u, const std::vector<Box> &faces,
                            const std::vector<double> &trackedU)
{
    const double tol = m_p.toleranceDeg / 360.0;
    const double dt = m_lastT < 0.0 ? 0.1 : std::clamp(t - m_lastT, 0.0, 60.0);
    m_lastT = t;
    const double decay = std::exp(-dt / kDecaySec);
    for (Seat &s : m_seats) {
        s.score *= decay;
    }
    if (!faces.empty()) {
        updateSeats(t, faces);
    } else {
        for (Seat &s : m_seats) {
            s.faceIndex = -1; // old detection: seats count, but nothing to start on now
        }
    }
    if (!speaking || m_seats.empty()) {
        return -1;
    }
    if (m_p.autoBias) {
        learnBias(u);
    }
    const double uc = wrap01(u + (m_p.autoBias && m_biasReady ? m_bias : 0.0));

    // Spread this sample's evidence over the seats.
    const double sigma = std::max(1e-4, tol / 2.0);
    std::vector<double> g(m_seats.size());
    double sum = 0.0;
    for (size_t k = 0; k < m_seats.size(); ++k) {
        const double d = circularDistance(uc, m_seats[k].u) / sigma;
        g[k] = std::exp(-0.5 * d * d);
        sum += g[k];
    }
    const double step = std::min(dt, 0.25);
    for (size_t k = 0; k < m_seats.size(); ++k) {
        m_seats[k].score += g[k] / (sum + kNobody) * step;
    }

    // Leader, its direction group (one behind the other) and the best other direction.
    size_t best = 0;
    for (size_t k = 1; k < m_seats.size(); ++k) {
        if (m_seats[k].score > m_seats[best].score) {
            best = k;
        }
    }
    m_leader = m_seats[best].id;
    const double bu = m_seats[best].u;
    double group = 0.0, other = 0.0;
    for (const Seat &s : m_seats) {
        if (circularDistance(s.u, bu) <= tol / 2.0) {
            group += s.score;
        } else {
            other = std::max(other, s.score);
        }
    }
    if (group < 0.85 * m_p.holdSec || other > 0.5 * group || t - m_lastSwitch < m_p.cooldownSec) {
        return -1;
    }
    for (double tu : trackedU) {
        if (circularDistance(tu, bu) <= std::max(tol / 3.0, m_seats[best].w)) {
            return -1; // already on that person
        }
    }
    int pick = -1;
    double pickW = -1.0;
    for (const Seat &s : m_seats) {
        if (s.faceIndex >= 0 && circularDistance(s.u, bu) <= tol / 2.0) {
            const double w = faces[static_cast<size_t>(s.faceIndex)].w;
            if (w > pickW) {
                pickW = w;
                pick = s.faceIndex;
            }
        }
    }
    if (pick >= 0) {
        m_lastSwitch = t;
    }
    return pick;
}

} // namespace netdev::facetrack
