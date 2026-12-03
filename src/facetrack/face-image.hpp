#pragma once

#include "facetrack/face-types.hpp"

namespace netdev::facetrack {

// Resize (area average when shrinking, bilinear when enlarging).
RgbFrame resizeRgb(const RgbFrame &src, int dstW, int dstH);

// Crop in pixels; parts outside the source are filled with zeros.
RgbFrame cropRgb(const RgbFrame &src, int x, int y, int w, int h);

// 2x3 affine matrix [a b tx; c d ty] mapping (x, y) -> (a x + b y + tx, c x + d y + ty).
struct Affine2D {
    double m[6] = {1, 0, 0, 0, 1, 0};
    Vec2 apply(const Vec2 &p) const { return Vec2{m[0] * p.x + m[1] * p.y + m[2], m[3] * p.x + m[4] * p.y + m[5]}; }
    bool inverse(Affine2D &out) const;
};

// Least-squares similarity transform (rotation, uniform scale, translation; Umeyama,
// without reflection) mapping src[i] -> dst[i].
bool estimateSimilarity(const Vec2 *src, const Vec2 *dst, int n, Affine2D &out);

// Output pixel (x, y) samples the source at inverse.apply(x + 0.5, y + 0.5) - 0.5
// (bilinear, zeros outside).
RgbFrame warpAffine(const RgbFrame &src, const Affine2D &dstToSrc, int outW, int outH);

// Standard 112x112 face crop used by ArcFace / SFace: a similarity transform puts the five
// landmarks (normalized coordinates of `frame`) on the canonical template.
RgbFrame alignFace112(const RgbFrame &frame, const FaceDetection &det);

// Canonical landmark positions of the 112x112 crop (pixels).
const Vec2 *canonicalLandmarks112();

} // namespace netdev::facetrack
