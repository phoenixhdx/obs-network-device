#pragma once

#include "core/device-types.hpp"
#include "refcam/ptz-process.hpp"

#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

namespace netdev {

class OnvifClient;

// Executes a refcam::PtzProcess on a real ONVIF PTZ: AbsoluteMove, GetStatus polling until
// the camera stops, settle + video-latency wait, then a fresh frame from `grabber` (ONVIF
// snapshot or the OBS source). Frames are only accepted once two consecutive grabs show no
// motion, so a delayed RTSP/NDI stream does not feed a frame from before the move.
class PtzProcessRunner : public QObject {
    Q_OBJECT

public:
    using FrameCallback = std::function<void(const QImage &)>;
    using FrameGrabber = std::function<void(QObject *context, FrameCallback cb)>;

    struct Options {
        int settleMs = 400;          // after the camera reports it stopped
        int videoLatencyMs = 0;      // extra wait for delayed streams (OBS source frames)
        int moveTimeoutMs = 8000;
        int pollMs = 200;
        int totalTimeoutMs = 240000;
        bool waitStableFrame = true;
        double stableShift = 0.004;  // max motion between two grabs (fraction of width)
        int stableGapMs = 150;
        int maxStableTries = 6;
        double moveSpeed = 1.0;
    };

    PtzProcessRunner(OnvifClient *client, const PtzCameraEntry &cam, FrameGrabber grabber, Options opts,
                     QObject *parent = nullptr);
    ~PtzProcessRunner() override;

    bool isRunning() const { return m_running; }
    refcam::PtzProcess *process() const { return m_proc.get(); }
    const refcam::PtzPose &lastPose() const { return m_pose; }

    void start(std::unique_ptr<refcam::PtzProcess> proc);
    void cancel();

signals:
    void stepMessage(const QString &message, double progress);
    void frameCaptured(const QImage &image);
    void finished(bool ok, const QString &message);

private:
    void handle(const refcam::PtzStep &step);
    void doMove(const refcam::PtzPose &target);
    void pollUntilStopped(quint64 gen, const refcam::PtzPose &commanded);
    void readFinalPose(quint64 gen, const refcam::PtzPose &commanded);
    void doCapture(quint64 gen, int attempt);
    void finish(bool ok, const QString &message);

    OnvifClient *m_client = nullptr;
    PtzCameraEntry m_cam;
    FrameGrabber m_grabber;
    Options m_opts;
    std::unique_ptr<refcam::PtzProcess> m_proc;
    refcam::PtzPose m_pose;
    bool m_running = false;
    quint64 m_gen = 0;
    QElapsedTimer m_moveTimer;
    QElapsedTimer m_totalTimer;
};

} // namespace netdev
