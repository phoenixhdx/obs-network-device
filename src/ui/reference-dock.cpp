#include "reference-dock.hpp"

#include "core/kandao-panorama-hub.hpp"

#include "core/device-registry.hpp"
#include "core/obs-frame-capture.hpp"
#include "refcam/ptz-selection.hpp"
#include "ui/refcam-text.hpp"
#include "ui/reference-calibration-wizard.hpp"
#include "ui/reference-setup-dialog.hpp"
#include "ui/reference-view-widget.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QVBoxLayout>

#include <algorithm>

namespace netdev {

namespace {

bool sameCamera(const PtzCameraEntry &c, const ReferencePtzLink &l)
{
    return c.cameraKey == l.cameraKey || (!l.fallbackHostKey.isEmpty() && c.fallbackHostKey == l.fallbackHostKey);
}

} // namespace

ReferenceDockWidget::ReferenceDockWidget(const QString &referenceDir, const QString &camerasDir, QWidget *parent)
    : QWidget(parent), m_store(referenceDir, camerasDir)
{
    setupUi();
    m_clock.start();
    loadFaceSettings();
    createFaceWorker();
    connect(&m_faceTimer, &QTimer::timeout, this, &ReferenceDockWidget::onFaceTimer);
    connect(&m_frameTimer, &QTimer::timeout, this, &ReferenceDockWidget::pollFrame);
    connect(&m_poseTimer, &QTimer::timeout, this, &ReferenceDockWidget::pollPoses);
    connect(&m_liveTimer, &QTimer::timeout, this, &ReferenceDockWidget::updateLive);
    connect(&DeviceRegistry::instance(), &DeviceRegistry::cameraListChanged, this, [this]() {
        rebuildPtzs();
    });
    reloadReferences();
}

ReferenceDockWidget::~ReferenceDockWidget()
{
    KandaoPanoramaHub::instance().setFollowSpeakerActive(false); // the console's zones are free again
    m_faceTimer.stop();
    m_faceWorker.reset(); // joins the analysis thread before anything else goes away
    stopTimers();
    // The wizard uses this dock's ONVIF client and store: destroy it now, not later.
    delete m_wizard.data();
}

void ReferenceDockWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(5);

    auto *top = new QHBoxLayout();
    m_refCombo = new QComboBox(this);
    m_setupBtn = new QPushButton(L("RefCam.Dock.Setup"), this);
    m_calibrateBtn = new QPushButton(L("RefCam.Dock.Calibrate"), this);
    top->addWidget(m_refCombo, 1);
    top->addWidget(m_setupBtn);
    top->addWidget(m_calibrateBtn);
    root->addLayout(top);

    m_ptzBar = new QWidget(this);
    m_ptzBarLayout = new QHBoxLayout(m_ptzBar);
    m_ptzBarLayout->setContentsMargins(0, 0, 0, 0);
    m_ptzBarLayout->setSpacing(4);
    m_ptzGroup = new QButtonGroup(this);
    m_ptzGroup->setExclusive(true);
    root->addWidget(m_ptzBar);

    auto *opts = new QHBoxLayout();
    m_avoidProgramCheck = new QCheckBox(L("RefCam.Dock.AvoidProgram"), this);
    m_avoidProgramCheck->setToolTip(L("RefCam.Dock.AvoidProgramTip"));
    opts->addWidget(m_avoidProgramCheck);
    opts->addStretch(1);
    m_depthRow = new QWidget(this);
    auto *depthLayout = new QHBoxLayout(m_depthRow);
    depthLayout->setContentsMargins(0, 0, 0, 0);
    m_depthSlider = new QSlider(Qt::Horizontal, m_depthRow);
    m_depthSlider->setRange(0, 100);
    m_depthSlider->setMaximumWidth(140);
    m_depthSlider->setToolTip(L("RefCam.Dock.DepthTip"));
    depthLayout->addWidget(new QLabel(L("RefCam.Dock.DepthFar"), m_depthRow));
    depthLayout->addWidget(m_depthSlider);
    depthLayout->addWidget(new QLabel(L("RefCam.Dock.DepthNear"), m_depthRow));
    opts->addWidget(m_depthRow);
    root->addLayout(opts);

    setupFaceUi(root);

    m_view = new ReferenceViewWidget(this);
    m_view->setPlaceholderText(L("RefCam.Dock.Empty"));
    m_view->setHoldEnabled(true);
    m_view->setToolTip(L("FaceTrack.HoldHint"));
    root->addWidget(m_view, 3);

    // PTZ image of the tracking camera, with the tracked face (plugin view only).
    m_ptzView = new ReferenceViewWidget(this);
    m_ptzView->setBoxSelectionEnabled(false);
    m_ptzView->setPlaceholderText(L("FaceTrack.PtzViewWaiting"));
    m_ptzView->setMinimumHeight(100);
    m_ptzView->setVisible(false);
    root->addWidget(m_ptzView, 2);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    root->addWidget(m_status);

    connect(m_refCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onReferenceChanged();
    });
    connect(m_setupBtn, &QPushButton::clicked, this, &ReferenceDockWidget::onSetup);
    connect(m_calibrateBtn, &QPushButton::clicked, this, &ReferenceDockWidget::onCalibrate);
    connect(m_avoidProgramCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (ReferenceCameraConfig *r = currentRef()) {
            r->avoidProgram = on;
            persist();
        }
    });
    connect(m_depthSlider, &QSlider::valueChanged, this, [this](int v) {
        if (ReferenceCameraConfig *r = currentRef()) {
            r->depthBlend = v / 100.0;
            refreshOverlay();
        }
    });
    connect(m_depthSlider, &QSlider::sliderReleased, this, &ReferenceDockWidget::persist);
    connect(m_ptzGroup, &QButtonGroup::idClicked, this, [this](int id) { selectPtzIndex(id); });
    connect(m_view, &ReferenceViewWidget::clicked, this, &ReferenceDockWidget::onViewClicked);
    connect(m_view, &ReferenceViewWidget::boxSelected, this, &ReferenceDockWidget::onViewBox);
    connect(m_view, &ReferenceViewWidget::holdStarted, this, &ReferenceDockWidget::onHoldStarted);
    connect(m_view, &ReferenceViewWidget::holdMoved, this, &ReferenceDockWidget::onHoldMoved);
    connect(m_view, &ReferenceViewWidget::holdReleased, this, &ReferenceDockWidget::onHoldReleased);
    connect(m_view, &ReferenceViewWidget::holdCancelled, this, &ReferenceDockWidget::onHoldCancelled);
    connect(m_view, &ReferenceViewWidget::escapePressed, this, &ReferenceDockWidget::stopAllFaceTracking);
    connect(m_ptzView, &ReferenceViewWidget::escapePressed, this, &ReferenceDockWidget::stopAllFaceTracking);
}

ReferenceCameraConfig *ReferenceDockWidget::currentRef()
{
    return (m_refIndex >= 0 && m_refIndex < m_refs.size()) ? &m_refs[m_refIndex] : nullptr;
}

void ReferenceDockWidget::persist()
{
    m_store.saveReferences(m_refs);
}

void ReferenceDockWidget::reloadReferences(const QString &keepId)
{
    const QString prevId = keepId.isEmpty() ? (currentRef() ? currentRef()->id : QString()) : keepId;
    m_refs = m_store.loadReferences();
    m_refCombo->blockSignals(true);
    m_refCombo->clear();
    int idx = m_refs.isEmpty() ? -1 : 0;
    for (int i = 0; i < m_refs.size(); ++i) {
        m_refCombo->addItem(m_refs.at(i).name, m_refs.at(i).id);
        if (m_refs.at(i).id == prevId) {
            idx = i;
        }
    }
    m_refCombo->setCurrentIndex(idx);
    m_refCombo->blockSignals(false);
    onReferenceChanged();
}

void ReferenceDockWidget::onReferenceChanged()
{
    m_refIndex = m_refCombo->currentIndex();
    ReferenceCameraConfig *r = currentRef();
    m_refUuid = r ? resolveObsSourceUuid(r->sourceUuid, r->sourceName) : QString();
    if (r && !m_refUuid.isEmpty() && m_refUuid != r->sourceUuid) {
        r->sourceUuid = m_refUuid; // the scene collection was re-created: keep the new UUID
        persist();
    }
    m_view->setImage(QImage());
    if (!r) {
        m_view->setPlaceholderText(L("RefCam.Dock.Empty"));
    } else if (m_refUuid.isEmpty()) {
        m_view->setPlaceholderText(L("RefCam.Dock.SourceMissing").arg(r->sourceName));
    } else {
        m_view->setPlaceholderText(L("RefCam.Dock.WaitingFrames"));
    }
    m_avoidProgramCheck->blockSignals(true);
    m_avoidProgramCheck->setChecked(r && r->avoidProgram);
    m_avoidProgramCheck->blockSignals(false);
    m_depthSlider->blockSignals(true);
    m_depthSlider->setValue(r ? static_cast<int>(r->depthBlend * 100.0) : 0);
    m_depthSlider->blockSignals(false);
    if (isVisible()) {
        m_showing.set(m_refUuid);
    }
    rebuildPtzs();
    m_speaker = facetrack::SpeakerSelector(); // seats and DOA offset belong to the previous image
    updateFollowSpeaker(); // only with a Kandao panorama as the reference
}

void ReferenceDockWidget::loadPtzData(PtzRuntime &r)
{
    const ReferenceCameraConfig *ref = currentRef();
    r.hasCal = false;
    r.map = refcam::RefPtzMapping();
    r.fov = refcam::FovModel();
    m_store.loadFovModel(r.link.cameraKey, r.link.fallbackHostKey, r.fov);
    if (ref && m_store.loadCalibration(ref->id, r.link.cameraKey, r.link.fallbackHostKey, r.cal)) {
        r.hasCal = r.map.fit(r.cal, r.fov.isValid() ? &r.fov : nullptr);
    }
}

void ReferenceDockWidget::rebuildPtzs()
{
    m_ptzs.clear();
    const ReferenceCameraConfig *ref = currentRef();
    if (ref) {
        const QVector<PtzCameraEntry> cams = DeviceRegistry::instance().cameras();
        for (const ReferencePtzLink &l : ref->ptzs) {
            PtzRuntime r;
            r.link = l;
            for (const PtzCameraEntry &c : cams) {
                if (sameCamera(c, l)) {
                    r.online = true;
                    r.cam = c;
                    break;
                }
            }
            loadPtzData(r);
            m_ptzs.push_back(r);
        }
    }
    rebuildButtons();
    updateDepthControls();
    refreshOverlay();
    refreshFaceSessionsAfterRebuild();
}

void ReferenceDockWidget::rebuildButtons()
{
    for (QAbstractButton *b : m_ptzGroup->buttons()) {
        m_ptzGroup->removeButton(b);
        b->deleteLater();
    }
    const ReferenceCameraConfig *ref = currentRef();
    for (int i = 0; i < m_ptzs.size(); ++i) {
        auto *b = new QPushButton(m_ptzBar);
        b->setCheckable(true);
        b->setMinimumHeight(26);
        m_ptzGroup->addButton(b, i);
        m_ptzBarLayout->addWidget(b);
        if (ref && i == ref->selectedPtz) {
            b->setChecked(true);
        }
    }
    m_ptzBar->setVisible(!m_ptzs.isEmpty());
    m_calibrateBtn->setEnabled(!m_ptzs.isEmpty());
    updateButtonTexts();
}

void ReferenceDockWidget::updateButtonTexts()
{
    const ReferenceCameraConfig *ref = currentRef();
    for (int i = 0; i < m_ptzs.size(); ++i) {
        auto *b = m_ptzGroup->button(i);
        if (!b) {
            continue;
        }
        const PtzRuntime &r = m_ptzs.at(i);
        QString text = QStringLiteral("%1  %2").arg(i + 1).arg(r.link.displayName);
        if (!r.online) {
            text += QStringLiteral(" (%1)").arg(L("RefCam.Offline"));
        } else if (!r.hasCal) {
            text += QStringLiteral(" (%1)").arg(L("RefCam.Dock.NotCalibrated"));
        }
        if (r.onProgram) {
            text += QStringLiteral("  ● LIVE");
        }
        b->setText(text);
        const bool sel = ref && ref->selectedPtz == i;
        b->setStyleSheet(QStringLiteral("QPushButton { border: 2px solid %1; border-radius: 4px; padding: 2px 8px; %2 }")
                             .arg(r.link.color.isEmpty() ? QStringLiteral("#22d3ee") : r.link.color,
                                  sel ? QStringLiteral("font-weight: bold;") : QString()));
    }
}

void ReferenceDockWidget::updateDepthControls()
{
    const ReferenceCameraConfig *ref = currentRef();
    bool two = false;
    if (ref && ref->selectedPtz >= 0 && ref->selectedPtz < m_ptzs.size()) {
        two = m_ptzs.at(ref->selectedPtz).map.hasTwoLayers();
    }
    m_depthRow->setVisible(two);
}

double ReferenceDockWidget::depthBlend() const
{
    return m_depthSlider->value() / 100.0;
}

void ReferenceDockWidget::selectPtzIndex(int index)
{
    ReferenceCameraConfig *ref = currentRef();
    if (!ref || index < 0 || index >= m_ptzs.size()) {
        return;
    }
    ref->selectedPtz = index;
    if (auto *b = m_ptzGroup->button(index)) {
        b->setChecked(true);
    }
    persist();
    updateButtonTexts();
    updateDepthControls();
    refreshOverlay();
    m_status->setText(L("RefCam.Dock.Selected").arg(index + 1).arg(m_ptzs.at(index).link.displayName));
}

void ReferenceDockWidget::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    m_showing.set(m_refUuid);
    startTimers();
}

void ReferenceDockWidget::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    stopTimers();
    m_showing.clear();
}

void ReferenceDockWidget::startTimers()
{
    m_frameTimer.start(100);
    m_poseTimer.start(700);
    m_liveTimer.start(500);
}

void ReferenceDockWidget::stopTimers()
{
    m_frameTimer.stop();
    m_poseTimer.stop();
    m_liveTimer.stop();
}

void ReferenceDockWidget::pollFrame()
{
    if (m_frameInFlight || m_refUuid.isEmpty()) {
        return;
    }
    m_frameInFlight = true;
    QPointer<ReferenceDockWidget> self(this);
    const QString uuid = m_refUuid;
    captureObsSourceFrameAsync(uuid, this, [self, uuid](const QImage &img) {
        if (!self) {
            return;
        }
        self->m_frameInFlight = false;
        if (!img.isNull() && uuid == self->m_refUuid) {
            self->m_view->setImage(img);
            self->onReferenceImageForFaces(img);
        }
    });
}

void ReferenceDockWidget::pollPoses()
{
    for (int i = 0; i < m_ptzs.size(); ++i) {
        PtzRuntime &r = m_ptzs[i];
        if (!r.online || r.poseInFlight) {
            continue;
        }
        r.poseInFlight = true;
        QPointer<ReferenceDockWidget> self(this);
        const QString key = r.link.cameraKey;
        m_client.getPtzStatus(r.cam.ptzServiceUrl, r.cam.profileToken, r.cam.username, r.cam.password,
                              r.cam.clockOffsetSecs, [self, key](bool ok, const PtzStatus &st, const QString &) {
                                  if (!self) {
                                      return;
                                  }
                                  for (PtzRuntime &x : self->m_ptzs) {
                                      if (x.link.cameraKey != key) {
                                          continue;
                                      }
                                      x.poseInFlight = false;
                                      if (ok && st.valid && st.position.hasPanTilt) {
                                          x.pose = refcam::PtzPose{st.position.pan, st.position.tilt, st.position.zoom,
                                                                   st.position.hasZoom};
                                          x.hasPose = true;
                                      }
                                  }
                                  self->refreshOverlay();
                              });
    }
}

void ReferenceDockWidget::updateLive()
{
    collectLiveSourceUuids(m_program, m_preview);
    bool changed = false;
    for (PtzRuntime &r : m_ptzs) {
        QStringList ids = r.link.extraSourceUuids;
        if (!r.cam.sourceUuid.isEmpty()) {
            ids << r.cam.sourceUuid;
        }
        bool prog = false, prev = false;
        for (const QString &id : ids) {
            prog = prog || m_program.contains(id);
            prev = prev || m_preview.contains(id);
        }
        changed = changed || prog != r.onProgram || prev != r.onPreview;
        r.onProgram = prog;
        r.onPreview = prev;
    }
    if (changed) {
        updateButtonTexts();
        refreshOverlay();
        applyProgramToFaceSessions();
    }
}

void ReferenceDockWidget::refreshOverlay()
{
    const ReferenceCameraConfig *ref = currentRef();
    QVector<ReferenceViewWidget::Aim> aims;
    QVector<ReferenceViewWidget::Marker> markers;
    for (int i = 0; i < m_ptzs.size(); ++i) {
        const PtzRuntime &r = m_ptzs.at(i);
        if (!r.hasPose || !r.hasCal) {
            continue;
        }
        const QColor color(r.link.color.isEmpty() ? QStringLiteral("#22d3ee") : r.link.color);
        const QString label = QStringLiteral("%1 %2").arg(i + 1).arg(r.link.displayName);
        if (r.fov.isValid()) {
            ReferenceViewWidget::Aim a;
            for (const refcam::Vec2 &q : r.map.aimPolygon(r.pose, r.fov, depthBlend(), 6)) {
                a.outline << QPointF(q.x, q.y);
            }
            a.color = color;
            a.label = label;
            a.selected = ref && ref->selectedPtz == i;
            a.onProgram = r.onProgram;
            aims.push_back(a);
        } else {
            double u, v;
            if (r.map.ptzToRef(r.pose.pan, r.pose.tilt, depthBlend(), u, v)) {
                markers.push_back(ReferenceViewWidget::Marker{refcam::Vec2{u, v}, color, label, true, false, refcam::Vec2{}});
            }
        }
    }
    m_view->setAims(aims);
    m_view->setMarkers(markers);
}

int ReferenceDockWidget::choosePtz(Qt::KeyboardModifiers mods, bool &switched)
{
    switched = false;
    const ReferenceCameraConfig *ref = currentRef();
    if (!ref) {
        return -1;
    }
    refcam::SelectionInput in;
    for (const PtzRuntime &r : m_ptzs) {
        refcam::PtzCandidate c;
        c.key = r.link.cameraKey.toStdString();
        if (!r.cam.sourceUuid.isEmpty()) {
            c.sourceIds.push_back(r.cam.sourceUuid.toStdString());
        }
        for (const QString &s : r.link.extraSourceUuids) {
            c.sourceIds.push_back(s.toStdString());
        }
        c.calibrated = r.hasCal;
        c.online = r.online;
        in.ptzs.push_back(c);
    }
    in.selected = ref->selectedPtz;
    in.avoidProgram = ref->avoidProgram;
    in.force = mods.testFlag(Qt::ShiftModifier);
    for (const QString &s : m_program) {
        in.programSources.insert(s.toStdString());
    }
    for (const QString &s : m_preview) {
        in.previewSources.insert(s.toStdString());
    }
    const refcam::SelectionResult res = refcam::choosePtzForClick(in);
    switched = res.switched;
    switch (res.warning) {
    case refcam::SelectionWarning::NoPtz:
        m_status->setText(L("RefCam.Dock.NoPtz"));
        break;
    case refcam::SelectionWarning::NotCalibrated:
        m_status->setText(L("RefCam.Dock.NeedCalibration"));
        break;
    case refcam::SelectionWarning::AllOnProgram:
        m_status->setText(QStringLiteral("<span style='color:#f87171'>%1</span>").arg(L("RefCam.Dock.AllOnProgram")));
        break;
    case refcam::SelectionWarning::SwitchedFromProgram:
        if (res.index >= 0) {
            m_status->setText(L("RefCam.Dock.Switched")
                                  .arg(m_ptzs.at(in.selected).link.displayName, m_ptzs.at(res.index).link.displayName));
        }
        break;
    case refcam::SelectionWarning::None:
        break;
    }
    return res.index;
}

void ReferenceDockWidget::onViewClicked(double u, double v, Qt::KeyboardModifiers mods)
{
    // A click elsewhere stops the face tracking of the selected PTZ (the camera stays where
    // it is; click again to aim it).
    const int sel = selectedPtzIndex();
    if (sel >= 0 && stopFaceTracking(m_ptzs.at(sel).link.cameraKey)) {
        return;
    }
    bool switched = false;
    const int idx = choosePtz(mods, switched);
    if (idx < 0) {
        return;
    }
    double pan = 0.0, tilt = 0.0;
    aimPointAt(idx, u, v, switched, pan, tilt);
}

bool ReferenceDockWidget::aimPointAt(int idx, double u, double v, bool switched, double &pan, double &tilt)
{
    PtzRuntime &r = m_ptzs[idx];
    if (!r.map.refToPtz(u, v, depthBlend(), pan, tilt)) {
        return false;
    }
    pan = std::clamp(pan, -1.0, 1.0);
    tilt = std::clamp(tilt, -1.0, 1.0);
    m_view->setTargetMarker(refcam::Vec2{u, v}, true);
    QPointer<ReferenceDockWidget> self(this);
    const QString name = r.link.displayName;
    m_client.absoluteMove(r.cam.ptzServiceUrl, r.cam.profileToken, r.cam.username, r.cam.password,
                          r.cam.clockOffsetSecs, pan, tilt, 0.0, false, 1.0,
                          [self, name, pan, tilt, switched](bool ok, const QString &err) {
                              if (!self) {
                                  return;
                              }
                              if (!ok) {
                                  self->m_status->setText(L("RefCam.Dock.MoveFailed").arg(name, err));
                              } else if (!switched) {
                                  self->m_status->setText(QStringLiteral("%1 → P %2  T %3")
                                                              .arg(name)
                                                              .arg(pan, 0, 'f', 3)
                                                              .arg(tilt, 0, 'f', 3));
                              }
                          });
    return true;
}

void ReferenceDockWidget::onViewBox(double u0, double v0, double u1, double v1, Qt::KeyboardModifiers mods)
{
    const int sel = selectedPtzIndex();
    if (sel >= 0) {
        stopFaceTracking(m_ptzs.at(sel).link.cameraKey); // a manual framing replaces the tracking
    }
    bool switched = false;
    const int idx = choosePtz(mods, switched);
    if (idx < 0) {
        return;
    }
    refcam::PtzPose out;
    bool zoomValid = false;
    aimBoxAt(idx, u0, v0, u1, v1, switched, out, zoomValid);
}

bool ReferenceDockWidget::aimBoxAt(int idx, double u0, double v0, double u1, double v1, bool switched,
                                   refcam::PtzPose &out, bool &zoomValid)
{
    PtzRuntime &r = m_ptzs[idx];
    zoomValid = false;
    if (!r.map.boxToPtz(refcam::Vec2{u0, v0}, refcam::Vec2{u1, v1}, r.fov.isValid() ? &r.fov : nullptr, depthBlend(),
                        r.hasPose ? r.pose.zoom : 0.0, 0.0, 1.0, out, zoomValid)) {
        return false;
    }
    m_view->setTargetBox(refcam::Vec2{u0, v0}, refcam::Vec2{u1, v1}, true);
    if (!zoomValid) {
        m_status->setText(L("RefCam.Dock.NoFovForZoom"));
    }
    QPointer<ReferenceDockWidget> self(this);
    const QString name = r.link.displayName;
    m_client.absoluteMove(r.cam.ptzServiceUrl, r.cam.profileToken, r.cam.username, r.cam.password,
                          r.cam.clockOffsetSecs, std::clamp(out.pan, -1.0, 1.0), std::clamp(out.tilt, -1.0, 1.0),
                          out.zoom, zoomValid, 1.0, [self, name, out, switched](bool ok, const QString &err) {
                              if (!self || (ok && switched)) {
                                  return;
                              }
                              self->m_status->setText(ok ? QStringLiteral("%1 → P %2  T %3  Z %4")
                                                               .arg(name)
                                                               .arg(out.pan, 0, 'f', 3)
                                                               .arg(out.tilt, 0, 'f', 3)
                                                               .arg(out.zoom, 0, 'f', 2)
                                                         : L("RefCam.Dock.MoveFailed").arg(name, err));
                          });
    return true;
}

void ReferenceDockWidget::onSetup()
{
    ReferenceSetupDialog dlg(m_refs, std::max(0, m_refIndex), this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    const QVector<ReferenceCameraConfig> refs = dlg.references();
    m_store.saveReferences(refs);
    const int idx = dlg.currentIndex();
    reloadReferences((idx >= 0 && idx < refs.size()) ? refs.at(idx).id : QString());
}

void ReferenceDockWidget::onCalibrate()
{
    const ReferenceCameraConfig *ref = currentRef();
    if (!ref || ref->selectedPtz < 0 || ref->selectedPtz >= m_ptzs.size()) {
        return;
    }
    const PtzRuntime &r = m_ptzs.at(ref->selectedPtz);
    if (!r.online) {
        m_status->setText(L("RefCam.Dock.PtzOffline").arg(r.link.displayName));
        return;
    }
    if (m_refUuid.isEmpty()) {
        m_status->setText(L("RefCam.Dock.SourceMissing").arg(ref->sourceName));
        return;
    }
    if (m_wizard) {
        m_wizard->raise();
        m_wizard->activateWindow();
        return;
    }
    auto *wiz = new ReferenceCalibrationWizard(&m_client, &m_store, *ref, r.link, r.cam, window());
    m_wizard = wiz;
    connect(wiz, &ReferenceCalibrationWizard::calibrationChanged, this, [this](const QString &, const QString &key) {
        for (PtzRuntime &x : m_ptzs) {
            if (x.link.cameraKey == key) {
                loadPtzData(x);
            }
        }
        updateButtonTexts();
        updateDepthControls();
        refreshOverlay();
    });
    connect(wiz, &ReferenceCalibrationWizard::fovChanged, this, [this](const QString &key) {
        for (PtzRuntime &x : m_ptzs) {
            if (x.link.cameraKey == key) {
                loadPtzData(x);
            }
        }
        refreshOverlay();
    });
    wiz->show();
}

} // namespace netdev
