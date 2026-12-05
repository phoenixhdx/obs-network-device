#pragma once

#include "facetrack/face-types.hpp"

#include <deque>
#include <vector>

namespace netdev::facetrack {

// Horizontal position on a 360 panorama, 0..1, where 0 and 1 are the same place.
double circularDistance(double u0, double u1);
// Signed shortest step from a to b on the circle, in (-0.5, 0.5].
double circularDelta(double a, double b);

struct SpeakerParams {
    double holdSec = 0.8;       // about this long of clear speech from one place before switching
    double cooldownSec = 4.0;   // minimum time between two automatic switches
    double toleranceDeg = 15.0; // DOA precision (its spread around the true direction)
    bool autoBias = true;       // learn the DOA offset from the faces
};

/**
 * "Follow the speaker" on a 360 reference, with the faces helping the voice direction:
 *
 * - Seats: the reference faces, kept across frames (people sit; a missed detection does
 *   not lose them). Each speaking DOA sample spreads evidence over the seats by its
 *   distance (Gaussian, sigma = tolerance / 2) against a constant "nobody there" term, so
 *   a reflection pointing at an empty wall feeds no one; the evidence decays (2 s).
 * - The speaker is the seat with sustained evidence (holdSec) and a clear margin over any
 *   seat in another direction; seats in the same direction (one behind the other) count
 *   together, and the biggest (nearest) face is chosen.
 * - DOA offset: when a sample falls clearly near one seat, the difference is the DOA error;
 *   the median of the last ones corrects the next samples (up to +-45 degrees).
 * - At most one switch per cooldownSec, and none while the speaker is already tracked.
 *
 * Plain C++, no Qt.
 */
class SpeakerSelector {
public:
    struct Seat {
        int id = 0;
        double u = 0.0, v = 0.0, w = 0.0, h = 0.0; // smoothed face box center and size
        double lastSeen = 0.0;
        double score = 0.0;               // decaying speech evidence
        int faceIndex = -1;               // in the last `faces` given, -1 if not there now
    };

    explicit SpeakerSelector(SpeakerParams p = SpeakerParams()) : m_p(p) {}

    SpeakerParams &params() { return m_p; }
    void reset(); // forgets the evidence and the cooldown; keeps seats and the learned offset
    void resetBias();

    // t in seconds; `u` the raw voice direction on the panorama; `faces` the reference faces
    // detected now (empty when the last detection is too old: the seats still count);
    // `trackedU` the u of the faces already being tracked. Returns the index in `faces` of
    // the face to start tracking now, or -1.
    int update(double t, bool speaking, double u, const std::vector<Box> &faces, const std::vector<double> &trackedU);

    const std::vector<Seat> &seats() const { return m_seats; }
    double biasDeg() const { return m_bias * 360.0; }      // added to the raw DOA
    bool biasApplied() const { return m_biasReady; }
    int biasSamples() const { return static_cast<int>(m_residuals.size()); }
    double biasSpreadDeg() const { return m_spread * 360.0; } // large = DOA not matching faces
    int leadingSeat() const { return m_leader; }               // seat id with most evidence, -1

private:
    void updateSeats(double t, const std::vector<Box> &faces);
    void learnBias(double rawU);

    SpeakerParams m_p;
    std::vector<Seat> m_seats;
    int m_nextSeatId = 1;
    double m_lastT = -1.0;
    double m_lastSwitch = -1e9;
    int m_leader = -1;
    std::deque<double> m_residuals; // seat.u - raw DOA, in turns
    double m_bias = 0.0;
    double m_spread = 0.0;
    bool m_biasReady = false;
};

} // namespace netdev::facetrack
