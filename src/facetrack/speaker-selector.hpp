#pragma once

#include "facetrack/face-types.hpp"

#include <vector>

namespace netdev::facetrack {

// Horizontal position on a 360 panorama, 0..1, where 0 and 1 are the same place.
double circularDistance(double u0, double u1);

struct SpeakerParams {
    double holdSec = 0.8;       // the voice must stay in one direction this long
    double cooldownSec = 4.0;   // minimum time between two automatic switches
    double toleranceDeg = 15.0; // DOA precision: faces within this angle are "there"
};

/**
 * "Follow the speaker" on a 360 reference: turns the voice direction (Kandao DOA, already
 * mapped to the panorama's u) into "start tracking this face", with the same debounce idea
 * as the Kandao zones: a steady direction for holdSec, at most one switch per cooldownSec,
 * and nothing while the speaker is someone already tracked. Plain C++, no Qt.
 */
class SpeakerSelector {
public:
    explicit SpeakerSelector(SpeakerParams p = SpeakerParams()) : m_p(p) {}

    SpeakerParams &params() { return m_p; }
    void reset();

    // t in seconds; `u` the voice direction; `faces` the reference faces (normalized to
    // the panorama); `trackedU` the u of the faces already being tracked. Returns the
    // index of the face to start tracking now, or -1.
    int update(double t, bool speaking, double u, const std::vector<Box> &faces, const std::vector<double> &trackedU);

    bool hasDirection() const { return m_haveDir; }
    double direction() const { return m_dirU; } // smoothed u of the current voice
    double lastSwitch() const { return m_lastSwitch; }

private:
    SpeakerParams m_p;
    bool m_haveDir = false;
    double m_dirU = 0.0;
    double m_since = 0.0;
    double m_lastSwitch = -1e9;
};

} // namespace netdev::facetrack
