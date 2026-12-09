#pragma once

#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QVector>

#include <cstdint>

namespace netdev {

struct FisheyeCalibration {
    // Centro y radio normalizados (0..1 respecto al lado mayor) del circulo fisheye en cada lente
    double cx1 = 0.5;
    double cy1 = 0.5;
    double r1 = 0.485;
    double roll1Deg = 0.0;

    double cx2 = 0.5;
    double cy2 = 0.5;
    double r2 = 0.485;
    double roll2Deg = 0.0;

    // Geometria de proyeccion y costura
    double fovDeg = 205.0;       // Cobertura por lente (>180 para solapamiento)
    double yawOffsetDeg = 0.0;   // Desplazamiento horizontal global (-180..180 / 0..360)
    double blendDeg = 12.0;      // Ancho de transicion suave en costuras
    double cropTop = 0.28;       // Fraccion de techo recortada (0..0.45)
    double cropBottom = 0.28;    // Fraccion de piso recortada (0..0.45)
    bool flip180 = false;        // Rotar panoramica 180 grados (camara invertida)
    bool mirrorH = false;        // Espejo horizontal (invertir izquierda/derecha)

    // Resolucion de la franja panoramica de salida (1920x540 entra completa en un lienzo 1080p)
    int outWidth = 1920;
    int outHeight = 540;

    bool operator==(const FisheyeCalibration &o) const;
    bool operator!=(const FisheyeCalibration &o) const { return !(*this == o); }

    void sanitize();
    QJsonObject toJson() const;
    static FisheyeCalibration fromJson(const QJsonObject &obj);
};

/**
 * Dewarper + Stitcher dual-fisheye de alta velocidad basado en LUT precalculada.
 * Convierte dos lentes ojo de pez raw (ej. Cam 2 y Cam 3 de Kandao) en una franja
 * panoramica ancha (equirectangular recortada sin techo ni piso) con blending suave.
 */
class FisheyeStitcher {
public:
    FisheyeStitcher() = default;

    void setCalibration(const FisheyeCalibration &calib);
    const FisheyeCalibration &calibration() const { return m_calib; }

    /**
     * Genera la franja panoramica a partir de los dos frames fisheye.
     * Reconstruye la LUT automaticamente solo cuando cambian las dimensiones o la calibracion.
     */
    QImage stitch(const QImage &lens1, const QImage &lens2);

    // Conversion entre angulo DOA (0..360) y coordenada horizontal normalizada (0..1) en el panorama
    double angleDegToNormX(double angleDeg) const;
    double normXToAngleDeg(double normX) const;

private:
    struct LutEntry {
        int32_t idx1 = -1;     // offset en pixeles dentro de lens1 (-1 si no se usa)
        int32_t idx2 = -1;     // offset en pixeles dentro de lens2 (-1 si no se usa)
        uint8_t weight1 = 255; // 255 = 100% lens1, 0 = 100% lens2, intermedio = blend
    };

    void ensureLut(const QSize &size1, const QSize &size2);
    void rebuildLut(const QSize &size1, const QSize &size2);

    FisheyeCalibration m_calib;
    QSize m_lutSize1;
    QSize m_lutSize2;
    bool m_lutDirty = true;
    QVector<LutEntry> m_lut;
};

} // namespace netdev
