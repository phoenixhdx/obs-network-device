#pragma once

// Plain C++17 types shared by the reference-camera logic. Nothing in src/refcam/*.hpp
// except refcam-store / ptz-process-runner / qimage-gray depends on Qt or libobs, so the
// math (blob detection, phase correlation, fitting, servoing) builds and tests stand-alone.

#include <cstdint>
#include <string>
#include <vector>

namespace netdev::refcam {

// 8-bit luminance image, row-major, no padding.
struct GrayFrame {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> data;

    GrayFrame() = default;
    GrayFrame(int w, int h, uint8_t fill = 0)
        : width(w), height(h), data(static_cast<size_t>(w > 0 ? w : 0) * static_cast<size_t>(h > 0 ? h : 0), fill)
    {
    }

    bool empty() const { return width <= 0 || height <= 0 || data.empty(); }
    uint8_t at(int x, int y) const { return data[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)]; }
    uint8_t &at(int x, int y) { return data[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)]; }
};

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};

// ONVIF generic-space PTZ position (pan/tilt usually in [-1, 1], zoom in [0, 1]).
struct PtzPose {
    double pan = 0.0;
    double tilt = 0.0;
    double zoom = 0.0;
    bool hasZoom = false;
};

// One calibration correspondence: a target seen at (u, v) in the reference image
// (normalized 0..1, origin top-left) and the PTZ pan/tilt that centers the same target.
struct CalPoint {
    double u = 0.0;
    double v = 0.0;
    double pan = 0.0;
    double tilt = 0.0;
    double zoom = 0.0;     // zoom used while centering (informative)
    int layer = 0;         // depth layer: 0 = main calibration distance, 1 = optional second distance
    bool enabled = true;   // user can disable a point without deleting it
    bool automatic = true; // centered by visual servoing (true) or confirmed manually (false)
};

} // namespace netdev::refcam
