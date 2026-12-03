#pragma once

// Hardware-free simulator used by the unit tests: a textured room, a fixed pinhole
// reference camera (with radial distortion) and a PTZ camera mounted at a different
// position (parallax), with pan/tilt/zoom kinematics, positioning noise and an LED target
// that can be visible or infrared-only.

#include "refcam/ptz-process.hpp"
#include "refcam/refcam-types.hpp"

#include <random>

namespace netdev::sim {

using refcam::GrayFrame;
using refcam::PtzPose;

struct V3 {
    double x = 0.0, y = 0.0, z = 0.0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(V3 a, V3 b);
double norm(V3 a);
V3 normalize(V3 a);

struct M3 {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    V3 operator*(V3 v) const;
    M3 operator*(const M3 &o) const;
    M3 transposed() const;
};
// Conventions: world/camera axes x right, y up, z forward.
M3 yawDeg(double deg);   // turn right
M3 pitchDeg(double deg); // look up
M3 rollDeg(double deg);  // rotate around the optical axis

struct Scene {
    double minX = -7.0, maxX = 7.0;
    double floorY = -1.6, ceilY = 3.5;
    double backZ = -3.0, frontZ = 9.0;
    int seed = 7;

    bool ledOn = true;
    V3 led{0.0, 0.0, 5.0};
    double ledRadius = 0.006;  // metres
    bool ledInfrared = false;  // IR-only LED: invisible to cameras with the IR-cut filter on
    double ledBrightness = 1.0;

    // Optional extra bright distractor (lamp)
    bool lampOn = false;
    V3 lamp{-2.0, 2.5, 8.9};
    double lampRadius = 0.25;

    double shade(V3 origin, V3 dir) const; // 0..255
    V3 hit(V3 origin, V3 dir) const;        // first room surface point along the ray
};

struct Pinhole {
    int width = 640;
    int height = 360;
    double hfovDeg = 90.0;
    double k1 = 0.0; // radial distortion on normalized coordinates
    V3 pos;
    M3 R; // camera -> world

    double fx() const;
    bool project(V3 world, double &px, double &py) const;
    V3 rayDir(double px, double py) const; // world direction through pixel center coords
};

GrayFrame render(const Pinhole &cam, const Scene &scene, std::mt19937 &rng, double noiseSigma, bool seesIr);

class SimPtz {
public:
    V3 pos{1.2, 0.4, -0.3};
    double mountYaw = 8.0, mountPitch = -3.0, mountRoll = 1.5; // degrees
    double panDegPerUnit = 170.0;
    double tiltDegPerUnit = 45.0;
    double panSign = 1.0;  // +pan turns right
    double tiltSign = 1.0; // +tilt looks up
    double hfovWideDeg = 60.0;
    double maxMag = 12.0; // linear focal length vs zoom
    int width = 320;
    int height = 180;
    double positionNoise = 0.0004; // ONVIF units (1 sigma) on every move
    double noiseSigma = 2.0;       // pixel noise
    bool seesIr = true;            // IR-cut filter off / night mode

    PtzPose state{0.0, 0.0, 0.0, true};

    M3 mount() const;
    double hfovDeg(double zoom) const;
    Pinhole cameraAt(const PtzPose &p) const;
    void moveTo(const PtzPose &cmd, std::mt19937 &rng);
    PtzPose reported() const { return state; }
    GrayFrame capture(const Scene &scene, std::mt19937 &rng) const;
    // Exact pan/tilt (ONVIF units) that put a world point at the image center.
    void anglesToCenter(V3 world, double &pan, double &tilt) const;
    // Small-angle image gains at the view center (fraction of width/height per unit).
    double truePanGain(double zoom) const;
    double trueTiltGain(double zoom) const;
};

struct DriveStats {
    int moves = 0;
    int captures = 0;
};

refcam::PtzStep runProcess(refcam::PtzProcess &proc, SimPtz &ptz, const Scene &scene, std::mt19937 &rng,
                           int maxSteps = 500, DriveStats *stats = nullptr);

// World point on the plane z = depth seen at normalized reference coords (u, v).
V3 pointOnRay(const Pinhole &cam, double u, double v, double depth);

} // namespace netdev::sim
