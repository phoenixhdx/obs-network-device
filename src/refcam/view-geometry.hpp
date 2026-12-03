#pragma once

#include <algorithm>

namespace netdev::refcam {

// Aspect-preserving placement of an image inside a widget (letterbox / pillarbox) and the
// conversions between widget pixels and normalized image coordinates (0..1).
struct ViewRect {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    bool valid() const { return w > 0.0 && h > 0.0; }
};

inline ViewRect letterbox(double widgetW, double widgetH, double imageW, double imageH, double margin = 0.0)
{
    ViewRect r;
    const double aw = widgetW - 2.0 * margin;
    const double ah = widgetH - 2.0 * margin;
    if (aw <= 0.0 || ah <= 0.0 || imageW <= 0.0 || imageH <= 0.0) {
        return r;
    }
    const double imgAspect = imageW / imageH;
    if (aw / ah > imgAspect) {
        r.h = ah;
        r.w = ah * imgAspect;
    } else {
        r.w = aw;
        r.h = aw / imgAspect;
    }
    r.x = margin + 0.5 * (aw - r.w);
    r.y = margin + 0.5 * (ah - r.h);
    return r;
}

// Returns false when the point is outside the image (on the letterbox bars). u/v are
// still computed (unclamped) so callers can clamp drags to the image.
inline bool widgetToNorm(const ViewRect &r, double wx, double wy, double &u, double &v)
{
    if (!r.valid()) {
        return false;
    }
    u = (wx - r.x) / r.w;
    v = (wy - r.y) / r.h;
    return u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0;
}

inline void normToWidget(const ViewRect &r, double u, double v, double &wx, double &wy)
{
    wx = r.x + u * r.w;
    wy = r.y + v * r.h;
}

inline double clamp01(double v)
{
    return std::clamp(v, 0.0, 1.0);
}

} // namespace netdev::refcam
