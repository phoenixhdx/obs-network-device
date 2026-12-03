#include "panorama-scanner.hpp"

#include "core/obs-frame-capture.hpp"
#include "onvif/onvif-client.hpp"
#include "refcam/image-ops.hpp"
#include "refcam/ptz-process-runner.hpp"
#include "refcam/qimage-gray.hpp"

#include <QMetaObject>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace netdev {

namespace {

constexpr int kPollIntervalMs = 300;
constexpr int kInitialStatusWaitMs = 500;
constexpr int kPostStopSettleMs = 300;

} // namespace

PanoramaScanner::PanoramaScanner(OnvifClient *client, QObject *parent)
    : QObject(parent), m_client(client)
{
}

PanoramaScanner::~PanoramaScanner()
{
    ++m_generation;
    m_running = false;
    m_runner.reset();
    stopWorkerThread();
}

bool PanoramaScanner::lastMeasuredSample(refcam::FovSample &out) const
{
    if (!m_hasMeasuredSample) {
        return false;
    }
    out = refcam::FovSample{m_settings.scanZoom, m_measuredPanGain, m_measuredTiltGain};
    return true;
}

bool PanoramaScanner::framesFromObs() const
{
    return m_settings.captureMode == FrameCaptureMode::ObsSourceOnly ||
           (m_settings.captureMode == FrameCaptureMode::AutoOnvifThenObs && m_cam.snapshotUri.trimmed().isEmpty());
}

void PanoramaScanner::grabFrame(std::function<void(const QImage &)> cb)
{
    if (framesFromObs()) {
        captureObsSourceFrameAsync(m_cam.sourceUuid, this, std::move(cb));
        return;
    }
    QPointer<PanoramaScanner> self(this);
    const bool allowObs = m_settings.captureMode == FrameCaptureMode::AutoOnvifThenObs;
    m_client->fetchSnapshotToCallback(m_cam.snapshotUri, m_cam.username, m_cam.password,
                                      [self, cb, allowObs](bool ok, const QImage &image, const QString &) {
                                          if (!self) {
                                              return;
                                          }
                                          if (ok && !image.isNull()) {
                                              cb(image);
                                          } else if (allowObs) {
                                              captureObsSourceFrameAsync(self->m_cam.sourceUuid, self.data(), cb);
                                          } else {
                                              cb(QImage());
                                          }
                                      });
}

void PanoramaScanner::buildTargets()
{
    m_targets.clear();
    const int cols = m_settings.cols;
    const int rows = m_settings.rows;
    const double minPan = m_settings.panMin;
    const double maxPan = m_settings.panMax;
    const double minTilt = m_settings.tiltMin;
    const double maxTilt = m_settings.tiltMax;
    m_targets.reserve(cols * rows);
    for (int r = 0; r < rows; ++r) {
        const double rowFrac = (rows > 1) ? static_cast<double>(r) / static_cast<double>(rows - 1) : 0.5;
        const double tilt = m_settings.invertTilt
                                ? (minTilt + rowFrac * (maxTilt - minTilt))
                                : (maxTilt - rowFrac * (maxTilt - minTilt));
        for (int cIdx = 0; cIdx < cols; ++cIdx) {
            const int c = (r % 2 == 0) ? cIdx : (cols - 1 - cIdx);
            const double colFrac =
                (cols > 1) ? static_cast<double>(c) / static_cast<double>(cols - 1) : 0.5;
            const double pan = m_settings.invertPan
                                   ? (maxPan - colFrac * (maxPan - minPan))
                                   : (minPan + colFrac * (maxPan - minPan));
            m_targets.push_back(GridTarget{c, r, pan, tilt});
        }
    }
}

void PanoramaScanner::stopWorkerThread()
{
    if (m_stitchThread.joinable()) {
        m_stitchThread.join();
    }
}

void PanoramaScanner::startScan(const PtzCameraEntry &cam, const PanoramaScanSettings &settings)
{
    if (!m_client || cam.ptzServiceUrl.isEmpty() || cam.profileToken.isEmpty()) {
        emit scanFinished(false, QImage(), PanoramaMeta{},
                          QStringLiteral("Camara PTZ no configurada correctamente."));
        return;
    }

    if (m_running) {
        cancelScan();
    }
    stopWorkerThread();

    const quint64 gen = ++m_generation;
    m_running = true;
    m_cam = cam;
    m_settings = settings;
    m_settings.cols = std::clamp(m_settings.cols, 1, 12);
    m_settings.rows = std::clamp(m_settings.rows, 1, 8);
    m_settings.settleDelayMs = std::clamp(m_settings.settleDelayMs, 250, 5000);
    m_settings.moveTimeoutMs = std::clamp(m_settings.moveTimeoutMs, 1000, 10000);
    m_settings.panMin = std::min(settings.panMin, settings.panMax);
    m_settings.panMax = std::max(settings.panMin, settings.panMax);
    m_settings.tiltMin = std::min(settings.tiltMin, settings.tiltMax);
    m_settings.tiltMax = std::max(settings.tiltMin, settings.tiltMax);
    m_capturedTiles.clear();
    m_currentIndex = 0;
    m_hasInitialPos = false;
    m_initialPos = PtzPosition{};
    m_hasMeasuredSample = false;
    m_hasLastTile = false;
    buildTargets();

    emit progressUpdated(0, static_cast<int>(m_targets.size()),
                         QStringLiteral("Leyendo posicion inicial de la camara..."), QImage());

    QPointer<PanoramaScanner> self(this);
    m_client->getPtzStatus(
        m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
        m_cam.clockOffsetSecs,
        [self, gen](bool ok, const PtzStatus &status, const QString &) {
            if (!self || !self->m_running || gen != self->m_generation) {
                return;
            }
            if (ok && status.valid && status.position.hasPanTilt) {
                self->m_hasInitialPos = true;
                self->m_initialPos = status.position;
            }
            self->afterInitialPose(gen);
        });
}

void PanoramaScanner::afterInitialPose(quint64 gen)
{
    if (!m_running || gen != m_generation) {
        return;
    }
    if (!m_settings.measureScale) {
        beginStep(gen);
        return;
    }
    m_rowGains = QVector<double>(m_settings.rows, 0.0);
    m_measuredPanGain = 0.0;
    m_measuredTiltGain = 0.0;
    if (m_knownFov.isValid()) {
        m_measuredPanGain = m_knownFov.panGain(m_settings.scanZoom);
        m_measuredTiltGain = m_knownFov.tiltGain(m_settings.scanZoom);
    }

    PtzProcessRunner::Options opts;
    opts.settleMs = 350;
    opts.videoLatencyMs = framesFromObs() ? m_settings.videoLatencyMs : 0;
    QPointer<PanoramaScanner> self(this);
    m_runner = std::make_unique<PtzProcessRunner>(
        m_client, m_cam,
        [self](QObject *, PtzProcessRunner::FrameCallback cb) {
            if (self) {
                self->grabFrame(std::move(cb));
            }
        },
        opts);
    measureRow(gen, m_settings.rows / 2);
}

void PanoramaScanner::measureRow(quint64 gen, int row)
{
    if (!m_running || gen != m_generation || !m_runner) {
        return;
    }
    const int rows = m_settings.rows;
    const double rowFrac = (rows > 1) ? static_cast<double>(row) / static_cast<double>(rows - 1) : 0.5;
    const double rowTilt = m_settings.tiltMax - rowFrac * (m_settings.tiltMax - m_settings.tiltMin);
    const bool needTilt = (m_measuredTiltGain == 0.0);

    refcam::FovCalibrationParams p;
    p.zooms = {m_settings.scanZoom};
    p.useBasePose = true;
    p.basePose = refcam::PtzPose{0.5 * (m_settings.panMin + m_settings.panMax), rowTilt, m_settings.scanZoom, true};
    p.measureTilt = needTilt;
    p.restoreStartPose = false;
    p.maxAttempts = 4;

    emit progressUpdated(0, static_cast<int>(m_targets.size()),
                         QStringLiteral("Midiendo el campo de vision (fila %1/%2)...").arg(row + 1).arg(rows),
                         QImage());

    QObject::disconnect(m_runner.get(), nullptr, this, nullptr);
    QPointer<PanoramaScanner> self(this);
    connect(m_runner.get(), &PtzProcessRunner::finished, this,
            [self, gen, row, needTilt](bool ok, const QString &) {
                if (!self || !self->m_running || gen != self->m_generation || !self->m_runner) {
                    return;
                }
                auto *cal = static_cast<refcam::FovCalibrator *>(self->m_runner->process());
                if (ok && cal) {
                    const double g = cal->measuredPanGain();
                    self->m_rowGains[row] = std::abs(g);
                    if (needTilt && cal->model().isValid()) {
                        self->m_measuredPanGain = cal->model().panGain(self->m_settings.scanZoom);
                        self->m_measuredTiltGain = cal->model().tiltGain(self->m_settings.scanZoom);
                    } else if (self->m_measuredPanGain == 0.0) {
                        self->m_measuredPanGain = g;
                    }
                }
                // Middle row first (it also measures tilt), then the other rows in order.
                const int rowCount = self->m_settings.rows;
                const int middle = rowCount / 2;
                int next = -1;
                for (int r = 0; r < rowCount; ++r) {
                    if (r != middle && r > (row == middle ? -1 : row)) {
                        next = r;
                        break;
                    }
                }
                QTimer::singleShot(0, self.data(), [self, gen, next]() {
                    if (!self) {
                        return;
                    }
                    if (next >= 0 && self->m_measuredPanGain != 0.0) {
                        self->measureRow(gen, next);
                    } else {
                        self->finishScaleMeasurement(gen);
                    }
                });
            });
    m_runner->start(std::make_unique<refcam::FovCalibrator>(p));
}

void PanoramaScanner::finishScaleMeasurement(quint64 gen)
{
    if (!m_running || gen != m_generation) {
        return;
    }
    if (m_runner) {
        QObject::disconnect(m_runner.get(), nullptr, this, nullptr);
    }
    if (m_measuredPanGain != 0.0 && m_measuredTiltGain != 0.0) {
        m_hasMeasuredSample = true;
        m_settings.panGain = m_measuredPanGain;
        m_settings.tiltGain = m_measuredTiltGain;
        m_settings.rowPanGains = m_rowGains;
        // The measured signs tell which way the image moves: no manual axis inversion needed.
        m_settings.invertPan = m_measuredPanGain > 0.0;
        m_settings.invertTilt = m_measuredTiltGain < 0.0;
        buildTargets();
    } else {
        emit progressUpdated(0, static_cast<int>(m_targets.size()),
                             QStringLiteral("No se pudo medir el campo de vision; la escala sera aproximada."),
                             QImage());
    }
    beginStep(gen);
}

void PanoramaScanner::cancelScan()
{
    if (!m_running) {
        return;
    }
    ++m_generation;
    m_running = false;
    if (m_runner) {
        QObject::disconnect(m_runner.get(), nullptr, this, nullptr);
        m_runner->cancel();
    }
    if (m_client && !m_cam.ptzServiceUrl.isEmpty() && !m_cam.profileToken.isEmpty()) {
        m_client->stopPtz(m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username,
                          m_cam.password, m_cam.clockOffsetSecs, nullptr);
    }
    restoreInitialPosition();
    emit scanCancelled();
}

void PanoramaScanner::beginStep(quint64 gen)
{
    if (!m_running || gen != m_generation) {
        return;
    }
    if (m_currentIndex >= static_cast<int>(m_targets.size())) {
        startStitching(gen);
        return;
    }

    const GridTarget target = m_targets.at(m_currentIndex);
    const int total = static_cast<int>(m_targets.size());
    emit progressUpdated(
        m_currentIndex, total,
        QStringLiteral("Moviendo a punto %1/%2 (P=%3, T=%4)...")
            .arg(m_currentIndex + 1)
            .arg(total)
            .arg(target.pan, 0, 'f', 2)
            .arg(target.tilt, 0, 'f', 2),
        QImage());

    QPointer<PanoramaScanner> self(this);
    m_client->absoluteMove(
        m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
        m_cam.clockOffsetSecs, target.pan, target.tilt, m_settings.scanZoom, true, 0.85,
        [self, gen, target](bool ok, const QString &err) {
            if (!self || !self->m_running || gen != self->m_generation) {
                return;
            }
            if (!ok && self->m_currentIndex == 0) {
                // Retry once without zoom in case camera restricts AbsoluteMove Zoom
                self->m_client->absoluteMove(
                    self->m_cam.ptzServiceUrl, self->m_cam.profileToken, self->m_cam.username,
                    self->m_cam.password, self->m_cam.clockOffsetSecs, target.pan, target.tilt,
                    0.0, false, 0.85,
                    [self, gen, err](bool okNoZoom, const QString &err2) {
                        if (!self || !self->m_running || gen != self->m_generation) {
                            return;
                        }
                        if (!okNoZoom) {
                            self->m_running = false;
                            emit self->scanFinished(
                                false, QImage(), PanoramaMeta{},
                                QStringLiteral("La camara no acepto AbsoluteMove ONVIF: %1")
                                    .arg(err2.isEmpty() ? err : err2));
                            return;
                        }
                        self->m_moveTimer.restart();
                        QTimer::singleShot(kInitialStatusWaitMs, self.data(), [self, gen]() {
                            if (self && self->m_running && gen == self->m_generation) {
                                self->pollStatusUntilSettled(gen, PtzPosition{}, false);
                            }
                        });
                    });
                return;
            }

            self->m_moveTimer.restart();
            QTimer::singleShot(kInitialStatusWaitMs, self.data(), [self, gen]() {
                if (self && self->m_running && gen == self->m_generation) {
                    self->pollStatusUntilSettled(gen, PtzPosition{}, false);
                }
            });
        });
}

void PanoramaScanner::pollStatusUntilSettled(quint64 gen,
                                             const PtzPosition &lastPos,
                                             bool hasLastPos)
{
    Q_UNUSED(lastPos);
    Q_UNUSED(hasLastPos);
    if (!m_running || gen != m_generation || m_currentIndex >= static_cast<int>(m_targets.size())) {
        return;
    }

    const GridTarget target = m_targets.at(m_currentIndex);
    QPointer<PanoramaScanner> self(this);

    m_client->getPtzStatus(
        m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
        m_cam.clockOffsetSecs,
        [self, gen, target](bool ok, const PtzStatus &status, const QString &) {
            if (!self || !self->m_running || gen != self->m_generation) {
                return;
            }

            double settledPan = target.pan;
            double settledTilt = target.tilt;
            if (ok && status.valid && status.position.hasPanTilt) {
                const bool reasonable =
                    std::abs(status.position.pan - target.pan) <= 0.25 &&
                    std::abs(status.position.tilt - target.tilt) <= 0.25 &&
                    status.position.pan >= self->m_settings.panMin - 0.15 &&
                    status.position.pan <= self->m_settings.panMax + 0.15 &&
                    status.position.tilt >= self->m_settings.tiltMin - 0.15 &&
                    status.position.tilt <= self->m_settings.tiltMax + 0.15;
                if (reasonable) {
                    settledPan = status.position.pan;
                    settledTilt = status.position.tilt;
                }
            }

            const qint64 elapsed = self->m_moveTimer.elapsed();
            if (!ok) {
                const int remaining = std::max(50, self->m_settings.settleDelayMs - static_cast<int>(elapsed));
                QTimer::singleShot(remaining, self.data(), [self, gen, settledPan, settledTilt]() {
                    self->captureCurrentTile(gen, settledPan, settledTilt);
                });
                return;
            }

            const bool moving = status.panTiltMoving || status.zoomMoving;
            if (!moving || elapsed >= self->m_settings.moveTimeoutMs) {
                const int wait = kPostStopSettleMs + (self->framesFromObs() ? self->m_settings.videoLatencyMs : 0);
                QTimer::singleShot(wait, self.data(), [self, gen, settledPan, settledTilt]() {
                    self->captureCurrentTile(gen, settledPan, settledTilt);
                });
                return;
            }

            QTimer::singleShot(kPollIntervalMs, self.data(), [self, gen, status]() {
                if (self && self->m_running && gen == self->m_generation) {
                    self->pollStatusUntilSettled(gen, status.position, status.position.hasPanTilt);
                }
            });
        });
}

void PanoramaScanner::captureCurrentTile(quint64 gen, double pan, double tilt)
{
    if (!m_running || gen != m_generation || m_currentIndex >= static_cast<int>(m_targets.size())) {
        return;
    }
    captureFreshTile(gen, m_targets.at(m_currentIndex), pan, tilt, 0);
}

// A tile is accepted only when (a) two grabs 200 ms apart show no motion and (b) it is not
// identical to the previous tile. With delayed streams (RTSP/NDI through OBS) the frame
// shown right after the camera stops can still be from before or during the move; such a
// tile lands in the wrong place of the panorama and every click near it is off.
void PanoramaScanner::captureFreshTile(quint64 gen, const GridTarget &target, double pan, double tilt, int attempt)
{
    if (!m_running || gen != m_generation) {
        return;
    }
    QPointer<PanoramaScanner> self(this);
    grabFrame([self, gen, target, pan, tilt, attempt](const QImage &first) {
        if (!self || !self->m_running || gen != self->m_generation) {
            return;
        }
        if (first.isNull()) {
            self->recordCapturedTile(gen, target, pan, tilt, QImage());
            return;
        }
        QTimer::singleShot(200, self.data(), [self, gen, target, pan, tilt, attempt, first]() {
            if (!self || !self->m_running || gen != self->m_generation) {
                return;
            }
            self->grabFrame([self, gen, target, pan, tilt, attempt, first](const QImage &second) {
                if (!self || !self->m_running || gen != self->m_generation) {
                    return;
                }
                const QImage use = second.isNull() ? first : second;
                const refcam::GrayFrame ga = refcam::toGrayFrame(first, 320);
                const refcam::GrayFrame gb = refcam::toGrayFrame(use, 320);
                bool stable = true;
                if (ga.width == gb.width && ga.height == gb.height) {
                    const refcam::ShiftResult s = refcam::phaseCorrelate(ga, gb, 128, 0.05);
                    stable = !s.ok || std::hypot(s.dx / ga.width, s.dy / ga.height) <= 0.006;
                }
                bool stale = false;
                if (self->m_hasLastTile && self->m_lastTileGray.width == gb.width &&
                    self->m_lastTileGray.height == gb.height) {
                    const refcam::ShiftResult s = refcam::phaseCorrelate(self->m_lastTileGray, gb, 128, 0.25);
                    stale = s.ok && std::hypot(s.dx / gb.width, s.dy / gb.height) < 0.01;
                }
                if ((!stable || stale) && attempt < 8) {
                    emit self->progressUpdated(self->m_currentIndex, static_cast<int>(self->m_targets.size()),
                                               QStringLiteral("Esperando imagen quieta y actualizada..."), QImage());
                    QTimer::singleShot(300, self.data(), [self, gen, target, pan, tilt, attempt]() {
                        if (self) {
                            self->captureFreshTile(gen, target, pan, tilt, attempt + 1);
                        }
                    });
                    return;
                }
                self->m_lastTileGray = gb;
                self->m_hasLastTile = true;
                self->recordCapturedTile(gen, target, pan, tilt, use);
            });
        });
    });
}

void PanoramaScanner::recordCapturedTile(quint64 gen,
                                         const GridTarget &target,
                                         double pan,
                                         double tilt,
                                         const QImage &image)
{
    if (!m_running || gen != m_generation) {
        return;
    }

    if (!image.isNull()) {
        CapturedTile tile;
        tile.col = target.col;
        tile.row = target.row;
        tile.pan = pan;
        tile.tilt = tilt;
        tile.image = image;
        m_capturedTiles.push_back(std::move(tile));
    }

    ++m_currentIndex;
    const int total = static_cast<int>(m_targets.size());
    emit progressUpdated(
        m_currentIndex, total,
        QStringLiteral("Capturado %1/%2 (%3 valido(s))...")
            .arg(m_currentIndex)
            .arg(total)
            .arg(m_capturedTiles.size()),
        image);

    if (m_currentIndex >= total) {
        startStitching(gen);
    } else {
        beginStep(gen);
    }
}

void PanoramaScanner::startStitching(quint64 gen)
{
    if (!m_running || gen != m_generation) {
        return;
    }

    const int total = static_cast<int>(m_targets.size());
    emit progressUpdated(total, total, QStringLiteral("Uniendo y alineando panoramica..."), QImage());

    restoreInitialPosition();
    stopWorkerThread();

    QVector<CapturedTile> tilesCopy = m_capturedTiles;
    PanoramaScanSettings settingsCopy = m_settings;
    QPointer<PanoramaScanner> self(this);

    m_stitchThread = std::thread([self, gen, tiles = std::move(tilesCopy), settings = settingsCopy]() {
        PanoramaBuildResult res = PanoramaBuilder::build(tiles, settings);
        if (!self) {
            return;
        }
        QMetaObject::invokeMethod(
            self.data(),
            [self, gen, res = std::move(res)]() mutable {
                if (!self || gen != self->m_generation) {
                    return;
                }
                self->m_running = false;
                if (res.ok) {
                    emit self->scanFinished(true, res.image, res.meta, QString());
                } else {
                    emit self->scanFinished(false, QImage(), PanoramaMeta{}, res.error);
                }
            },
            Qt::QueuedConnection);
    });
}

void PanoramaScanner::restoreInitialPosition()
{
    if (!m_hasInitialPos || !m_client || m_cam.ptzServiceUrl.isEmpty() ||
        m_cam.profileToken.isEmpty()) {
        return;
    }
    m_hasInitialPos = false;
    m_client->absoluteMove(
        m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
        m_cam.clockOffsetSecs, m_initialPos.pan, m_initialPos.tilt, m_initialPos.zoom,
        m_initialPos.hasZoom, 0.75, nullptr);
}

} // namespace netdev
