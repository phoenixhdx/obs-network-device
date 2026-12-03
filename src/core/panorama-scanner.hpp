#pragma once

#include "core/device-types.hpp"
#include "core/panorama-builder.hpp"
#include "refcam/fov-model.hpp"
#include "refcam/refcam-types.hpp"

#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>
#include <thread>

namespace netdev {

class OnvifClient;
class PtzProcessRunner;

class PanoramaScanner : public QObject {
    Q_OBJECT

public:
    explicit PanoramaScanner(OnvifClient *client, QObject *parent = nullptr);
    ~PanoramaScanner() override;

    bool isRunning() const { return m_running; }

    void startScan(const PtzCameraEntry &cam, const PanoramaScanSettings &settings);
    void cancelScan();

    // Field of view already calibrated for this PTZ (optional): only the per-row pan gains
    // are then measured before scanning.
    void setKnownFovModel(const refcam::FovModel &model) { m_knownFov = model; }
    // Gains measured during the last scan at its scan zoom (valid when the measurement worked).
    bool lastMeasuredSample(refcam::FovSample &out) const;

signals:
    void progressUpdated(int completed, int total, const QString &statusText, const QImage &lastTile);
    void scanFinished(bool ok, const QImage &panorama, const PanoramaMeta &meta, const QString &error);
    void scanCancelled();

private:
    struct GridTarget {
        int col = 0;
        int row = 0;
        double pan = 0.0;
        double tilt = 0.0;
    };

    void stopWorkerThread();
    void buildTargets();
    void afterInitialPose(quint64 gen);
    void measureRow(quint64 gen, int row);
    void finishScaleMeasurement(quint64 gen);
    bool framesFromObs() const;
    void grabFrame(std::function<void(const QImage &)> cb);
    void captureFreshTile(quint64 gen, const GridTarget &target, double pan, double tilt, int attempt);
    void beginStep(quint64 gen);
    void pollStatusUntilSettled(quint64 gen, const PtzPosition &lastPos, bool hasLastPos);
    void captureCurrentTile(quint64 gen, double pan, double tilt);
    void recordCapturedTile(quint64 gen, const GridTarget &target, double pan, double tilt,
                            const QImage &image);
    void startStitching(quint64 gen);
    void restoreInitialPosition();

    OnvifClient *m_client = nullptr;
    bool m_running = false;
    quint64 m_generation = 0;

    PtzCameraEntry m_cam;
    PanoramaScanSettings m_settings;
    QVector<GridTarget> m_targets;
    QVector<CapturedTile> m_capturedTiles;
    int m_currentIndex = 0;

    bool m_hasInitialPos = false;
    PtzPosition m_initialPos;

    QElapsedTimer m_moveTimer;
    std::thread m_stitchThread;

    // Scale measurement (see PanoramaScanSettings::measureScale)
    std::unique_ptr<PtzProcessRunner> m_runner;
    refcam::FovModel m_knownFov;
    QVector<double> m_rowGains;
    double m_measuredPanGain = 0.0;
    double m_measuredTiltGain = 0.0;
    bool m_hasMeasuredSample = false;
    refcam::GrayFrame m_lastTileGray;
    bool m_hasLastTile = false;
};

} // namespace netdev
