#pragma once

#include "facetrack/face-types.hpp"

#include <vector>

namespace netdev::facetrack {

// Constant-velocity Kalman filter for one coordinate (position + velocity).
struct Kalman1D {
    double x = 0.0;
    double v = 0.0;
    double p00 = 1.0, p01 = 0.0, p11 = 1.0;

    void init(double pos, double posVar, double velVar);
    void predict(double dt, double accelNoise);
    void update(double z, double measVar);
};

struct TrackerParams {
    // Association gates: a detection can only continue a track if IoU >= minIou OR the
    // center moved less than maxJump box sizes (fast motion / low frame rate).
    double minIou = 0.05;
    double maxJump = 1.5;
    // Embeddings (when both the track and the detection have one): cost weight, and a hard
    // gate below which they are never associated (prevents identity switches when two faces
    // cross even if the boxes overlap perfectly).
    double embeddingWeight = 1.0;
    double minEmbeddingSimilarity = 0.15;
    double iouWeight = 1.0;
    double distanceWeight = 0.5;
    // Track life.
    double maxCoastSec = 1.0; // drop a track not seen for this long
    int confirmHits = 2;      // hits before a track is "confirmed"
    // Kalman noise, in normalized image units.
    double accelNoise = 2.0;   // (image fractions / s^2)
    double measNoise = 0.004;  // std of a detection center
    double embeddingMomentum = 0.8; // EMA of the track embedding
};

struct Track {
    int id = 0;
    Kalman1D kx, ky; // center
    double w = 0.0, h = 0.0; // smoothed size
    double lastUpdate = 0.0;
    double created = 0.0;
    int hits = 0;
    int misses = 0;
    bool updatedThisFrame = false;
    FaceDetection lastDet;
    Embedding embedding;          // running mean of the observed embeddings (normalized)
    double lastEmbeddingTime = -1.0;
    Embedding lastEmbedding;      // last raw embedding (for identity checks)

    Box box() const { return Box::fromCenter(kx.x, ky.x, w, h); }
    Vec2 velocity() const { return Vec2{kx.v, ky.v}; }
};

// Multi-face tracker for one camera view: Kalman prediction, Hungarian association on
// IoU + center distance + embedding similarity, track creation and deletion.
class FaceTracker {
public:
    explicit FaceTracker(TrackerParams p = TrackerParams()) : m_p(p) {}

    void reset();
    const TrackerParams &params() const { return m_p; }

    // Moves every track by a known camera motion between frames: the content shift
    // (dx, dy) in image fractions and a zoom scale around the image center.
    void applyCameraMotion(double dx, double dy, double scale);

    // Predicts to time t and associates the detections. Returns, for every observation,
    // the id of the track it was assigned to.
    std::vector<int> update(double t, const std::vector<FaceObservation> &obs);

    const std::vector<Track> &tracks() const { return m_tracks; }
    const Track *find(int id) const;
    Track *find(int id);
    bool isConfirmed(const Track &t) const { return t.hits >= m_p.confirmHits; }

private:
    void predictTo(double t);

    TrackerParams m_p;
    std::vector<Track> m_tracks;
    int m_nextId = 1;
    double m_time = 0.0;
    bool m_hasTime = false;
};

// Minimum-cost assignment (Hungarian algorithm). cost is rows x cols; entries >= `forbidden`
// are never assigned. Returns for every row the assigned column or -1.
std::vector<int> solveAssignment(const std::vector<std::vector<double>> &cost, double forbidden);

} // namespace netdev::facetrack
