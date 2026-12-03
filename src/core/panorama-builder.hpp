#pragma once

#include "core/device-types.hpp"
#include "refcam/fov-model.hpp"

#include <QImage>
#include <QRectF>
#include <QString>
#include <QVector>

namespace netdev {

struct CapturedTile {
    int col = 0;
    int row = 0;
    double pan = 0.0;
    double tilt = 0.0;
    QImage image;
};

struct PanoramaBuildResult {
    bool ok = false;
    QImage image;
    PanoramaMeta meta;
    QString error;
};

class PanoramaBuilder {
public:
    static PanoramaBuildResult build(const QVector<CapturedTile> &tiles,
                                     const PanoramaScanSettings &settings);

    // Completes per-row pan gains that could not be measured (0 entries) with a
    // g(t) = gMax * cos(k * (t - tMax)) model fitted on the measured rows, where tMax is the
    // tilt of the largest measured gain (the camera's horizon). Needs >= 2 measured rows;
    // otherwise missing rows get `fallbackGain`.
    struct RowGainFit {
        QVector<double> gains;    // |pan gain| per row, completed
        double radPerTiltUnit = 0.0; // k, 0 if it could not be estimated
        double horizonTilt = 0.0;    // tMax
    };
    static RowGainFit completeRowPanGains(const QVector<double> &gains, const QVector<double> &rowTilts,
                                          double fallbackGain);
};

class PanoramaMapper {
public:
    static bool pixelToPanTilt(const PanoramaMeta &meta,
                               double px,
                               double py,
                               double &panOut,
                               double &tiltOut);

    static bool panTiltToPixel(const PanoramaMeta &meta,
                               double pan,
                               double tilt,
                               double &pxOut,
                               double &pyOut);

    static double zoomToMagnification(double zoom,
                                      double scanZoom = 0.0,
                                      double maxOpticalZoom = 12.0);

    static bool rectToPanTiltZoom(const PanoramaMeta &meta,
                                  const QRectF &imageRectPx,
                                  double &panOut,
                                  double &tiltOut,
                                  double &zoomOut,
                                  double maxOpticalZoom = 12.0,
                                  const refcam::FovModel *fov = nullptr);

    // Size of the PTZ view at `zoom` relative to a panorama tile (1.0 at scanZoom). Uses the
    // measured FOV model when given, else the maxOpticalZoom exponential approximation.
    static double viewScaleAtZoom(const PanoramaMeta &meta, double zoom, double maxOpticalZoom,
                                  const refcam::FovModel *fov = nullptr);
};

} // namespace netdev
