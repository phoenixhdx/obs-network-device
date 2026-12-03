#include "refcam/qimage-gray.hpp"

#include <algorithm>
#include <cstring>

namespace netdev::refcam {

GrayFrame toGrayFrame(const QImage &image, int maxWidth)
{
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return GrayFrame();
    }
    QImage src = image;
    if (maxWidth > 0 && src.width() > maxWidth) {
        src = src.scaledToWidth(maxWidth, Qt::SmoothTransformation);
    }
    const QImage gray = src.convertToFormat(QImage::Format_Grayscale8);
    GrayFrame out(gray.width(), gray.height());
    for (int y = 0; y < gray.height(); ++y) {
        std::memcpy(&out.data[static_cast<size_t>(y) * static_cast<size_t>(out.width)], gray.constScanLine(y),
                    static_cast<size_t>(out.width));
    }
    return out;
}

QImage toQImage(const GrayFrame &frame)
{
    if (frame.empty()) {
        return QImage();
    }
    QImage img(frame.width, frame.height, QImage::Format_Grayscale8);
    for (int y = 0; y < frame.height; ++y) {
        std::memcpy(img.scanLine(y), &frame.data[static_cast<size_t>(y) * static_cast<size_t>(frame.width)],
                    static_cast<size_t>(frame.width));
    }
    return img;
}

} // namespace netdev::refcam
