#pragma once

// Face-tracking extension of the simulator: people with distinct synthetic "faces" walking
// in the room, rendered into RGB frames of the reference camera and of the PTZ (each face
// is a disc facing the camera, in a chroma-key color, with a 4x4 identity pattern), a
// pillar that can hide people from one camera, a time-based PTZ motor (ContinuousMove /
// AbsoluteMove with speed and acceleration limits), and a test-double face engine that
// finds those faces in the pixels and reads their identity pattern as an embedding.

#include "facetrack/face-engine.hpp"
#include "facetrack/face-types.hpp"
#include "sim/ptz-sim.hpp"

#include <functional>
#include <random>
#include <vector>

namespace netdev::sim {

using facetrack::RgbFrame;

struct SimPerson {
    int identity = 0;                    // 0..14 (orthogonal identity patterns)
    std::function<V3(double t)> head;    // head center (world) over time
    double faceWidth = 0.16;             // metres
    double faceHeight = 0.22;
    bool visible = true;
};

// Vertical box (floor to ceiling) that hides what is behind it.
struct Pillar {
    double x0 = 0.0, x1 = 0.0, z0 = 0.0, z1 = 0.0;
    bool enabled = false;
    bool hits(V3 o, V3 d, double maxT) const;
};

struct FaceScene {
    Scene room;
    std::vector<SimPerson> people;
    Pillar pillar;
    bool texturedBackground = false; // the room texture (slow) or a plain gradient
};

RgbFrame renderFaces(const Pinhole &cam, const FaceScene &scene, double t, std::mt19937 &rng, double noiseSigma);

// True face box of a person in a camera image (normalized), false when behind the camera.
bool projectFace(const Pinhole &cam, const SimPerson &p, double t, facetrack::Box &box);

// Test-double engine: chroma-key blob detector + identity-pattern embedder.
class SyntheticFaceDetector : public facetrack::IFaceDetector {
public:
    std::vector<facetrack::FaceDetection> detect(const RgbFrame &frame) override;
    std::string name() const override { return "synthetic"; }
    int minAreaPx = 6;
    double jitter = 0.03; // detection noise: std of box position/size, fraction of the box
    std::mt19937 rng{99};
};

class SyntheticFaceEmbedder : public facetrack::IFaceEmbedder {
public:
    bool embed(const RgbFrame &frame, const facetrack::FaceDetection &det, facetrack::Embedding &out) override;
    double matchThreshold() const override { return 0.363; }
    std::string name() const override { return "synthetic"; }
};

facetrack::FaceEngine makeSyntheticEngine(bool withEmbedder = true);

// PTZ with time-based kinematics on top of SimPtz (geometry, rendering).
class SimPtzMotor {
public:
    explicit SimPtzMotor(SimPtz *ptz) : m_ptz(ptz) {}

    // True speeds at ContinuousMove 1.0 (ONVIF units/s) - unknown to the controller.
    double panSpeedAt1 = 0.5;
    double tiltSpeedAt1 = 0.4;
    double zoomSpeedAt1 = 0.35;
    double accel = 2.5;      // pan/tilt ONVIF units/s^2
    double zoomAccel = 2.0;

    void continuous(double sp, double st, double sz);
    void absolute(const PtzPose &target, double speed = 1.0); // ONVIF Speed (normalized)
    void stop();
    void advance(double dt);
    PtzPose pose() const { return m_ptz->state; }
    double speedPan() const { return m_vp; }

    int commands = 0;

private:
    SimPtz *m_ptz;
    bool m_abs = false;
    PtzPose m_target;
    bool m_absZoom = false;
    double m_absSpeed = 1.0;
    double m_cmdP = 0.0, m_cmdT = 0.0, m_cmdZ = 0.0; // commanded velocities (units/s)
    double m_vp = 0.0, m_vt = 0.0, m_vz = 0.0;
};

} // namespace netdev::sim
