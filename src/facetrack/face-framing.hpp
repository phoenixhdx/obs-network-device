#pragma once

#include "facetrack/face-types.hpp"
#include "refcam/fov-model.hpp"

#include <vector>

namespace netdev::facetrack {

enum class FramingMode {
    CloseUp = 0, // face and shoulders
    Medium,      // waist up
    Group,       // every face of the group, with margins
};

const char *framingModeName(FramingMode m);
FramingMode framingModeFromName(const char *name);

struct FramingParams {
    // Face box height as a fraction of the frame height.
    double closeUpFaceHeight = 0.28;
    double mediumFaceHeight = 0.12;
    // Vertical position of the eyes from the top of the frame (rule of thirds: 1/3).
    double closeUpEyeLine = 0.36;
    double mediumEyeLine = 0.30;
    // Eye line inside a face box (detector boxes span forehead..chin).
    double eyesInBox = 0.42;
    // Group: margins around the union of faces (fraction of the union size, min in face
    // heights), headroom above the top face and room for shoulders below.
    double groupSideMargin = 0.6;   // face widths on each side
    double groupHeadroom = 0.7;     // face heights above the highest face
    double groupShoulders = 1.6;    // face heights below the lowest face
    double groupMinFaceHeight = 0.06; // do not zoom out more than needed for this face size
};

// The region of the CURRENT image (normalized coordinates, may extend outside 0..1) that
// should become the full view: center + size (frame aspect is kept, height decides zoom).
struct FrameTarget {
    double cx = 0.5;
    double cy = 0.5;
    double h = 1.0; // fraction of the current image height
    bool valid = false;
};

// faces[0] is the tracked face; Group uses every face in the list. `imageAspect` = width /
// height of the image the boxes are normalized to; `frameAspect` = width / height of the
// PTZ view being framed (the same when framing in the PTZ's own image).
FrameTarget computeFraming(FramingMode mode, const std::vector<Box> &faces, double imageAspect, double frameAspect,
                           const FramingParams &p = FramingParams());

// Zoom that makes `target.h` of the current view (at `currentZoom`) fill the view height.
// Uses the measured field of view vs zoom (FovModel); clamped to [zoomMin, zoomMax].
double zoomForFraming(const FrameTarget &target, double currentZoom, const refcam::FovModel &fov,
                      double zoomMin = 0.0, double zoomMax = 1.0);

// Framing target expressed as a box (normalized to the same image), for drawing and for
// aiming from the reference image with RefPtzMapping::boxToPtz.
Box frameTargetBox(const FrameTarget &target, double frameAspect, double imageAspect);

} // namespace netdev::facetrack
