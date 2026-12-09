#include "core/fisheye-stitcher.hpp"

#include <algorithm>
#include <cmath>

namespace netdev {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

double clampDouble(double v, double lo, double hi)
{
    return std::max(lo, std::min(hi, v));
}

double wrapDeg360(double deg)
{
    double r = std::fmod(deg, 360.0);
    if (r < 0.0) r += 360.0;
    return r;
}

double smoothstep(double edge0, double edge1, double x)
{
    if (edge1 <= edge0) return x < edge0 ? 0.0 : 1.0;
    double t = clampDouble((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

} // namespace

bool FisheyeCalibration::operator==(const FisheyeCalibration &o) const
{
    return cx1 == o.cx1 && cy1 == o.cy1 && r1 == o.r1 && roll1Deg == o.roll1Deg &&
           cx2 == o.cx2 && cy2 == o.cy2 && r2 == o.r2 && roll2Deg == o.roll2Deg &&
           fovDeg == o.fovDeg && yawOffsetDeg == o.yawOffsetDeg && blendDeg == o.blendDeg &&
           cropTop == o.cropTop && cropBottom == o.cropBottom &&
           flip180 == o.flip180 && mirrorH == o.mirrorH &&
           outWidth == o.outWidth && outHeight == o.outHeight;
}

void FisheyeCalibration::sanitize()
{
    cx1 = clampDouble(cx1, 0.1, 0.9);
    cy1 = clampDouble(cy1, 0.1, 0.9);
    r1 = clampDouble(r1, 0.15, 0.85);
    cx2 = clampDouble(cx2, 0.1, 0.9);
    cy2 = clampDouble(cy2, 0.1, 0.9);
    r2 = clampDouble(r2, 0.15, 0.85);
    fovDeg = clampDouble(fovDeg, 160.0, 230.0);
    yawOffsetDeg = wrapDeg360(yawOffsetDeg);
    blendDeg = clampDouble(blendDeg, 0.0, 40.0);
    cropTop = clampDouble(cropTop, 0.0, 0.45);
    cropBottom = clampDouble(cropBottom, 0.0, 0.45);
    if (cropTop + cropBottom > 0.85) {
        cropTop = 0.40;
        cropBottom = 0.40;
    }
    outWidth = std::max(320, std::min(4096, outWidth));
    outHeight = std::max(120, std::min(2160, outHeight));
}

QJsonObject FisheyeCalibration::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("cx1"), cx1);
    o.insert(QStringLiteral("cy1"), cy1);
    o.insert(QStringLiteral("r1"), r1);
    o.insert(QStringLiteral("roll1Deg"), roll1Deg);
    o.insert(QStringLiteral("cx2"), cx2);
    o.insert(QStringLiteral("cy2"), cy2);
    o.insert(QStringLiteral("r2"), r2);
    o.insert(QStringLiteral("roll2Deg"), roll2Deg);
    o.insert(QStringLiteral("fovDeg"), fovDeg);
    o.insert(QStringLiteral("yawOffsetDeg"), yawOffsetDeg);
    o.insert(QStringLiteral("blendDeg"), blendDeg);
    o.insert(QStringLiteral("cropTop"), cropTop);
    o.insert(QStringLiteral("cropBottom"), cropBottom);
    o.insert(QStringLiteral("flip180"), flip180);
    o.insert(QStringLiteral("mirrorH"), mirrorH);
    o.insert(QStringLiteral("outWidth"), outWidth);
    o.insert(QStringLiteral("outHeight"), outHeight);
    return o;
}

FisheyeCalibration FisheyeCalibration::fromJson(const QJsonObject &obj)
{
    FisheyeCalibration c;
    c.cx1 = obj.value(QStringLiteral("cx1")).toDouble(c.cx1);
    c.cy1 = obj.value(QStringLiteral("cy1")).toDouble(c.cy1);
    c.r1 = obj.value(QStringLiteral("r1")).toDouble(c.r1);
    c.roll1Deg = obj.value(QStringLiteral("roll1Deg")).toDouble(c.roll1Deg);
    c.cx2 = obj.value(QStringLiteral("cx2")).toDouble(c.cx2);
    c.cy2 = obj.value(QStringLiteral("cy2")).toDouble(c.cy2);
    c.r2 = obj.value(QStringLiteral("r2")).toDouble(c.r2);
    c.roll2Deg = obj.value(QStringLiteral("roll2Deg")).toDouble(c.roll2Deg);
    c.fovDeg = obj.value(QStringLiteral("fovDeg")).toDouble(c.fovDeg);
    c.yawOffsetDeg = obj.value(QStringLiteral("yawOffsetDeg")).toDouble(c.yawOffsetDeg);
    c.blendDeg = obj.value(QStringLiteral("blendDeg")).toDouble(c.blendDeg);
    c.cropTop = obj.value(QStringLiteral("cropTop")).toDouble(c.cropTop);
    c.cropBottom = obj.value(QStringLiteral("cropBottom")).toDouble(c.cropBottom);
    c.flip180 = obj.value(QStringLiteral("flip180")).toBool(c.flip180);
    c.mirrorH = obj.value(QStringLiteral("mirrorH")).toBool(c.mirrorH);
    c.outWidth = obj.value(QStringLiteral("outWidth")).toInt(c.outWidth);
    c.outHeight = obj.value(QStringLiteral("outHeight")).toInt(c.outHeight);
    c.sanitize();
    return c;
}

void FisheyeStitcher::setCalibration(const FisheyeCalibration &calib)
{
    FisheyeCalibration clean = calib;
    clean.sanitize();
    if (clean != m_calib) {
        m_calib = clean;
        m_lutDirty = true;
    }
}

double FisheyeStitcher::angleDegToNormX(double angleDeg) const
{
    const double uRaw = wrapDeg360(angleDeg - m_calib.yawOffsetDeg) / 360.0;
    const bool invertX = (m_calib.flip180 != m_calib.mirrorH);
    return invertX ? (1.0 - uRaw) : uRaw;
}

double FisheyeStitcher::normXToAngleDeg(double normX) const
{
    const double clamped = clampDouble(normX, 0.0, 1.0);
    const bool invertX = (m_calib.flip180 != m_calib.mirrorH);
    const double uRaw = invertX ? (1.0 - clamped) : clamped;
    return wrapDeg360(uRaw * 360.0 + m_calib.yawOffsetDeg);
}

void FisheyeStitcher::ensureLut(const QSize &size1, const QSize &size2)
{
    if (!m_lutDirty && size1 == m_lutSize1 && size2 == m_lutSize2) {
        return;
    }
    rebuildLut(size1, size2);
}

void FisheyeStitcher::rebuildLut(const QSize &size1, const QSize &size2)
{
    m_lutSize1 = size1;
    m_lutSize2 = size2;
    m_lutDirty = false;

    const int ow = m_calib.outWidth;
    const int oh = m_calib.outHeight;
    m_lut.resize(ow * oh);

    const int w1 = size1.width();
    const int h1 = size1.height();
    const int w2 = size2.width();
    const int h2 = size2.height();

    // En la Kandao Meeting Pro (1920x1080), el circulo fisheye ocupa el ancho completo (max(w, h)),
    // no el alto (min(w, h)). Usar max(w, h) mapea correctamente los 180-205 grados de cada lente.
    const double refDim1 = static_cast<double>(std::max(w1, h1));
    const double refDim2 = static_cast<double>(std::max(w2, h2));
    const double radiusPx1 = m_calib.r1 * refDim1;
    const double radiusPx2 = m_calib.r2 * refDim2;
    const double centerX1 = m_calib.cx1 * w1;
    const double centerY1 = m_calib.cy1 * h1;
    const double centerX2 = m_calib.cx2 * w2;
    const double centerY2 = m_calib.cy2 * h2;

    const double halfFovRad = (m_calib.fovDeg * 0.5) * kDegToRad;
    const double roll1Rad = m_calib.roll1Deg * kDegToRad;
    const double roll2Rad = m_calib.roll2Deg * kDegToRad;
    const double yawOffRad = m_calib.yawOffsetDeg * kDegToRad;
    const double halfBlendRad = std::max(0.001, (m_calib.blendDeg * 0.5) * kDegToRad);

    // Latitud superior e inferior recortadas (techo y piso)
    const double latTop = (0.5 - m_calib.cropTop) * kPi;
    const double latBottom = (-0.5 + m_calib.cropBottom) * kPi;

    const bool invertX = (m_calib.flip180 != m_calib.mirrorH);
    const bool invertY = m_calib.flip180;

    for (int oy = 0; oy < oh; ++oy) {
        const double vRaw = (oh > 1) ? (static_cast<double>(oy) / (oh - 1)) : 0.5;
        const double v = invertY ? (1.0 - vRaw) : vRaw;
        const double lat = latTop + v * (latBottom - latTop);
        const double cosLat = std::cos(lat);
        const double sinLat = std::sin(lat);

        for (int ox = 0; ox < ow; ++ox) {
            const double uRaw = (ow > 1) ? (static_cast<double>(ox) / ow) : 0.0;
            const double u = invertX ? (1.0 - uRaw) : uRaw;
            // lon = 0 apunta al centro del Lente 1 (+Z), lon = +/-pi apunta al centro del Lente 2 (-Z)
            const double lon = (u * 2.0 * kPi) - kPi + yawOffRad;
            const double x = cosLat * std::sin(lon);
            const double y = sinLat;
            const double z = cosLat * std::cos(lon);

            // Lente 1 (+Z)
            const double theta1 = std::acos(clampDouble(z, -1.0, 1.0));
            int32_t idx1 = -1;
            if (theta1 <= halfFovRad) {
                const double rho1 = (theta1 / halfFovRad) * radiusPx1;
                const double phi1 = std::atan2(y, x) + roll1Rad;
                const int sx1 = static_cast<int>(std::lround(centerX1 + rho1 * std::cos(phi1)));
                const int sy1 = static_cast<int>(std::lround(centerY1 - rho1 * std::sin(phi1)));
                if (sx1 >= 0 && sx1 < w1 && sy1 >= 0 && sy1 < h1) {
                    idx1 = sy1 * w1 + sx1;
                }
            }

            // Lente 2 (-Z)
            const double theta2 = std::acos(clampDouble(-z, -1.0, 1.0));
            int32_t idx2 = -1;
            if (theta2 <= halfFovRad) {
                const double rho2 = (theta2 / halfFovRad) * radiusPx2;
                const double phi2 = std::atan2(y, -x) + roll2Rad;
                const int sx2 = static_cast<int>(std::lround(centerX2 + rho2 * std::cos(phi2)));
                const int sy2 = static_cast<int>(std::lround(centerY2 - rho2 * std::sin(phi2)));
                if (sx2 >= 0 && sx2 < w2 && sy2 >= 0 && sy2 < h2) {
                    idx2 = sy2 * w2 + sx2;
                }
            }

            LutEntry entry;
            entry.idx1 = idx1;
            entry.idx2 = idx2;
            if (idx1 >= 0 && idx2 >= 0) {
                // Costura en theta1 == pi/2 (z == 0); transicion suave segun (theta2 - theta1)
                const double w1f = smoothstep(-halfBlendRad, halfBlendRad, theta2 - theta1);
                entry.weight1 = static_cast<uint8_t>(std::lround(w1f * 255.0));
            } else if (idx1 >= 0) {
                entry.weight1 = 255;
            } else {
                entry.weight1 = 0;
            }
            m_lut[oy * ow + ox] = entry;
        }
    }
}

QImage FisheyeStitcher::stitch(const QImage &lens1, const QImage &lens2)
{
    if (lens1.isNull() || lens2.isNull()) {
        return {};
    }

    const QImage src1 = (lens1.format() == QImage::Format_RGB32 || lens1.format() == QImage::Format_ARGB32)
                            ? lens1
                            : lens1.convertToFormat(QImage::Format_RGB32);
    const QImage src2 = (lens2.format() == QImage::Format_RGB32 || lens2.format() == QImage::Format_ARGB32)
                            ? lens2
                            : lens2.convertToFormat(QImage::Format_RGB32);

    ensureLut(src1.size(), src2.size());

    QImage out(m_calib.outWidth, m_calib.outHeight, QImage::Format_RGB32);
    const auto *p1 = reinterpret_cast<const uint32_t *>(src1.constBits());
    const auto *p2 = reinterpret_cast<const uint32_t *>(src2.constBits());
    auto *dst = reinterpret_cast<uint32_t *>(out.bits());

    const int total = m_calib.outWidth * m_calib.outHeight;
    const LutEntry *lut = m_lut.constData();

    for (int i = 0; i < total; ++i) {
        const LutEntry &e = lut[i];
        if (e.idx1 >= 0 && e.weight1 == 255) {
            dst[i] = p1[e.idx1];
        } else if (e.idx2 >= 0 && e.weight1 == 0) {
            dst[i] = p2[e.idx2];
        } else if (e.idx1 >= 0 && e.idx2 >= 0) {
            const uint32_t c1 = p1[e.idx1];
            const uint32_t c2 = p2[e.idx2];
            const uint32_t w1 = e.weight1;
            const uint32_t w2 = 255u - w1;
            const uint32_t r = (((c1 >> 16) & 0xFFu) * w1 + ((c2 >> 16) & 0xFFu) * w2) >> 8;
            const uint32_t g = (((c1 >> 8) & 0xFFu) * w1 + ((c2 >> 8) & 0xFFu) * w2) >> 8;
            const uint32_t b = ((c1 & 0xFFu) * w1 + (c2 & 0xFFu) * w2) >> 8;
            dst[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        } else {
            dst[i] = 0xFF000000u;
        }
    }

    return out;
}

} // namespace netdev
