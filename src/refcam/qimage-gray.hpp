#pragma once

#include "refcam/refcam-types.hpp"

#include <QImage>

namespace netdev::refcam {

// QImage (any format) -> 8-bit luminance. Images wider than maxWidth are downscaled with
// area averaging (0 = keep size).
GrayFrame toGrayFrame(const QImage &image, int maxWidth = 1280);
QImage toQImage(const GrayFrame &frame);

} // namespace netdev::refcam
