#include "refcam/ptz-process-runner.hpp"

#include "onvif/onvif-client.hpp"
#include "refcam/image-ops.hpp"
#include "refcam/qimage-gray.hpp"

#include <QPointer>
#include <QTimer>

#include <cmath>

namespace netdev {

using refcam::PtzPose;
using refcam::PtzStep;

PtzProcessRunner::PtzProcessRunner(OnvifClient *client, const PtzCameraEntry &cam, FrameGrabber grabber,
                                   Options opts, QObject *parent)
    : QObject(parent), m_client(client), m_cam(cam), m_grabber(std::move(grabber)), m_opts(opts)
{
}

PtzProcessRunner::~PtzProcessRunner()
{
    ++m_gen;
}

void PtzProcessRunner::start(std::unique_ptr<refcam::PtzProcess> proc)
{
    cancel();
    m_proc = std::move(proc);
    if (!m_proc || !m_client || m_cam.ptzServiceUrl.isEmpty()) {
        emit finished(false, QStringLiteral("PTZ not available"));
        return;
    }
    m_running = true;
    const quint64 gen = ++m_gen;
    m_totalTimer.start();
    QPointer<PtzProcessRunner> self(this);
    m_client->getPtzStatus(m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
                           m_cam.clockOffsetSecs, [self, gen](bool ok, const PtzStatus &st, const QString &) {
                               if (!self || gen != self->m_gen) {
                                   return;
                               }
                               PtzPose p;
                               if (ok && st.valid && st.position.hasPanTilt) {
                                   p.pan = st.position.pan;
                                   p.tilt = st.position.tilt;
                                   p.zoom = st.position.zoom;
                                   p.hasZoom = st.position.hasZoom;
                               }
                               self->m_pose = p;
                               self->handle(self->m_proc->begin(p));
                           });
}

void PtzProcessRunner::cancel()
{
    if (!m_running) {
        return;
    }
    ++m_gen;
    m_running = false;
    if (m_client) {
        m_client->stopPtz(m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
                          m_cam.clockOffsetSecs, nullptr);
    }
    emit finished(false, QStringLiteral("Cancelled"));
}

void PtzProcessRunner::finish(bool ok, const QString &message)
{
    if (!m_running) {
        return;
    }
    m_running = false;
    ++m_gen;
    emit finished(ok, message);
}

void PtzProcessRunner::handle(const PtzStep &step)
{
    if (!m_running || !m_proc) {
        return;
    }
    if (m_totalTimer.elapsed() > m_opts.totalTimeoutMs) {
        finish(false, QStringLiteral("Timed out"));
        return;
    }
    if (!step.message.empty()) {
        emit stepMessage(QString::fromStdString(step.message), m_proc->progress());
    }
    switch (step.kind) {
    case PtzStep::Kind::Move:
        doMove(step.target);
        break;
    case PtzStep::Kind::Capture:
        doCapture(m_gen, 0);
        break;
    case PtzStep::Kind::Done:
        finish(true, QString::fromStdString(step.message));
        break;
    case PtzStep::Kind::Failed:
        finish(false, QString::fromStdString(step.message));
        break;
    }
}

void PtzProcessRunner::doMove(const PtzPose &target)
{
    const quint64 gen = m_gen;
    QPointer<PtzProcessRunner> self(this);
    m_client->absoluteMove(
        m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password, m_cam.clockOffsetSecs, target.pan,
        target.tilt, target.zoom, target.hasZoom, m_opts.moveSpeed, [self, gen, target](bool ok, const QString &err) {
            if (!self || gen != self->m_gen) {
                return;
            }
            if (!ok) {
                self->finish(false, QStringLiteral("AbsoluteMove failed: %1").arg(err));
                return;
            }
            self->m_moveTimer.start();
            QTimer::singleShot(std::max(150, self->m_opts.pollMs), self.data(), [self, gen, target]() {
                if (self && gen == self->m_gen) {
                    self->pollUntilStopped(gen, target);
                }
            });
        });
}

void PtzProcessRunner::pollUntilStopped(quint64 gen, const PtzPose &commanded)
{
    QPointer<PtzProcessRunner> self(this);
    m_client->getPtzStatus(
        m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password, m_cam.clockOffsetSecs,
        [self, gen, commanded](bool ok, const PtzStatus &st, const QString &) {
            if (!self || gen != self->m_gen) {
                return;
            }
            const bool moving = ok && st.valid && (st.panTiltMoving || st.zoomMoving);
            if (moving && self->m_moveTimer.elapsed() < self->m_opts.moveTimeoutMs) {
                QTimer::singleShot(self->m_opts.pollMs, self.data(), [self, gen, commanded]() {
                    if (self && gen == self->m_gen) {
                        self->pollUntilStopped(gen, commanded);
                    }
                });
                return;
            }
            const int wait = std::max(0, self->m_opts.settleMs) + std::max(0, self->m_opts.videoLatencyMs);
            QTimer::singleShot(wait, self.data(), [self, gen, commanded]() {
                if (self && gen == self->m_gen) {
                    self->readFinalPose(gen, commanded);
                }
            });
        });
}

void PtzProcessRunner::readFinalPose(quint64 gen, const PtzPose &commanded)
{
    QPointer<PtzProcessRunner> self(this);
    m_client->getPtzStatus(m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
                           m_cam.clockOffsetSecs, [self, gen, commanded](bool ok, const PtzStatus &st, const QString &) {
                               if (!self || gen != self->m_gen) {
                                   return;
                               }
                               PtzPose p = commanded;
                               if (ok && st.valid && st.position.hasPanTilt) {
                                   p.pan = st.position.pan;
                                   p.tilt = st.position.tilt;
                                   if (st.position.hasZoom) {
                                       p.zoom = st.position.zoom;
                                       p.hasZoom = true;
                                   }
                               }
                               if (!commanded.hasZoom && !p.hasZoom) {
                                   p.zoom = self->m_pose.zoom;
                               }
                               self->m_pose = p;
                               self->handle(self->m_proc->afterMove(p));
                           });
}

void PtzProcessRunner::doCapture(quint64 gen, int attempt)
{
    if (!m_grabber) {
        finish(false, QStringLiteral("No video source for this PTZ"));
        return;
    }
    QPointer<PtzProcessRunner> self(this);
    m_grabber(this, [self, gen, attempt](const QImage &first) {
        if (!self || gen != self->m_gen) {
            return;
        }
        if (first.isNull()) {
            if (attempt < 3) {
                QTimer::singleShot(300, self.data(), [self, gen, attempt]() {
                    if (self && gen == self->m_gen) {
                        self->doCapture(gen, attempt + 1);
                    }
                });
            } else {
                self->finish(false, QStringLiteral("Could not grab a frame from the PTZ video"));
            }
            return;
        }
        if (!self->m_opts.waitStableFrame) {
            emit self->frameCaptured(first);
            self->handle(self->m_proc->afterCapture(refcam::toGrayFrame(first)));
            return;
        }
        QTimer::singleShot(self->m_opts.stableGapMs, self.data(), [self, gen, attempt, first]() {
            if (!self || gen != self->m_gen) {
                return;
            }
            self->m_grabber(self.data(), [self, gen, attempt, first](const QImage &second) {
                if (!self || gen != self->m_gen) {
                    return;
                }
                const QImage use = second.isNull() ? first : second;
                bool stable = true;
                if (!second.isNull() && second.size() == first.size()) {
                    const refcam::GrayFrame a = refcam::toGrayFrame(first, 320);
                    const refcam::GrayFrame b = refcam::toGrayFrame(second, 320);
                    const refcam::ShiftResult s = refcam::phaseCorrelate(a, b, 128, 0.05);
                    stable = !s.ok || std::hypot(s.dx / a.width, s.dy / a.height) <= self->m_opts.stableShift;
                }
                if (!stable && attempt + 1 < self->m_opts.maxStableTries) {
                    emit self->stepMessage(QStringLiteral("Waiting for the image to settle..."), self->m_proc->progress());
                    self->doCapture(gen, attempt + 1);
                    return;
                }
                emit self->frameCaptured(use);
                self->handle(self->m_proc->afterCapture(refcam::toGrayFrame(use)));
            });
        });
    });
}

} // namespace netdev
