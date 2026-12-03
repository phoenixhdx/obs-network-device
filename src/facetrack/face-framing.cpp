#include "facetrack/face-framing.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace netdev::facetrack {

const char *framingModeName(FramingMode m)
{
    switch (m) {
    case FramingMode::CloseUp:
        return "closeup";
    case FramingMode::Medium:
        return "medium";
    case FramingMode::Group:
        return "group";
    }
    return "closeup";
}

FramingMode framingModeFromName(const char *name)
{
    if (name && std::strcmp(name, "medium") == 0) {
        return FramingMode::Medium;
    }
    if (name && std::strcmp(name, "group") == 0) {
        return FramingMode::Group;
    }
    return FramingMode::CloseUp;
}

FrameTarget computeFraming(FramingMode mode, const std::vector<Box> &faces, double imageAspect, double frameAspect,
                           const FramingParams &p)
{
    FrameTarget t;
    if (faces.empty() || faces[0].h <= 0.0 || imageAspect <= 0.0 || frameAspect <= 0.0) {
        return t;
    }
    if (mode == FramingMode::Group && faces.size() > 1) {
        Box u = faces[0];
        double sumH = 0.0, sumW = 0.0;
        for (const Box &b : faces) {
            u = unite(u, b);
            sumH += b.h;
            sumW += b.w;
        }
        const double fh = sumH / faces.size(), fw = sumW / faces.size();
        const double left = u.x - p.groupSideMargin * fw, right = u.right() + p.groupSideMargin * fw;
        const double top = u.y - p.groupHeadroom * fh, bottom = u.bottom() + p.groupShoulders * fh;
        // A frame of height H (fraction of the image height) is H * frameAspect / imageAspect wide.
        const double hFromWidth = (right - left) * imageAspect / frameAspect;
        double h = std::max(bottom - top, hFromWidth);
        h = std::min(h, fh / std::max(1e-3, p.groupMinFaceHeight));
        t.cx = 0.5 * (left + right);
        // Keep the headroom: anchor at the top when the frame is taller than needed.
        t.cy = top + 0.5 * h;
        t.h = h;
        t.valid = true;
        return t;
    }
    const Box &f = faces[0];
    const bool close = (mode == FramingMode::CloseUp);
    const double faceFrac = close ? p.closeUpFaceHeight : p.mediumFaceHeight;
    const double eyeLine = close ? p.closeUpEyeLine : p.mediumEyeLine;
    const double h = f.h / std::max(1e-3, faceFrac);
    const double eyeY = f.y + p.eyesInBox * f.h;
    t.cx = f.cx();
    t.cy = eyeY - eyeLine * h + 0.5 * h;
    t.h = h;
    t.valid = true;
    return t;
}

double zoomForFraming(const FrameTarget &target, double currentZoom, const refcam::FovModel &fov, double zoomMin,
                      double zoomMax)
{
    if (!target.valid || !fov.isValid() || target.h <= 0.0) {
        return std::clamp(currentZoom, zoomMin, zoomMax);
    }
    const double tiltSpan = target.h * fov.vfovUnits(currentZoom);
    return fov.zoomForSpan(0.0, tiltSpan, zoomMin, zoomMax);
}

Box frameTargetBox(const FrameTarget &target, double frameAspect, double imageAspect)
{
    const double w = target.h * frameAspect / std::max(1e-6, imageAspect);
    return Box::fromCenter(target.cx, target.cy, w, target.h);
}

} // namespace netdev::facetrack
