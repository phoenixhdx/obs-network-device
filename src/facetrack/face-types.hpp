#pragma once

// Plain C++17 types for face detection, recognition and tracking. Like src/refcam, nothing
// here depends on Qt or libobs, so the logic builds and is tested stand-alone (tests/sim).

#include "refcam/refcam-types.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace netdev::facetrack {

using refcam::Vec2;

// 8-bit RGB image, interleaved R, G, B, row-major, no padding.
struct RgbFrame {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> data;

    RgbFrame() = default;
    RgbFrame(int w, int h, uint8_t fill = 0)
        : width(w), height(h),
          data(static_cast<size_t>(w > 0 ? w : 0) * static_cast<size_t>(h > 0 ? h : 0) * 3u, fill)
    {
    }

    bool empty() const { return width <= 0 || height <= 0 || data.empty(); }
    double aspect() const { return height > 0 ? static_cast<double>(width) / height : 1.0; }
    const uint8_t *px(int x, int y) const { return &data[(static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 3u]; }
    uint8_t *px(int x, int y) { return &data[(static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 3u]; }
};

// Axis-aligned box. In FaceDetection/FaceObservation the units are normalized image
// coordinates (0..1, origin top-left) of the frame the face was found in.
struct Box {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;

    double cx() const { return x + 0.5 * w; }
    double cy() const { return y + 0.5 * h; }
    double right() const { return x + w; }
    double bottom() const { return y + h; }
    double area() const { return std::max(0.0, w) * std::max(0.0, h); }
    bool contains(double px, double py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
    static Box fromCenter(double cx, double cy, double w, double h) { return Box{cx - 0.5 * w, cy - 0.5 * h, w, h}; }
};

inline double iou(const Box &a, const Box &b)
{
    const double ix = std::max(0.0, std::min(a.right(), b.right()) - std::max(a.x, b.x));
    const double iy = std::max(0.0, std::min(a.bottom(), b.bottom()) - std::max(a.y, b.y));
    const double inter = ix * iy;
    const double uni = a.area() + b.area() - inter;
    return uni > 0.0 ? inter / uni : 0.0;
}

inline Box unite(const Box &a, const Box &b)
{
    const double x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    const double x1 = std::max(a.right(), b.right()), y1 = std::max(a.bottom(), b.bottom());
    return Box{x0, y0, x1 - x0, y1 - y0};
}

// Five facial landmarks, in this order (as YuNet / SCRFD / ArcFace alignment use them):
// right eye, left eye (of the person: the right eye appears on the image left), nose tip,
// right mouth corner, left mouth corner.
constexpr int kLandmarks = 5;

struct FaceDetection {
    Box box;
    Vec2 landmarks[kLandmarks];
    double score = 0.0;
};

// Face embedding (L2-normalized feature vector of a recognizer).
using Embedding = std::vector<float>;

inline void l2Normalize(Embedding &e)
{
    double s = 0.0;
    for (float v : e) {
        s += static_cast<double>(v) * v;
    }
    s = std::sqrt(s);
    if (s > 1e-12) {
        for (float &v : e) {
            v = static_cast<float>(v / s);
        }
    }
}

// Cosine similarity in [-1, 1]; 0 when either vector is empty or the sizes differ.
inline double cosineSimilarity(const Embedding &a, const Embedding &b)
{
    if (a.empty() || a.size() != b.size()) {
        return 0.0;
    }
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        dot += static_cast<double>(a[i]) * b[i];
        na += static_cast<double>(a[i]) * a[i];
        nb += static_cast<double>(b[i]) * b[i];
    }
    return (na > 0.0 && nb > 0.0) ? dot / std::sqrt(na * nb) : 0.0;
}

// A detected face plus (optionally) its embedding.
struct FaceObservation {
    FaceDetection det;
    Embedding embedding;
    bool hasEmbedding() const { return !embedding.empty(); }
};

} // namespace netdev::facetrack
