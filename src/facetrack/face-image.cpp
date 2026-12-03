#include "facetrack/face-image.hpp"

#include <algorithm>
#include <cmath>

namespace netdev::facetrack {

namespace {

RgbFrame shrinkArea(const RgbFrame &src, int dstW, int dstH)
{
    RgbFrame dst(dstW, dstH);
    const double sx = static_cast<double>(src.width) / dstW;
    const double sy = static_cast<double>(src.height) / dstH;
    for (int y = 0; y < dstH; ++y) {
        const double y0 = y * sy, y1 = (y + 1) * sy;
        const int iy0 = static_cast<int>(std::floor(y0));
        const int iy1 = std::min(src.height, static_cast<int>(std::ceil(y1)));
        for (int x = 0; x < dstW; ++x) {
            const double x0 = x * sx, x1 = (x + 1) * sx;
            const int ix0 = static_cast<int>(std::floor(x0));
            const int ix1 = std::min(src.width, static_cast<int>(std::ceil(x1)));
            double acc[3] = {0, 0, 0};
            double wsum = 0.0;
            for (int yy = iy0; yy < iy1; ++yy) {
                const double wy = std::min<double>(yy + 1, y1) - std::max<double>(yy, y0);
                for (int xx = ix0; xx < ix1; ++xx) {
                    const double wx = std::min<double>(xx + 1, x1) - std::max<double>(xx, x0);
                    const double w = wx * wy;
                    const uint8_t *p = src.px(xx, yy);
                    acc[0] += w * p[0];
                    acc[1] += w * p[1];
                    acc[2] += w * p[2];
                    wsum += w;
                }
            }
            uint8_t *d = dst.px(x, y);
            for (int c = 0; c < 3; ++c) {
                d[c] = static_cast<uint8_t>(std::clamp(std::lround(wsum > 0 ? acc[c] / wsum : 0.0), 0L, 255L));
            }
        }
    }
    return dst;
}

inline void sampleBilinear(const RgbFrame &src, double fx, double fy, uint8_t *out)
{
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const double tx = fx - x0, ty = fy - y0;
    double acc[3] = {0, 0, 0};
    for (int k = 0; k < 4; ++k) {
        const int xx = x0 + (k & 1);
        const int yy = y0 + (k >> 1);
        const double w = ((k & 1) ? tx : 1.0 - tx) * ((k >> 1) ? ty : 1.0 - ty);
        if (w <= 0.0 || xx < 0 || yy < 0 || xx >= src.width || yy >= src.height) {
            continue;
        }
        const uint8_t *p = src.px(xx, yy);
        acc[0] += w * p[0];
        acc[1] += w * p[1];
        acc[2] += w * p[2];
    }
    for (int c = 0; c < 3; ++c) {
        out[c] = static_cast<uint8_t>(std::clamp(std::lround(acc[c]), 0L, 255L));
    }
}

} // namespace

RgbFrame resizeRgb(const RgbFrame &src, int dstW, int dstH)
{
    if (src.empty() || dstW <= 0 || dstH <= 0) {
        return RgbFrame();
    }
    if (dstW == src.width && dstH == src.height) {
        return src;
    }
    if (dstW <= src.width && dstH <= src.height) {
        return shrinkArea(src, dstW, dstH);
    }
    RgbFrame dst(dstW, dstH);
    const double sx = static_cast<double>(src.width) / dstW;
    const double sy = static_cast<double>(src.height) / dstH;
    for (int y = 0; y < dstH; ++y) {
        for (int x = 0; x < dstW; ++x) {
            const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, src.width - 1.0);
            const double fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, src.height - 1.0);
            sampleBilinear(src, fx, fy, dst.px(x, y));
        }
    }
    return dst;
}

RgbFrame cropRgb(const RgbFrame &src, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) {
        return RgbFrame();
    }
    RgbFrame dst(w, h, 0);
    for (int yy = 0; yy < h; ++yy) {
        const int sy = y + yy;
        if (sy < 0 || sy >= src.height) {
            continue;
        }
        const int sx0 = std::max(0, x);
        const int sx1 = std::min(src.width, x + w);
        if (sx1 <= sx0) {
            continue;
        }
        std::copy(src.px(sx0, sy), src.px(sx0, sy) + static_cast<size_t>(sx1 - sx0) * 3u, dst.px(sx0 - x, yy));
    }
    return dst;
}

bool Affine2D::inverse(Affine2D &out) const
{
    const double det = m[0] * m[4] - m[1] * m[3];
    if (std::abs(det) < 1e-12) {
        return false;
    }
    const double ia = m[4] / det, ib = -m[1] / det, ic = -m[3] / det, id = m[0] / det;
    out.m[0] = ia;
    out.m[1] = ib;
    out.m[3] = ic;
    out.m[4] = id;
    out.m[2] = -(ia * m[2] + ib * m[5]);
    out.m[5] = -(ic * m[2] + id * m[5]);
    return true;
}

bool estimateSimilarity(const Vec2 *src, const Vec2 *dst, int n, Affine2D &out)
{
    if (n < 2) {
        return false;
    }
    double msx = 0, msy = 0, mdx = 0, mdy = 0;
    for (int i = 0; i < n; ++i) {
        msx += src[i].x;
        msy += src[i].y;
        mdx += dst[i].x;
        mdy += dst[i].y;
    }
    msx /= n;
    msy /= n;
    mdx /= n;
    mdy /= n;
    // For a 2D similarity (no reflection) the least-squares solution is closed form:
    // [a -b; b a] with a = sum(sx dx + sy dy) / sum|s|^2, b = sum(sx dy - sy dx) / sum|s|^2.
    double sxx = 0, num_a = 0, num_b = 0;
    for (int i = 0; i < n; ++i) {
        const double sx = src[i].x - msx, sy = src[i].y - msy;
        const double dx = dst[i].x - mdx, dy = dst[i].y - mdy;
        sxx += sx * sx + sy * sy;
        num_a += sx * dx + sy * dy;
        num_b += sx * dy - sy * dx;
    }
    if (sxx < 1e-12) {
        return false;
    }
    const double a = num_a / sxx, b = num_b / sxx;
    out.m[0] = a;
    out.m[1] = -b;
    out.m[3] = b;
    out.m[4] = a;
    out.m[2] = mdx - (a * msx - b * msy);
    out.m[5] = mdy - (b * msx + a * msy);
    return true;
}

RgbFrame warpAffine(const RgbFrame &src, const Affine2D &dstToSrc, int outW, int outH)
{
    RgbFrame dst(outW, outH, 0);
    for (int y = 0; y < outH; ++y) {
        for (int x = 0; x < outW; ++x) {
            const Vec2 s = dstToSrc.apply(Vec2{x + 0.5, y + 0.5});
            sampleBilinear(src, s.x - 0.5, s.y - 0.5, dst.px(x, y));
        }
    }
    return dst;
}

const Vec2 *canonicalLandmarks112()
{
    // ArcFace template (also used by OpenCV's FaceRecognizerSF::alignCrop).
    static const Vec2 kDst[kLandmarks] = {
        {38.2946, 51.6963}, {73.5318, 51.5014}, {56.0252, 71.7366}, {41.5493, 92.3655}, {70.7299, 92.2041}};
    return kDst;
}

RgbFrame alignFace112(const RgbFrame &frame, const FaceDetection &det)
{
    Vec2 src[kLandmarks];
    for (int i = 0; i < kLandmarks; ++i) {
        src[i] = Vec2{det.landmarks[i].x * frame.width, det.landmarks[i].y * frame.height};
    }
    Affine2D fwd, inv;
    if (!estimateSimilarity(src, canonicalLandmarks112(), kLandmarks, fwd) || !fwd.inverse(inv)) {
        // Degenerate landmarks: fall back to a square crop around the box.
        const double side = std::max(det.box.w * frame.width, det.box.h * frame.height);
        const int x = static_cast<int>(std::lround(det.box.cx() * frame.width - side / 2));
        const int y = static_cast<int>(std::lround(det.box.cy() * frame.height - side / 2));
        const int s = std::max(1, static_cast<int>(std::lround(side)));
        return resizeRgb(cropRgb(frame, x, y, s, s), 112, 112);
    }
    // When the face is much larger than 112 px, shrink first so bilinear sampling does not alias.
    const double scale = std::hypot(fwd.m[0], fwd.m[3]); // output px per source px
    if (scale < 0.5) {
        // Shrink only the region around the face (not the whole frame), then warp from it.
        const double k = 2.0 * scale;
        const double side = 1.6 * std::max(det.box.w * frame.width, det.box.h * frame.height);
        const int x0 = static_cast<int>(std::floor(det.box.cx() * frame.width - side));
        const int y0 = static_cast<int>(std::floor(det.box.cy() * frame.height - side));
        const int s = std::max(1, static_cast<int>(std::ceil(2.0 * side)));
        const int ss = std::max(1, static_cast<int>(std::lround(s * k)));
        const RgbFrame small = resizeRgb(cropRgb(frame, x0, y0, s, s), ss, ss);
        const double f = static_cast<double>(ss) / s;
        Vec2 src2[kLandmarks];
        for (int i = 0; i < kLandmarks; ++i) {
            src2[i] = Vec2{(src[i].x - x0) * f, (src[i].y - y0) * f};
        }
        Affine2D fwd2, inv2;
        if (estimateSimilarity(src2, canonicalLandmarks112(), kLandmarks, fwd2) && fwd2.inverse(inv2)) {
            return warpAffine(small, inv2, 112, 112);
        }
    }
    return warpAffine(frame, inv, 112, 112);
}

} // namespace netdev::facetrack
