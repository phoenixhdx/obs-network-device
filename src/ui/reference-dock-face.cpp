// Face selection + PTZ face tracking for the reference camera dock.
//
// Press and hold on a face in the reference view -> the face under the cursor is detected
// and outlined; on release the selected PTZ aims at it (calibration) and a
// FaceTrackSession takes over: identity confirmed on the PTZ's own image (embeddings),
// closed loop on the PTZ image, the reference image as fallback. Detection / recognition
// run on the FaceWorker thread; frames come from obs-frame-capture (graphics task). All
// overlays are painted by the dock's views only: captured frames are never modified and
// nothing is drawn into OBS sources or the program output.

#include "reference-dock.hpp"

#include "core/kandao-panorama-hub.hpp"
#include "core/obs-frame-capture.hpp"
#include "facetrack/qimage-rgb.hpp"
#include "refcam/ptz-selection.hpp"
#include "ui/face-tracking-settings-dialog.hpp"
#include "ui/refcam-text.hpp"
#include "ui/reference-view-widget.hpp"

#include <obs-module.h>

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDir>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace netdev {

namespace {

constexpr int kRefChannel = 0;

QColor stateColor(facetrack::TrackState s)
{
    switch (s) {
    case facetrack::TrackState::Tracking:
        return QColor(34, 197, 94);
    case facetrack::TrackState::Aiming:
    case facetrack::TrackState::Acquiring:
        return QColor(56, 189, 248);
    case facetrack::TrackState::Searching:
        return QColor(250, 204, 21);
    case facetrack::TrackState::Paused:
        return QColor(167, 139, 250);
    case facetrack::TrackState::Lost:
        return QColor(248, 113, 113);
    case facetrack::TrackState::Idle:
        break;
    }
    return QColor(156, 163, 175);
}

QString moduleFile(const char *rel)
{
    QString out;
    if (char *p = obs_module_file(rel)) {
        out = QString::fromUtf8(p);
        bfree(p);
    }
    return out;
}

} // namespace

double ReferenceDockWidget::now() const
{
    return static_cast<double>(m_clock.nsecsElapsed()) * 1e-9;
}

void ReferenceDockWidget::setupFaceUi(QVBoxLayout *root)
{
    m_faceBar = new QWidget(this);
    auto *h = new QHBoxLayout(m_faceBar);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(4);
    auto *label = new QLabel(L("FaceTrack.Framing"), m_faceBar);
    label->setToolTip(L("FaceTrack.HoldHint"));
    h->addWidget(label);
    m_framingGroup = new QButtonGroup(this);
    m_framingGroup->setExclusive(true);
    const struct {
        facetrack::FramingMode mode;
        const char *text;
        const char *tip;
    } modes[] = {{facetrack::FramingMode::CloseUp, "FaceTrack.CloseUp", "FaceTrack.CloseUpTip"},
                 {facetrack::FramingMode::Medium, "FaceTrack.Medium", "FaceTrack.MediumTip"},
                 {facetrack::FramingMode::Group, "FaceTrack.Group", "FaceTrack.GroupTip"}};
    for (const auto &m : modes) {
        auto *b = new QPushButton(L(m.text), m_faceBar);
        b->setCheckable(true);
        b->setToolTip(L(m.tip));
        m_framingGroup->addButton(b, static_cast<int>(m.mode));
        h->addWidget(b);
    }
    m_followSpeakerCheck = new QCheckBox(L("FaceTrack.FollowSpeaker"), m_faceBar);
    m_followSpeakerCheck->setEnabled(false);
    m_followSpeakerCheck->setToolTip(L("FaceTrack.FollowSpeakerNeedsKandao"));
    h->addWidget(m_followSpeakerCheck);
    h->addStretch(1);
    m_stopTrackBtn = new QPushButton(L("FaceTrack.Stop"), m_faceBar);
    m_stopTrackBtn->setToolTip(L("FaceTrack.StopTip"));
    m_stopTrackBtn->setEnabled(false);
    h->addWidget(m_stopTrackBtn);
    m_faceSettingsBtn = new QPushButton(L("FaceTrack.SettingsButton"), m_faceBar);
    h->addWidget(m_faceSettingsBtn);
    root->addWidget(m_faceBar);

    connect(m_framingGroup, &QButtonGroup::idClicked, this,
            [this](int id) { onFramingChosen(static_cast<facetrack::FramingMode>(id)); });
    connect(m_stopTrackBtn, &QPushButton::clicked, this, [this]() {
        const int idx = selectedPtzIndex();
        if (QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier) || idx < 0) {
            stopAllFaceTracking();
        } else if (!stopFaceTracking(m_ptzs.at(idx).link.cameraKey)) {
            stopAllFaceTracking();
        }
    });
    connect(m_faceSettingsBtn, &QPushButton::clicked, this, &ReferenceDockWidget::onFaceSettings);
    connect(m_followSpeakerCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_faceSettings.followSpeaker = on;
        saveFaceSettings();
        updateFollowSpeaker();
    });
    connect(&KandaoPanoramaHub::instance(), &KandaoPanoramaHub::speakerUpdated, this, &ReferenceDockWidget::onSpeaker);
    connect(&KandaoPanoramaHub::instance(), &KandaoPanoramaHub::calibrationUpdatedFromSource, this,
            [this](const FisheyeCalibration &oldCal, const FisheyeCalibration &newCal) {
                const bool orientChanged = (oldCal.flip180 != newCal.flip180) ||
                                           (oldCal.mirrorH != newCal.mirrorH) ||
                                           (std::abs(oldCal.yawOffsetDeg - newCal.yawOffsetDeg) > 1e-4);
                if (!orientChanged) {
                    return;
                }
                auto wrap360 = [](double deg) {
                    double r = std::fmod(deg, 360.0);
                    if (r < 0.0) r += 360.0;
                    return r;
                };
                const bool oldInvX = (oldCal.flip180 != oldCal.mirrorH);
                const bool newInvX = (newCal.flip180 != newCal.mirrorH);

                bool anyUpdated = false;
                for (const ReferenceCameraConfig &ref : m_refs) {
                    if (ref.sourceKind != QLatin1String("kandao_panorama_source")) {
                        continue;
                    }
                    for (const ReferencePtzLink &link : ref.ptzs) {
                        refcam::PairCalibration cal;
                        if (!m_store.loadCalibration(ref.id, link.cameraKey, link.fallbackHostKey, cal)) {
                            continue;
                        }
                        if (cal.points.empty()) {
                            continue;
                        }
                        for (refcam::CalPoint &pt : cal.points) {
                            const double uRawOld = oldInvX ? (1.0 - pt.u) : pt.u;
                            const double angleDeg = wrap360(uRawOld * 360.0 + oldCal.yawOffsetDeg);
                            const double vWorld = oldCal.flip180 ? (1.0 - pt.v) : pt.v;

                            const double uRawNew = wrap360(angleDeg - newCal.yawOffsetDeg) / 360.0;
                            pt.u = std::clamp(newInvX ? (1.0 - uRawNew) : uRawNew, 0.0, 1.0);
                            pt.v = std::clamp(newCal.flip180 ? (1.0 - vWorld) : vWorld, 0.0, 1.0);
                        }
                        m_store.saveCalibration(cal);
                        anyUpdated = true;
                    }
                }
                if (anyUpdated) {
                    const QString curId = (m_refIndex >= 0 && m_refIndex < m_refs.size()) ? m_refs[m_refIndex].id : QString();
                    reloadReferences(curId);
                }
            });
}

void ReferenceDockWidget::loadFaceSettings()
{
    m_faceSettingsPath = QDir(m_store.referenceDir()).filePath(QStringLiteral("face-tracking.json"));
    m_faceSettings = loadFaceTrackingSettings(m_faceSettingsPath);
    m_bundledDetector = moduleFile("models/face_detection_yunet_2026may.onnx");
    m_bundledRecognizer = moduleFile("models/face_recognition_sface_2021dec.onnx");
    if (auto *b = m_framingGroup->button(static_cast<int>(m_faceSettings.framing))) {
        b->setChecked(true);
    }
}

void ReferenceDockWidget::saveFaceSettings()
{
    saveFaceTrackingSettings(m_faceSettingsPath, m_faceSettings);
}

facetrack::FaceEngineConfig ReferenceDockWidget::faceEngineConfig() const
{
    facetrack::FaceEngineConfig c;
    c.runtimeLibrary = m_faceSettings.runtimeLibrary.toStdString();
    c.detector = m_faceSettings.detector;
    c.embedder = m_faceSettings.embedder;
    // InsightFace models are never bundled: they need a user-supplied path.
    const bool scrfd = c.detector == facetrack::DetectorKind::Scrfd;
    const bool arc = c.embedder == facetrack::EmbedderKind::ArcFace;
    c.detectorModel = (!m_faceSettings.detectorModel.isEmpty() ? m_faceSettings.detectorModel
                                                               : (scrfd ? QString() : m_bundledDetector))
                          .toStdString();
    c.embedderModel = (!m_faceSettings.embedderModel.isEmpty() ? m_faceSettings.embedderModel
                                                               : (arc ? QString() : m_bundledRecognizer))
                          .toStdString();
    c.preferGpu = m_faceSettings.preferGpu;
    c.threads = m_faceSettings.threads;
    c.matchThreshold = m_faceSettings.matchThreshold;
    return c;
}

void ReferenceDockWidget::createFaceWorker()
{
    m_faceWorker.reset();
    const facetrack::FaceEngineConfig cfg = faceEngineConfig();
    m_faceWorker = std::make_unique<facetrack::FaceWorker>(
        [cfg]() { return facetrack::createOnnxFaceEngine(cfg); },
        [this](facetrack::FaceJobResult r) {
            // Worker thread -> UI thread. Queued events to a deleted receiver are dropped,
            // and the worker is joined in the destructor before the dock goes away.
            QMetaObject::invokeMethod(
                this, [this, r = std::move(r)]() { onFaceResult(r); }, Qt::QueuedConnection);
        });
}

ReferenceDockWidget::PtzRuntime *ReferenceDockWidget::ptzByKey(const QString &key)
{
    for (PtzRuntime &r : m_ptzs) {
        if (r.link.cameraKey == key) {
            return &r;
        }
    }
    return nullptr;
}

int ReferenceDockWidget::selectedPtzIndex() const
{
    const ReferenceCameraConfig *ref = (m_refIndex >= 0 && m_refIndex < m_refs.size()) ? &m_refs[m_refIndex] : nullptr;
    if (!ref || ref->selectedPtz < 0 || ref->selectedPtz >= m_ptzs.size()) {
        return -1;
    }
    return ref->selectedPtz;
}

// ---------------------------------------------------------------------------------------
// Reference frames: detection for the hold selection and the fallback search
// ---------------------------------------------------------------------------------------

void ReferenceDockWidget::onReferenceImageForFaces(const QImage &img)
{
    m_lastRefImage = img;
    if (!m_faceWorker || img.isNull()) {
        return;
    }
    m_refAspect = static_cast<double>(img.width()) / std::max(1, img.height());
    const double t = now();
    if (m_holdActive || m_startPending) {
        if (!m_refJobInFlight) {
            submitReferenceJob(img, false, m_holdU, m_holdV);
        }
        return;
    }
    if (m_externalDetectWanted && !m_refJobInFlight) {
        m_externalDetectWanted = false;
        submitReferenceJob(img, false, -1.0, -1.0);
        return;
    }
    bool want = m_followActive, emb = false, any = m_followActive; // the speaker needs fresh faces
    for (auto &kv : m_faceSessions) {
        const facetrack::FaceTrackSession &s = *kv.second.session;
        if (!s.active()) {
            continue;
        }
        any = true;
        want = want || s.wantsReferenceDetections();
        emb = emb || s.wantsReferenceEmbeddings();
    }
    const double period = want ? 1.0 / std::max(1, m_faceSettings.referenceFps) : (any ? 0.5 : -1.0);
    if (period > 0.0 && !m_refJobInFlight && t - m_lastRefJob >= period) {
        submitReferenceJob(img, emb, -1.0, -1.0);
    }
}

void ReferenceDockWidget::submitReferenceJob(const QImage &img, bool embeddings, double probeU, double probeV)
{
    facetrack::FaceJob job;
    job.channel = kRefChannel;
    job.seq = ++m_refSeq;
    job.time = now();
    // The widths are meant for 16:9. A wider reference (a 360 panorama, 2560x720) keeps the
    // same vertical detail: its faces are small already, halving them would lose them.
    const double wide = std::max(1.0, static_cast<double>(img.width()) / std::max(1, img.height()) / (16.0 / 9.0));
    job.frame = facetrack::toRgbFrame(img, static_cast<int>(std::lround(1280 * wide)));
    job.detectWidth = static_cast<int>(std::lround(m_faceSettings.referenceDetectWidth * wide));
    job.embeddings = embeddings;
    job.probeU = probeU;
    job.probeV = probeV;
    m_refJobInFlight = true;
    m_lastRefJob = job.time;
    m_faceWorker->submit(std::move(job));
}

int ReferenceDockWidget::faceUnder(double u, double v) const
{
    int best = -1;
    double bestD = 1e9;
    for (int i = 0; i < static_cast<int>(m_refFaces.size()); ++i) {
        const facetrack::Box &b = m_refFaces[static_cast<size_t>(i)].det.box;
        const double d = std::hypot(b.cx() - u, (b.cy() - v) / std::max(1e-3, m_refAspect)) / std::max(1e-3, b.w);
        if ((b.contains(u, v) || d < 1.0) && d < bestD) {
            bestD = d;
            best = i;
        }
    }
    return best;
}

void ReferenceDockWidget::onFaceResult(const facetrack::FaceJobResult &r)
{
    const double aspect = r.frameHeight > 0 ? static_cast<double>(r.frameWidth) / r.frameHeight : 16.0 / 9.0;
    if (r.channel == kRefChannel) {
        m_refJobInFlight = false;
        if (!r.error.empty() && r.faces.empty()) {
            m_status->setText(L("FaceTrack.EngineError").arg(QString::fromStdString(r.error)));
        }
        // Keep the embeddings of the previous result for faces that did not get one now
        // (the hold probe only embeds the face under the cursor).
        m_refFaces = r.faces;
        m_refFacesTime = r.time;
        ++m_refDetections;
        for (auto &kv : m_faceSessions) {
            kv.second.session->onReferenceFaces(r.time, aspect, m_refFaces);
        }
        if (m_holdActive) {
            m_holdFaceIdx = faceUnder(m_holdU, m_holdV);
            if (m_holdFaceIdx < 0) {
                m_status->setText(L("FaceTrack.NoFaceHere"));
            } else {
                m_status->setText(L("FaceTrack.ReleaseToTrack"));
            }
        }
        if (m_startPending) {
            m_holdFaceIdx = faceUnder(m_holdU, m_holdV);
            const bool ready = m_holdFaceIdx >= 0 &&
                               (m_refFaces[static_cast<size_t>(m_holdFaceIdx)].hasEmbedding() ||
                                !m_faceWorker->hasEmbedder());
            if (ready || now() - m_pendingSince > 1.5) {
                m_startPending = false;
                startTrackingFromHold(m_pendingMods);
            } else if (!m_refJobInFlight && !m_lastRefImage.isNull()) {
                submitReferenceJob(m_lastRefImage, false, m_holdU, m_holdV);
            }
        }
        refreshFaceOverlay();
        return;
    }
    for (auto &kv : m_faceSessions) {
        FaceSessionRt &fs = kv.second;
        if (fs.channel != r.channel) {
            continue;
        }
        if (!r.error.empty() && r.faces.empty()) {
            m_status->setText(L("FaceTrack.EngineError").arg(QString::fromStdString(r.error)));
        }
        fs.session->onPtzFaces(r.time, aspect, r.faces);
        break;
    }
    refreshFaceOverlay();
}

// ---------------------------------------------------------------------------------------
// Press and hold -> select -> track
// ---------------------------------------------------------------------------------------

void ReferenceDockWidget::onHoldStarted(double u, double v)
{
    m_holdActive = true;
    m_holdU = u;
    m_holdV = v;
    m_holdFaceIdx = faceUnder(u, v);
    if (!m_faceWorker || (!m_faceWorker->engineReady() && !m_faceWorker->engineError().empty())) {
        m_status->setText(L("FaceTrack.EngineError")
                              .arg(m_faceWorker ? QString::fromStdString(m_faceWorker->engineError()) : QString()));
    } else {
        m_status->setText(L("FaceTrack.Detecting"));
    }
    if (!m_lastRefImage.isNull() && !m_refJobInFlight) {
        submitReferenceJob(m_lastRefImage, false, u, v);
    }
    refreshFaceOverlay();
}

void ReferenceDockWidget::onHoldMoved(double u, double v)
{
    m_holdU = u;
    m_holdV = v;
    const int idx = faceUnder(u, v);
    if (idx != m_holdFaceIdx) {
        m_holdFaceIdx = idx;
        refreshFaceOverlay();
    }
}

void ReferenceDockWidget::onHoldCancelled()
{
    m_holdActive = false;
    m_holdFaceIdx = -1;
    m_status->clear();
    refreshFaceOverlay();
}

void ReferenceDockWidget::onHoldReleased(double u, double v, Qt::KeyboardModifiers mods)
{
    m_holdActive = false;
    m_holdU = u;
    m_holdV = v;
    m_holdFaceIdx = faceUnder(u, v);
    if (m_holdFaceIdx < 0 && m_refJobInFlight) {
        // The first detection is still running: decide when it arrives.
        m_startPending = true;
        m_pendingMods = mods;
        m_pendingSince = now();
        return;
    }
    if (m_holdFaceIdx < 0) {
        // No face there: a long press is still a click (center the PTZ on that point).
        refreshFaceOverlay();
        onViewClicked(u, v, mods);
        return;
    }
    const bool hasEmb = m_refFaces[static_cast<size_t>(m_holdFaceIdx)].hasEmbedding();
    if (!hasEmb && m_faceWorker && m_faceWorker->hasEmbedder()) {
        // Embedding of this face not computed yet (cursor moved onto it): get it first.
        m_startPending = true;
        m_pendingMods = mods;
        m_pendingSince = now();
        if (!m_refJobInFlight && !m_lastRefImage.isNull()) {
            submitReferenceJob(m_lastRefImage, false, u, v);
        }
        return;
    }
    startTrackingFromHold(mods);
}

void ReferenceDockWidget::startTrackingFromHold(Qt::KeyboardModifiers mods)
{
    if (m_holdFaceIdx < 0 || m_holdFaceIdx >= static_cast<int>(m_refFaces.size())) {
        refreshFaceOverlay();
        onViewClicked(m_holdU, m_holdV, mods); // no face: behave like a click
        return;
    }
    const facetrack::FaceObservation face = m_refFaces[static_cast<size_t>(m_holdFaceIdx)];
    const double t = now();

    // Ctrl + hold on another face while the selected PTZ tracks: add it to the group.
    const int sel = selectedPtzIndex();
    if (mods.testFlag(Qt::ControlModifier) && sel >= 0) {
        auto it = m_faceSessions.find(m_ptzs.at(sel).link.cameraKey);
        if (it != m_faceSessions.end() && it->second.session->active()) {
            it->second.session->addGroupMember(face);
            it->second.session->setFraming(t, facetrack::FramingMode::Group);
            if (auto *b = m_framingGroup->button(static_cast<int>(facetrack::FramingMode::Group))) {
                b->setChecked(true);
            }
            m_status->setText(L("FaceTrack.GroupAdded").arg(it->second.session->groupMemberCount()));
            return;
        }
    }

    bool switched = false;
    const int idx = choosePtz(mods, switched); // respects "Don't move the camera on Program"
    if (idx < 0) {
        return;
    }
    PtzRuntime &r = m_ptzs[idx];
    if (!r.online || !r.hasCal) {
        m_status->setText(L("RefCam.Dock.NeedCalibration"));
        return;
    }
    if (!r.fov.isValid()) {
        m_status->setText(L("FaceTrack.NeedFov"));
        return;
    }
    if (r.cam.sourceUuid.isEmpty()) {
        m_status->setText(L("FaceTrack.NoPtzSource").arg(r.link.displayName));
        return;
    }
    const QString key = r.link.cameraKey;
    stopFaceTracking(key, false);

    facetrack::SessionParams p;
    p.framing = static_cast<facetrack::FramingMode>(std::max(0, m_framingGroup->checkedId()));
    p.ptzVideoLatency = m_faceSettings.latencyFor(key) / 1000.0;
    p.drive.absoluteSteps = m_faceSettings.absoluteSteps;
    p.control.maxSpeedViews = m_faceSettings.maxSpeedViews;
    p.searchTimeout = m_faceSettings.searchTimeoutSec;
    const double thr = m_faceSettings.matchThreshold > 0.0 ? m_faceSettings.matchThreshold
                                                           : facetrack::defaultMatchThreshold(m_faceSettings.embedder);
    p.acceptSimilarity = thr;
    p.rejectSimilarity = std::max(0.05, thr - 0.16);
    p.plausibleSimilarity = std::max(0.1, thr - 0.11);

    FaceSessionRt fs;
    fs.key = key;
    fs.name = r.link.displayName;
    fs.color = r.link.color;
    fs.channel = m_nextFaceChannel++;
    fs.session = std::make_unique<facetrack::FaceTrackSession>(p, &r.map, depthBlend(), r.fov);
    fs.wasOnProgram = r.onProgram;
    if (r.hasPose) {
        fs.session->onPose(t, r.pose);
    }
    fs.session->onReferenceFaces(m_refFacesTime, m_refAspect, m_refFaces);
    std::string err;
    if (!fs.session->start(t, face, m_refAspect, fs.ptzAspect, &err)) {
        m_status->setText(QString::fromStdString(err));
        return;
    }
    m_displayedPtzKey = key;
    m_faceSessions.emplace(key, std::move(fs));
    m_stopTrackBtn->setEnabled(true);
    m_status->setText(L("FaceTrack.Started").arg(r.link.displayName));
    if (!m_faceTimer.isActive()) {
        m_faceTimer.start(50);
    }
    applyProgramToFaceSessions();
    refreshFaceOverlay();
}

bool ReferenceDockWidget::stopFaceTracking(const QString &key, bool sendStop)
{
    auto it = m_faceSessions.find(key);
    if (it == m_faceSessions.end()) {
        return false;
    }
    it->second.session->stop(now());
    if (sendStop) {
        if (PtzRuntime *r = ptzByKey(key)) {
            m_client.stopPtz(r->cam.ptzServiceUrl, r->cam.profileToken, r->cam.username, r->cam.password,
                             r->cam.clockOffsetSecs, nullptr);
        }
        m_status->setText(L("FaceTrack.Stopped").arg(it->second.name));
    }
    m_faceSessions.erase(it);
    m_stopTrackBtn->setEnabled(!m_faceSessions.empty());
    if (m_faceSessions.empty()) {
        m_faceTimer.stop();
    }
    refreshFaceOverlay();
    return true;
}

void ReferenceDockWidget::stopAllFaceTracking()
{
    QStringList keys;
    for (const auto &kv : m_faceSessions) {
        keys << kv.first;
    }
    for (const QString &k : keys) {
        stopFaceTracking(k);
    }
    m_holdActive = false;
    m_startPending = false;
    refreshFaceOverlay();
}

void ReferenceDockWidget::onFramingChosen(facetrack::FramingMode mode)
{
    m_faceSettings.framing = mode;
    saveFaceSettings();
    const int sel = selectedPtzIndex();
    if (sel < 0) {
        return;
    }
    auto it = m_faceSessions.find(m_ptzs.at(sel).link.cameraKey);
    if (it != m_faceSessions.end()) {
        it->second.session->setFraming(now(), mode);
    }
}

void ReferenceDockWidget::onFaceSettings()
{
    const int sel = selectedPtzIndex();
    const QString key = sel >= 0 ? m_ptzs.at(sel).link.cameraKey : QString();
    const QString name = sel >= 0 ? m_ptzs.at(sel).link.displayName : QString();
    QString status;
    if (!facetrack::onnxRuntimeCompiledIn()) {
        status = L("FaceTrack.NoOrtBuild");
    } else if (m_faceWorker && m_faceWorker->engineReady()) {
        status = QString::fromStdString(m_faceWorker->engineInfo());
        if (!m_faceWorker->engineError().empty()) {
            status += QStringLiteral("\n") + QString::fromStdString(m_faceWorker->engineError());
        }
    } else if (m_faceWorker && !m_faceWorker->engineError().empty()) {
        status = QString::fromStdString(m_faceWorker->engineError());
    } else {
        status = L("FaceTrack.EngineNotLoaded");
    }
    FaceTrackingSettingsDialog dlg(m_faceSettings, key, name, status, this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    const FaceTrackingSettings old = m_faceSettings;
    m_faceSettings = dlg.settings();
    saveFaceSettings();
    const bool engineChanged = old.detector != m_faceSettings.detector ||
                               old.detectorModel != m_faceSettings.detectorModel ||
                               old.embedder != m_faceSettings.embedder ||
                               old.embedderModel != m_faceSettings.embedderModel ||
                               old.runtimeLibrary != m_faceSettings.runtimeLibrary ||
                               old.preferGpu != m_faceSettings.preferGpu || old.threads != m_faceSettings.threads ||
                               old.matchThreshold != m_faceSettings.matchThreshold;
    if (engineChanged) {
        stopAllFaceTracking();
        createFaceWorker();
    }
    for (auto &kv : m_faceSessions) {
        facetrack::SessionParams &p = kv.second.session->params();
        p.ptzVideoLatency = m_faceSettings.latencyFor(kv.first) / 1000.0;
        p.searchTimeout = m_faceSettings.searchTimeoutSec;
        p.control.maxSpeedViews = m_faceSettings.maxSpeedViews;
    }
    applyProgramToFaceSessions();
    m_ptzView->setVisible(m_faceSettings.showPtzView);
}

// ---------------------------------------------------------------------------------------
// Periodic work: PTZ frames, poses, control commands
// ---------------------------------------------------------------------------------------

void ReferenceDockWidget::onFaceTimer()
{
    const double t = now();
    if (m_startPending && t - m_pendingSince > 2.0) {
        // The detection did not answer in time (engine missing or overloaded): click instead.
        m_startPending = false;
        onViewClicked(m_holdU, m_holdV, m_pendingMods);
    }
    if (m_faceSessions.empty() && !m_startPending && !m_followActive) {
        m_faceTimer.stop(); // it was started only for an external start's timeout
        return;
    }
    for (auto &kv : m_faceSessions) {
        FaceSessionRt &fs = kv.second;
        facetrack::FaceTrackSession &s = *fs.session;
        if (!s.active() || s.state() == facetrack::TrackState::Lost) {
            continue;
        }
        if (!fs.poseInFlight && t - fs.lastPoseReq >= 0.2) {
            pollPtzPose(fs);
        }
        if (!fs.frameInFlight && t - fs.lastFrameReq >= 1.0 / std::max(1, m_faceSettings.ptzFps) &&
            !m_faceWorker->busy(fs.channel)) {
            grabPtzFrame(fs);
        }
        sendDrive(fs, s.tick(t));
    }
    // Reference frames are polled by the dock while it is visible; keep them coming for the
    // fallback search when it is hidden.
    if (!isVisible()) {
        bool poll = m_followActive; // faces for the next speaker
        for (auto &kv : m_faceSessions) {
            poll = poll || kv.second.session->wantsReferenceDetections();
        }
        // At the detection rate, not every tick: a 2560x720 readback 20 times a second for a
        // panorama that changes 2-5 times a second would be waste.
        if (poll && t - m_lastHiddenPoll >= 1.0 / std::max(1, m_faceSettings.referenceFps)) {
            m_lastHiddenPoll = t;
            pollFrame();
        }
    }
    refreshFaceOverlay();
}

void ReferenceDockWidget::grabPtzFrame(FaceSessionRt &fs)
{
    PtzRuntime *r = ptzByKey(fs.key);
    if (!r || r->cam.sourceUuid.isEmpty()) {
        return;
    }
    fs.frameInFlight = true;
    fs.lastFrameReq = now();
    QPointer<ReferenceDockWidget> self(this);
    const QString key = fs.key;
    captureObsSourceFrameAsync(r->cam.sourceUuid, this, [self, key](const QImage &img) {
        if (!self) {
            return;
        }
        auto it = self->m_faceSessions.find(key);
        if (it == self->m_faceSessions.end()) {
            return;
        }
        FaceSessionRt &fs = it->second;
        fs.frameInFlight = false;
        if (img.isNull()) {
            return;
        }
        const double t = self->now();
        fs.ptzAspect = static_cast<double>(img.width()) / std::max(1, img.height());
        if (self->m_ptzView->isVisible() && key == self->m_displayedPtzKey) {
            self->m_ptzView->setImage(img);
        }
        facetrack::FaceJob job;
        job.channel = fs.channel;
        job.seq = ++fs.seq;
        job.time = t;
        job.frame = facetrack::toRgbFrame(img, 960);
        job.detectWidth = self->m_faceSettings.ptzDetectWidth;
        job.embeddings = fs.session->wantsPtzEmbeddings(t);
        facetrack::Box roi;
        if (fs.session->ptzRoi(roi)) {
            job.useRoi = true;
            job.roi = roi;
            job.roiDetectWidth = 256;
        }
        self->m_faceWorker->submit(std::move(job));
    });
}

void ReferenceDockWidget::pollPtzPose(FaceSessionRt &fs)
{
    PtzRuntime *r = ptzByKey(fs.key);
    if (!r) {
        return;
    }
    fs.poseInFlight = true;
    const double t0 = now();
    fs.lastPoseReq = t0;
    QPointer<ReferenceDockWidget> self(this);
    const QString key = fs.key;
    m_client.getPtzStatus(r->cam.ptzServiceUrl, r->cam.profileToken, r->cam.username, r->cam.password,
                          r->cam.clockOffsetSecs, [self, key, t0](bool ok, const PtzStatus &st, const QString &) {
                              if (!self) {
                                  return;
                              }
                              auto it = self->m_faceSessions.find(key);
                              if (it == self->m_faceSessions.end()) {
                                  return;
                              }
                              it->second.poseInFlight = false;
                              if (!ok || !st.valid || !st.position.hasPanTilt) {
                                  return;
                              }
                              const refcam::PtzPose pose{st.position.pan, st.position.tilt, st.position.zoom,
                                                         st.position.hasZoom};
                              // The camera answered somewhere between request and reply.
                              const double t = 0.5 * (t0 + self->now());
                              it->second.session->onPose(t, pose);
                              if (PtzRuntime *r = self->ptzByKey(key)) {
                                  r->pose = pose;
                                  r->hasPose = true;
                              }
                          });
}

void ReferenceDockWidget::sendDrive(FaceSessionRt &fs, const facetrack::DriveCommand &c)
{
    if (c.kind == facetrack::DriveCommand::Kind::None) {
        return;
    }
    PtzRuntime *r = ptzByKey(fs.key);
    if (!r) {
        return;
    }
    const PtzCameraEntry &cam = r->cam;
    switch (c.kind) {
    case facetrack::DriveCommand::Kind::Continuous:
        m_client.continuousMove(cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
                                c.pan, c.tilt, c.zoom, nullptr);
        break;
    case facetrack::DriveCommand::Kind::Absolute:
        m_client.absoluteMove(cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
                              std::clamp(c.target.pan, -1.0, 1.0), std::clamp(c.target.tilt, -1.0, 1.0),
                              std::clamp(c.target.zoom, 0.0, 1.0), c.target.hasZoom, c.speed, nullptr);
        break;
    case facetrack::DriveCommand::Kind::Stop:
        m_client.stopPtz(cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
                         nullptr);
        break;
    case facetrack::DriveCommand::Kind::None:
        break;
    }
}

// ---------------------------------------------------------------------------------------
// PTZ list changes, Program, overlays
// ---------------------------------------------------------------------------------------

void ReferenceDockWidget::refreshFaceSessionsAfterRebuild()
{
    QStringList gone;
    for (auto &kv : m_faceSessions) {
        PtzRuntime *r = ptzByKey(kv.first);
        if (!r || !r->online || !r->hasCal) {
            gone << kv.first;
            continue;
        }
        // The PTZ list was rebuilt: point the session at the new calibration objects.
        kv.second.session->setMapping(&r->map, depthBlend());
        kv.second.session->setFov(r->fov);
    }
    for (const QString &k : gone) {
        stopFaceTracking(k);
    }
}

void ReferenceDockWidget::applyProgramToFaceSessions()
{
    const double t = now();
    for (auto &kv : m_faceSessions) {
        PtzRuntime *r = ptzByKey(kv.first);
        if (!r) {
            continue;
        }
        // Tracking started explicitly on a camera keeps it moving on Program unless the
        // "keep tracking on Program" setting is off; then it holds while live.
        const bool pause = !m_faceSettings.keepTrackingOnProgram && r->onProgram;
        kv.second.session->setPaused(t, pause);
    }
}

QString ReferenceDockWidget::faceStateText(const facetrack::FaceTrackSession &s) const
{
    switch (s.state()) {
    case facetrack::TrackState::Aiming:
        return L("FaceTrack.State.Aiming");
    case facetrack::TrackState::Acquiring:
        return L("FaceTrack.State.Acquiring");
    case facetrack::TrackState::Tracking:
        return L("FaceTrack.State.Tracking");
    case facetrack::TrackState::Searching:
        return L("FaceTrack.State.Searching");
    case facetrack::TrackState::Lost:
        return L("FaceTrack.State.Lost");
    case facetrack::TrackState::Paused:
        return L("FaceTrack.State.Paused");
    case facetrack::TrackState::Idle:
        break;
    }
    return QString();
}

ReferenceDockWidget::FaceSessionRt *ReferenceDockWidget::displayedFaceSession()
{
    const int sel = selectedPtzIndex();
    if (sel >= 0) {
        auto it = m_faceSessions.find(m_ptzs.at(sel).link.cameraKey);
        if (it != m_faceSessions.end()) {
            m_displayedPtzKey = it->first;
            return &it->second;
        }
    }
    auto it = m_faceSessions.find(m_displayedPtzKey);
    if (it != m_faceSessions.end()) {
        return &it->second;
    }
    if (!m_faceSessions.empty()) {
        m_displayedPtzKey = m_faceSessions.begin()->first;
        return &m_faceSessions.begin()->second;
    }
    return nullptr;
}

void ReferenceDockWidget::refreshFaceOverlay()
{
    QVector<ReferenceViewWidget::FaceOverlay> refOverlays;
    const QColor neutral(226, 232, 240);
    bool searching = false;
    for (const auto &kv : m_faceSessions) {
        searching = searching || kv.second.session->state() == facetrack::TrackState::Searching;
    }
    // Every detected face (thin) while selecting or searching.
    if (m_holdActive || m_startPending || searching) {
        for (int i = 0; i < static_cast<int>(m_refFaces.size()); ++i) {
            if (i == m_holdFaceIdx && (m_holdActive || m_startPending)) {
                continue;
            }
            ReferenceViewWidget::FaceOverlay f;
            f.det = m_refFaces[static_cast<size_t>(i)].det;
            f.color = neutral;
            refOverlays.push_back(f);
        }
    }
    if ((m_holdActive || m_startPending) && m_holdFaceIdx >= 0 && m_holdFaceIdx < static_cast<int>(m_refFaces.size())) {
        ReferenceViewWidget::FaceOverlay f;
        f.det = m_refFaces[static_cast<size_t>(m_holdFaceIdx)].det;
        const int sel = selectedPtzIndex();
        f.color = QColor(sel >= 0 && !m_ptzs.at(sel).link.color.isEmpty() ? m_ptzs.at(sel).link.color
                                                                          : QStringLiteral("#facc15"));
        f.label = L("FaceTrack.ReleaseToTrack");
        f.emphasized = true;
        refOverlays.push_back(f);
    }
    for (const auto &kv : m_faceSessions) {
        const facetrack::FaceTrackSession &s = *kv.second.session;
        facetrack::FaceDetection det;
        if (s.active() && s.targetReferenceFace(det)) {
            ReferenceViewWidget::FaceOverlay f;
            f.det = det;
            f.color = QColor(kv.second.color.isEmpty() ? QStringLiteral("#22d3ee") : kv.second.color);
            f.label = QStringLiteral("%1: %2").arg(kv.second.name, faceStateText(s));
            f.emphasized = true;
            refOverlays.push_back(f);
        }
    }
    m_view->setFaces(refOverlays);

    // Badge on the reference view: state of the selected PTZ's tracking.
    FaceSessionRt *shown = displayedFaceSession();
    if (shown) {
        m_view->setBadge(QStringLiteral("%1: %2").arg(shown->name, faceStateText(*shown->session)),
                         stateColor(shown->session->state()));
    } else {
        m_view->setBadge(QString(), QColor());
    }

    // PTZ view (frames of the displayed tracking PTZ).
    const bool showPtz = m_faceSettings.showPtzView && shown;
    if (m_ptzView->isVisible() != showPtz) {
        m_ptzView->setVisible(showPtz);
    }
    if (!shown) {
        return;
    }
    const facetrack::FaceTrackSession &s = *shown->session;
    QVector<ReferenceViewWidget::FaceOverlay> ptzOverlays;
    for (const facetrack::FaceDetection &d : s.otherPtzFaces()) {
        ReferenceViewWidget::FaceOverlay f;
        f.det = d;
        f.color = neutral;
        ptzOverlays.push_back(f);
    }
    facetrack::FaceDetection det;
    if (s.targetPtzFace(det)) {
        ReferenceViewWidget::FaceOverlay f;
        f.det = det;
        f.color = stateColor(s.state());
        f.label = s.lastIdentitySimilarity() > -1.0
                      ? QStringLiteral("%1 (%2)").arg(faceStateText(s)).arg(s.lastIdentitySimilarity(), 0, 'f', 2)
                      : faceStateText(s);
        f.emphasized = true;
        ptzOverlays.push_back(f);
    }
    m_ptzView->setFaces(ptzOverlays);
    facetrack::Box fb;
    const bool hasFraming = s.framingBoxPtz(fb);
    m_ptzView->setFramingBox(fb, QColor(255, 255, 255, 160), hasFraming);
    m_ptzView->setBadge(QStringLiteral("%1: %2").arg(shown->name, faceStateText(s)), stateColor(s.state()));
    if (!s.message().empty() && (s.state() == facetrack::TrackState::Searching ||
                                 s.state() == facetrack::TrackState::Lost)) {
        m_ptzView->setPlaceholderText(QString::fromStdString(s.message()));
    }
}

void ReferenceDockWidget::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape && !m_faceSessions.empty()) {
        stopAllFaceTracking();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace netdev
