#pragma once

#include "facetrack/face-types.hpp"

#include <QImage>

namespace netdev::facetrack {

// QImage (any format) -> RGB copy. Images wider than maxWidth are downscaled (0 = keep).
// The QImage is only read: overlays are never drawn into captured frames.
RgbFrame toRgbFrame(const QImage &image, int maxWidth = 0);
QImage toQImage(const RgbFrame &frame);

} // namespace netdev::facetrack
