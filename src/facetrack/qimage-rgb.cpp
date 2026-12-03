#include "facetrack/qimage-rgb.hpp"

#include <cstring>

namespace netdev::facetrack {

RgbFrame toRgbFrame(const QImage &image, int maxWidth)
{
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return RgbFrame();
    }
    QImage src = image;
    if (maxWidth > 0 && src.width() > maxWidth) {
        src = src.scaledToWidth(maxWidth, Qt::SmoothTransformation);
    }
    const QImage rgb = src.convertToFormat(QImage::Format_RGB888);
    RgbFrame out(rgb.width(), rgb.height());
    const size_t row = static_cast<size_t>(out.width) * 3u;
    for (int y = 0; y < rgb.height(); ++y) {
        std::memcpy(&out.data[static_cast<size_t>(y) * row], rgb.constScanLine(y), row);
    }
    return out;
}

QImage toQImage(const RgbFrame &frame)
{
    if (frame.empty()) {
        return QImage();
    }
    QImage img(frame.width, frame.height, QImage::Format_RGB888);
    const size_t row = static_cast<size_t>(frame.width) * 3u;
    for (int y = 0; y < frame.height; ++y) {
        std::memcpy(img.scanLine(y), &frame.data[static_cast<size_t>(y) * row], row);
    }
    return img;
}

} // namespace netdev::facetrack
