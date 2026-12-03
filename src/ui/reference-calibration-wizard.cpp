#include "reference-calibration-wizard.hpp"

#include "core/obs-frame-capture.hpp"
#include "onvif/onvif-client.hpp"
#include "refcam/ptz-process-runner.hpp"
#include "refcam/qimage-gray.hpp"
#include "ui/refcam-text.hpp"
#include "ui/reference-view-widget.hpp"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace netdev {

using refcam::CalPoint;
using refcam::PtzPose;
using refcam::Vec2;

namespace {

QString pct(double v)
{
    return QStringLiteral("%1%").arg(v * 100.0, 0, 'f', 1);
}

} // namespace

ReferenceCalibrationWizard::ReferenceCalibrationWizard(OnvifClient *client, ReferenceStore *store,
                                                       const ReferenceCameraConfig &ref,
                                                       const ReferencePtzLink &link, const PtzCameraEntry &cam,
                                                       QWidget *parent)
    : QDialog(parent), m_client(client), m_store(store), m_ref(ref), m_link(link), m_cam(cam)
{
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(L("RefCam.Wizard.Title").arg(link.displayName, ref.name));
    resize(1180, 820);

    m_refUuid = resolveObsSourceUuid(ref.sourceUuid, ref.sourceName);
    m_refShowing.set(m_refUuid);

    if (!m_store->loadCalibration(ref.id, link.cameraKey, link.fallbackHostKey, m_cal)) {
        m_cal = refcam::PairCalibration();
    }
    m_cal.referenceId = ref.id.toStdString();
    m_cal.ptzKey = link.cameraKey.toStdString();
    m_cal.referenceName = ref.name.toStdString();
    m_cal.ptzName = link.displayName.toStdString();
    m_store->loadFovModel(link.cameraKey, link.fallbackHostKey, m_fov);

    setupUi();
    refit();
    refreshTable();
    refreshOverlays();

    connect(&m_refTimer, &QTimer::timeout, this, &ReferenceCalibrationWizard::pollReferenceFrame);
    connect(&m_ptzTimer, &QTimer::timeout, this, &ReferenceCalibrationWizard::pollPtzFrame);
    m_refTimer.start(120);
    m_ptzTimer.start(450);

    // IR-cut filter capability of the PTZ
    m_irCheck->setEnabled(false);
    m_irLabel->setText(L("RefCam.Wizard.IrProbing"));
    QPointer<ReferenceCalibrationWizard> self(this);
    m_client->probeIrCutFilter(m_cam.deviceServiceUrl, m_cam.username, m_cam.password, m_cam.clockOffsetSecs,
                               [self](bool ok, const IrCutInfo &info, const QString &) {
                                   if (!self) {
                                       return;
                                   }
                                   self->m_ir = info;
                                   if (ok && info.supported()) {
                                       self->m_irCheck->setEnabled(true);
                                       self->m_irLabel->setText(
                                           L("RefCam.Wizard.IrSupported")
                                               .arg(info.currentMode.isEmpty() ? QStringLiteral("?") : info.currentMode));
                                   } else {
                                       self->m_irLabel->setText(L("RefCam.Wizard.IrUnsupported"));
                                   }
                               });
}

ReferenceCalibrationWizard::~ReferenceCalibrationWizard()
{
    m_refTimer.stop();
    m_ptzTimer.stop();
    if (m_runner) {
        m_runner->cancel();
    }
    restoreIrCut();
}

void ReferenceCalibrationWizard::setupUi()
{
    auto *root = new QVBoxLayout(this);

    auto *intro = new QLabel(L("RefCam.Wizard.Intro"), this);
    intro->setWordWrap(true);
    intro->setTextFormat(Qt::RichText);
    root->addWidget(intro);

    // --- Views
    auto *split = new QSplitter(Qt::Horizontal, this);
    auto *refBox = new QGroupBox(L("RefCam.Wizard.RefView"), split);
    auto *refLayout = new QVBoxLayout(refBox);
    m_refView = new ReferenceViewWidget(refBox);
    m_refView->setBoxSelectionEnabled(false);
    m_refView->setPlaceholderText(L("RefCam.Wizard.NoRefFrame"));
    m_refDetectLabel = new QLabel(refBox);
    m_refDetectLabel->setWordWrap(true);
    refLayout->addWidget(m_refView, 1);
    refLayout->addWidget(m_refDetectLabel);

    auto *ptzBox = new QGroupBox(L("RefCam.Wizard.PtzView"), split);
    auto *ptzLayout = new QVBoxLayout(ptzBox);
    m_ptzView = new ReferenceViewWidget(ptzBox);
    m_ptzView->setBoxSelectionEnabled(false);
    m_ptzView->setCenterCross(true);
    m_ptzView->setPlaceholderText(L("RefCam.Wizard.NoPtzFrame"));
    m_ptzDetectLabel = new QLabel(ptzBox);
    m_ptzDetectLabel->setWordWrap(true);
    auto *jogRow = new QHBoxLayout();
    const auto jogBtn = [this, ptzBox](const QString &t, double dx, double dy) {
        auto *b = new QPushButton(t, ptzBox);
        b->setMaximumWidth(40);
        connect(b, &QPushButton::clicked, this, [this, dx, dy]() { jog(dx, dy); });
        return b;
    };
    jogRow->addWidget(jogBtn(QStringLiteral("◀"), -0.05, 0.0));
    jogRow->addWidget(jogBtn(QStringLiteral("▲"), 0.0, -0.05));
    jogRow->addWidget(jogBtn(QStringLiteral("▼"), 0.0, 0.05));
    jogRow->addWidget(jogBtn(QStringLiteral("▶"), 0.05, 0.0));
    jogRow->addWidget(jogBtn(QStringLiteral("‹"), -0.01, 0.0));
    jogRow->addWidget(jogBtn(QStringLiteral("˄"), 0.0, -0.01));
    jogRow->addWidget(jogBtn(QStringLiteral("˅"), 0.0, 0.01));
    jogRow->addWidget(jogBtn(QStringLiteral("›"), 0.01, 0.0));
    auto *zoomOut = new QPushButton(QStringLiteral("Z−"), ptzBox);
    auto *zoomIn = new QPushButton(QStringLiteral("Z+"), ptzBox);
    zoomOut->setMaximumWidth(40);
    zoomIn->setMaximumWidth(40);
    connect(zoomOut, &QPushButton::clicked, this, [this]() { zoomBy(-0.1); });
    connect(zoomIn, &QPushButton::clicked, this, [this]() { zoomBy(0.1); });
    jogRow->addWidget(zoomOut);
    jogRow->addWidget(zoomIn);
    jogRow->addStretch(1);
    ptzLayout->addWidget(m_ptzView, 1);
    ptzLayout->addLayout(jogRow);
    ptzLayout->addWidget(m_ptzDetectLabel);
    split->addWidget(refBox);
    split->addWidget(ptzBox);
    root->addWidget(split, 3);

    // --- Settings
    auto *settings = new QGridLayout();
    int row = 0;
    m_thresholdSlider = new QSlider(Qt::Horizontal, this);
    m_thresholdSlider->setRange(60, 250);
    m_thresholdSlider->setValue(170);
    m_thresholdLabel = new QLabel(QStringLiteral("170"), this);
    auto *bgBtn = new QPushButton(L("RefCam.Wizard.Background"), this);
    bgBtn->setToolTip(L("RefCam.Wizard.BackgroundTip"));
    auto *bgClear = new QPushButton(L("RefCam.Wizard.BackgroundClear"), this);
    settings->addWidget(new QLabel(L("RefCam.Wizard.Threshold"), this), row, 0);
    settings->addWidget(m_thresholdSlider, row, 1);
    settings->addWidget(m_thresholdLabel, row, 2);
    settings->addWidget(bgBtn, row, 3);
    settings->addWidget(bgClear, row, 4);
    ++row;

    m_layerCombo = new QComboBox(this);
    m_layerCombo->addItem(L("RefCam.Wizard.LayerMain"), 0);
    m_layerCombo->addItem(L("RefCam.Wizard.LayerSecond"), 1);
    m_modelCombo = new QComboBox(this);
    m_modelCombo->addItem(L("RefCam.Wizard.ModelAuto"), static_cast<int>(refcam::ModelKind::Auto));
    m_modelCombo->addItem(QStringLiteral("Affine"), static_cast<int>(refcam::ModelKind::Affine));
    m_modelCombo->addItem(QStringLiteral("Polynomial 2"), static_cast<int>(refcam::ModelKind::Poly2));
    m_modelCombo->addItem(QStringLiteral("Polynomial 3"), static_cast<int>(refcam::ModelKind::Poly3));
    m_modelCombo->addItem(QStringLiteral("Thin-plate spline"), static_cast<int>(refcam::ModelKind::ThinPlate));
    m_modelCombo->setCurrentIndex(std::max(0, m_modelCombo->findData(static_cast<int>(m_cal.kind))));
    settings->addWidget(new QLabel(L("RefCam.Wizard.Layer"), this), row, 0);
    settings->addWidget(m_layerCombo, row, 1);
    settings->addWidget(new QLabel(L("RefCam.Wizard.Model"), this), row, 3);
    settings->addWidget(m_modelCombo, row, 4);
    ++row;

    m_servoZoomCombo = new QComboBox(this);
    m_servoZoomCombo->addItem(L("RefCam.Wizard.ServoWide"), 0);
    m_servoZoomCombo->addItem(L("RefCam.Wizard.ServoCurrent"), 1);
    m_refineCheck = new QCheckBox(L("RefCam.Wizard.Refine"), this);
    m_refineCheck->setToolTip(L("RefCam.Wizard.RefineTip"));
    m_latencySpin = new QSpinBox(this);
    m_latencySpin->setRange(0, 5000);
    m_latencySpin->setSingleStep(100);
    m_latencySpin->setSuffix(QStringLiteral(" ms"));
    m_latencySpin->setValue(m_cam.snapshotUri.trimmed().isEmpty() ? 800 : 0);
    m_latencySpin->setToolTip(L("RefCam.Wizard.LatencyTip"));
    settings->addWidget(new QLabel(L("RefCam.Wizard.ServoZoom"), this), row, 0);
    settings->addWidget(m_servoZoomCombo, row, 1);
    settings->addWidget(m_refineCheck, row, 2);
    settings->addWidget(new QLabel(L("RefCam.Wizard.Latency"), this), row, 3);
    settings->addWidget(m_latencySpin, row, 4);
    ++row;

    m_irCheck = new QCheckBox(L("RefCam.Wizard.IrCheck"), this);
    m_irLabel = new QLabel(this);
    m_irLabel->setWordWrap(true);
    settings->addWidget(m_irCheck, row, 0, 1, 2);
    settings->addWidget(m_irLabel, row, 2, 1, 3);
    ++row;

    m_fovLabel = new QLabel(this);
    m_fovLabel->setWordWrap(true);
    m_fovBtn = new QPushButton(L("RefCam.Wizard.MeasureFov"), this);
    m_fovBtn->setToolTip(L("RefCam.Wizard.MeasureFovTip"));
    settings->addWidget(m_fovBtn, row, 0, 1, 2);
    settings->addWidget(m_fovLabel, row, 2, 1, 3);
    settings->setColumnStretch(1, 2);
    settings->setColumnStretch(4, 1);
    root->addLayout(settings);

    // --- Points
    auto *pointsRow = new QHBoxLayout();
    m_addAutoBtn = new QPushButton(L("RefCam.Wizard.AddAuto"), this);
    m_addAutoBtn->setDefault(true);
    m_addManualBtn = new QPushButton(L("RefCam.Wizard.AddManual"), this);
    m_addManualBtn->setToolTip(L("RefCam.Wizard.AddManualTip"));
    auto *removeBtn = new QPushButton(L("RefCam.Wizard.Remove"), this);
    auto *toggleBtn = new QPushButton(L("RefCam.Wizard.Toggle"), this);
    auto *clearBtn = new QPushButton(L("RefCam.Wizard.Clear"), this);
    pointsRow->addWidget(m_addAutoBtn);
    pointsRow->addWidget(m_addManualBtn);
    pointsRow->addStretch(1);
    pointsRow->addWidget(toggleBtn);
    pointsRow->addWidget(removeBtn);
    pointsRow->addWidget(clearBtn);
    root->addLayout(pointsRow);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(8);
    m_table->setHorizontalHeaderLabels({QStringLiteral("#"), L("RefCam.Col.Layer"), L("RefCam.Col.Ref"),
                                        QStringLiteral("Pan"), QStringLiteral("Tilt"), L("RefCam.Col.Error"),
                                        L("RefCam.Col.Loo"), L("RefCam.Col.Status")});
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    root->addWidget(m_table, 2);

    m_summaryLabel = new QLabel(this);
    m_summaryLabel->setWordWrap(true);
    root->addWidget(m_summaryLabel);

    auto *bottom = new QHBoxLayout();
    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 100);
    m_progress->setMaximumWidth(180);
    m_progress->setVisible(false);
    m_cancelOpBtn = new QPushButton(L("RefCam.Wizard.CancelOp"), this);
    m_cancelOpBtn->setVisible(false);
    auto *closeBtn = new QPushButton(L("RefCam.Wizard.Close"), this);
    bottom->addWidget(m_statusLabel, 1);
    bottom->addWidget(m_progress);
    bottom->addWidget(m_cancelOpBtn);
    bottom->addWidget(closeBtn);
    root->addLayout(bottom);

    connect(m_thresholdSlider, &QSlider::valueChanged, this, [this](int v) {
        m_thresholdLabel->setText(QString::number(v));
        m_refStab.reset();
    });
    connect(bgBtn, &QPushButton::clicked, this, &ReferenceCalibrationWizard::onCaptureBackground);
    connect(bgClear, &QPushButton::clicked, this, [this]() {
        m_refBackground = refcam::GrayFrame();
        m_refStab.reset();
        setStatus(L("RefCam.Wizard.BackgroundCleared"));
    });
    connect(m_modelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        m_cal.kind = static_cast<refcam::ModelKind>(m_modelCombo->currentData().toInt());
        refit();
        saveCalibration();
        refreshTable();
        refreshOverlays();
    });
    connect(m_irCheck, &QCheckBox::toggled, this, &ReferenceCalibrationWizard::onIrToggled);
    connect(m_fovBtn, &QPushButton::clicked, this, &ReferenceCalibrationWizard::onMeasureFov);
    connect(m_addAutoBtn, &QPushButton::clicked, this, &ReferenceCalibrationWizard::onAddPointAuto);
    connect(m_addManualBtn, &QPushButton::clicked, this, &ReferenceCalibrationWizard::onAddPointManual);
    connect(removeBtn, &QPushButton::clicked, this, &ReferenceCalibrationWizard::onRemovePoint);
    connect(toggleBtn, &QPushButton::clicked, this, &ReferenceCalibrationWizard::onTogglePoint);
    connect(clearBtn, &QPushButton::clicked, this, &ReferenceCalibrationWizard::onClearPoints);
    connect(m_cancelOpBtn, &QPushButton::clicked, this, [this]() {
        if (m_runner) {
            m_runner->cancel();
        }
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
    connect(m_refView, &ReferenceViewWidget::clicked, this, &ReferenceCalibrationWizard::onRefClicked);
    connect(m_ptzView, &ReferenceViewWidget::clicked, this, &ReferenceCalibrationWizard::onPtzClicked);

    m_fovLabel->setText(m_fov.isValid() ? L("RefCam.Wizard.FovOk").arg(m_fov.samples().size())
                                        : L("RefCam.Wizard.FovMissing"));
}

// ---------------------------------------------------------------------------
// Frames and detection
// ---------------------------------------------------------------------------

refcam::BlobParams ReferenceCalibrationWizard::blobParams() const
{
    refcam::BlobParams p;
    p.minPeak = m_thresholdSlider ? m_thresholdSlider->value() : 170;
    return p;
}

void ReferenceCalibrationWizard::pollReferenceFrame()
{
    if (m_refFrameInFlight || m_refUuid.isEmpty() || !isVisible()) {
        return;
    }
    m_refFrameInFlight = true;
    QPointer<ReferenceCalibrationWizard> self(this);
    captureObsSourceFrameAsync(m_refUuid, this, [self](const QImage &img) {
        if (!self) {
            return;
        }
        self->m_refFrameInFlight = false;
        self->onReferenceFrame(img);
    });
}

void ReferenceCalibrationWizard::onReferenceFrame(const QImage &img)
{
    if (img.isNull()) {
        return;
    }
    m_refSize = img.size();
    m_refView->setImage(img);
    const refcam::GrayFrame g = refcam::toGrayFrame(img, 1280);
    const bool bgOk = !m_refBackground.empty() && m_refBackground.width == g.width && m_refBackground.height == g.height;
    m_refBlob = refcam::detectBrightBlob(g, blobParams(), bgOk ? &m_refBackground : nullptr);
    m_refStab.push(m_refBlob);

    QString text;
    if (m_hasManualTarget) {
        text = L("RefCam.Wizard.ManualTarget");
    } else if (m_refStab.isStable()) {
        text = L("RefCam.Wizard.TargetStable");
    } else if (m_refBlob.found && m_refBlob.ambiguous) {
        text = L("RefCam.Wizard.TargetAmbiguous");
    } else if (m_refBlob.found) {
        text = L("RefCam.Wizard.TargetUnstable");
    } else {
        text = L("RefCam.Wizard.TargetNone").arg(QString::fromStdString(m_refBlob.reason));
    }
    m_refDetectLabel->setText(text);
    refreshOverlays();
}

void ReferenceCalibrationWizard::pollPtzFrame()
{
    if (m_busy || m_ptzFrameInFlight || !isVisible()) {
        return;
    }
    m_ptzFrameInFlight = true;
    QPointer<ReferenceCalibrationWizard> self(this);
    grabPtzFrame(m_client, m_cam, this, [self](const QImage &img) {
        if (!self) {
            return;
        }
        self->m_ptzFrameInFlight = false;
        self->onPtzFrame(img);
    });
}

void ReferenceCalibrationWizard::onPtzFrame(const QImage &img)
{
    if (img.isNull()) {
        return;
    }
    m_ptzView->setImage(img);
    m_ptzBlob = refcam::detectBrightBlob(refcam::toGrayFrame(img, 1280), blobParams());
    if (m_ptzBlob.found && !m_ptzBlob.ambiguous) {
        m_ptzDetectLabel->setText(L("RefCam.Wizard.PtzTargetAt")
                                      .arg(pct(m_ptzBlob.x - 0.5), pct(m_ptzBlob.y - 0.5)));
    } else if (m_ptzBlob.found) {
        m_ptzDetectLabel->setText(L("RefCam.Wizard.TargetAmbiguous"));
    } else {
        m_ptzDetectLabel->setText(m_irCheck->isChecked() || !m_ir.supported() ? L("RefCam.Wizard.PtzNoTarget")
                                                                               : L("RefCam.Wizard.PtzNoTargetIr"));
    }
    refreshOverlays();
}

bool ReferenceCalibrationWizard::currentRefTarget(Vec2 &out) const
{
    if (m_hasManualTarget) {
        out = m_manualTarget;
        return true;
    }
    if (m_refStab.isStable()) {
        out = m_refStab.stablePosition();
        return true;
    }
    return false;
}

void ReferenceCalibrationWizard::onCaptureBackground()
{
    const QImage img = m_refView->image();
    if (img.isNull()) {
        return;
    }
    m_refBackground = refcam::toGrayFrame(img, 1280);
    m_refStab.reset();
    setStatus(L("RefCam.Wizard.BackgroundCaptured"));
}

void ReferenceCalibrationWizard::onRefClicked(double u, double v, Qt::KeyboardModifiers)
{
    // Manual fallback: the technician clicks the target in the reference image.
    m_manualTarget = Vec2{refcam::clamp01(u), refcam::clamp01(v)};
    m_hasManualTarget = true;
    setStatus(L("RefCam.Wizard.ManualTargetSet"));
    refreshOverlays();
}

void ReferenceCalibrationWizard::onPtzClicked(double u, double v, Qt::KeyboardModifiers)
{
    if (m_busy) {
        return;
    }
    if (!m_fov.isValid()) {
        setStatus(L("RefCam.Wizard.NeedFov"), true);
        return;
    }
    QPointer<ReferenceCalibrationWizard> self(this);
    queryPose([self, u, v](bool ok, const PtzPose &pose) {
        if (!self || !ok) {
            return;
        }
        self->moveTo(refcam::centerOnImagePoint(pose, u, v, self->m_fov));
    });
}

// ---------------------------------------------------------------------------
// PTZ helpers
// ---------------------------------------------------------------------------

void ReferenceCalibrationWizard::queryPose(std::function<void(bool, const PtzPose &)> cb)
{
    m_client->getPtzStatus(m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
                           m_cam.clockOffsetSecs, [cb](bool ok, const PtzStatus &st, const QString &) {
                               PtzPose p;
                               const bool valid = ok && st.valid && st.position.hasPanTilt;
                               if (valid) {
                                   p.pan = st.position.pan;
                                   p.tilt = st.position.tilt;
                                   p.zoom = st.position.zoom;
                                   p.hasZoom = st.position.hasZoom;
                               }
                               cb(valid, p);
                           });
}

void ReferenceCalibrationWizard::moveTo(const PtzPose &pose)
{
    m_client->absoluteMove(m_cam.ptzServiceUrl, m_cam.profileToken, m_cam.username, m_cam.password,
                           m_cam.clockOffsetSecs, std::clamp(pose.pan, -1.0, 1.0), std::clamp(pose.tilt, -1.0, 1.0),
                           std::clamp(pose.zoom, 0.0, 1.0), pose.hasZoom, 1.0, nullptr);
}

void ReferenceCalibrationWizard::jog(double dx, double dy)
{
    if (m_busy) {
        return;
    }
    QPointer<ReferenceCalibrationWizard> self(this);
    queryPose([self, dx, dy](bool ok, const PtzPose &pose) {
        if (!self || !ok) {
            return;
        }
        PtzPose p = pose;
        p.hasZoom = false;
        if (self->m_fov.isValid()) {
            // dx/dy: fraction of the view; moving the view right shifts content left.
            p.pan += -dx / self->m_fov.panGain(pose.zoom);
            p.tilt += dy / self->m_fov.tiltGain(pose.zoom);
        } else {
            p.pan += dx * 0.4;
            p.tilt -= dy * 0.4;
        }
        self->moveTo(p);
    });
}

void ReferenceCalibrationWizard::zoomBy(double dz)
{
    if (m_busy) {
        return;
    }
    QPointer<ReferenceCalibrationWizard> self(this);
    queryPose([self, dz](bool ok, const PtzPose &pose) {
        if (!self || !ok) {
            return;
        }
        PtzPose p = pose;
        p.zoom = std::clamp(pose.zoom + dz, 0.0, 1.0);
        p.hasZoom = true;
        self->moveTo(p);
    });
}

void ReferenceCalibrationWizard::onIrToggled(bool on)
{
    if (!m_ir.supported()) {
        return;
    }
    if (on) {
        if (!m_irChanged) {
            m_irOriginalMode = m_ir.currentMode.isEmpty()
                                   ? (m_ir.modes.contains(QStringLiteral("AUTO")) ? QStringLiteral("AUTO")
                                                                                  : QStringLiteral("ON"))
                                   : m_ir.currentMode;
        }
        m_irChanged = true;
        QPointer<ReferenceCalibrationWizard> self(this);
        m_client->setIrCutFilter(m_ir, QStringLiteral("OFF"), m_cam.username, m_cam.password, m_cam.clockOffsetSecs,
                                 [self](bool ok, const QString &err) {
                                     if (self) {
                                         self->setStatus(ok ? L("RefCam.Wizard.IrOff")
                                                            : L("RefCam.Wizard.IrFailed").arg(err),
                                                         !ok);
                                     }
                                 });
    } else {
        restoreIrCut();
        setStatus(L("RefCam.Wizard.IrRestored").arg(m_irOriginalMode));
    }
}

void ReferenceCalibrationWizard::restoreIrCut()
{
    if (!m_irChanged || !m_client) {
        return;
    }
    m_irChanged = false;
    m_client->setIrCutFilter(m_ir, m_irOriginalMode, m_cam.username, m_cam.password, m_cam.clockOffsetSecs, nullptr);
}

// ---------------------------------------------------------------------------
// Processes (FOV measurement, servoing)
// ---------------------------------------------------------------------------

void ReferenceCalibrationWizard::setBusy(bool busy, const QString &message)
{
    m_busy = busy;
    m_fovBtn->setEnabled(!busy);
    m_addAutoBtn->setEnabled(!busy);
    m_addManualBtn->setEnabled(!busy);
    m_progress->setVisible(busy);
    m_cancelOpBtn->setVisible(busy);
    if (busy) {
        m_progress->setValue(0);
    }
    if (!message.isEmpty()) {
        setStatus(message);
    }
}

void ReferenceCalibrationWizard::setStatus(const QString &text, bool warning)
{
    m_statusLabel->setText(text);
    m_statusLabel->setStyleSheet(warning ? QStringLiteral("color: #f59e0b;") : QString());
}

void ReferenceCalibrationWizard::startProcess(std::unique_ptr<refcam::PtzProcess> proc,
                                              std::function<void(bool, const QString &)> done)
{
    PtzProcessRunner::Options opts;
    opts.videoLatencyMs = m_latencySpin->value();
    QPointer<ReferenceCalibrationWizard> self(this);
    const PtzCameraEntry cam = m_cam;
    OnvifClient *client = m_client;
    m_runner = std::make_unique<PtzProcessRunner>(
        m_client, m_cam,
        [client, cam](QObject *ctx, PtzProcessRunner::FrameCallback cb) { grabPtzFrame(client, cam, ctx, std::move(cb)); },
        opts);
    connect(m_runner.get(), &PtzProcessRunner::stepMessage, this, [self](const QString &msg, double progress) {
        if (self) {
            self->setStatus(msg);
            self->m_progress->setValue(static_cast<int>(progress * 100.0));
        }
    });
    connect(m_runner.get(), &PtzProcessRunner::frameCaptured, this, [self](const QImage &img) {
        if (self) {
            self->onPtzFrame(img);
        }
    });
    connect(m_runner.get(), &PtzProcessRunner::finished, this, [self, done](bool ok, const QString &msg) {
        if (!self) {
            return;
        }
        // Keep the runner alive until the callback has read the process results.
        QTimer::singleShot(0, self.data(), [self, done, ok, msg]() {
            if (!self) {
                return;
            }
            done(ok, msg);
        });
    });
    setBusy(true);
    m_runner->start(std::move(proc));
}

void ReferenceCalibrationWizard::onMeasureFov()
{
    if (m_busy) {
        return;
    }
    QPointer<ReferenceCalibrationWizard> self(this);
    setStatus(L("RefCam.Wizard.FovRunning"));
    startProcess(std::make_unique<refcam::FovCalibrator>(), [self](bool ok, const QString &msg) {
        if (!self) {
            return;
        }
        auto *cal = self->m_runner ? static_cast<refcam::FovCalibrator *>(self->m_runner->process()) : nullptr;
        self->setBusy(false);
        if (ok && cal && cal->model().isValid()) {
            self->m_fov = cal->model();
            self->m_store->saveFovModel(self->m_link.cameraKey, self->m_fov);
            self->m_fovLabel->setText(L("RefCam.Wizard.FovOk").arg(self->m_fov.samples().size()));
            self->setStatus(L("RefCam.Wizard.FovDone"));
            emit self->fovChanged(self->m_link.cameraKey);
            self->refit();
            self->refreshTable();
        } else {
            self->setStatus(L("RefCam.Wizard.FovFailed").arg(msg), true);
        }
    });
}

int ReferenceCalibrationWizard::currentLayer() const
{
    return m_layerCombo ? m_layerCombo->currentData().toInt() : 0;
}

void ReferenceCalibrationWizard::onAddPointAuto()
{
    if (m_busy) {
        return;
    }
    Vec2 target;
    if (!currentRefTarget(target)) {
        setStatus(L("RefCam.Wizard.NeedTarget"), true);
        return;
    }
    if (!m_fov.isValid()) {
        setStatus(L("RefCam.Wizard.NeedFov"), true);
        return;
    }
    refcam::ServoParams sp;
    sp.blob = blobParams();
    sp.setZoom = m_servoZoomCombo->currentData().toInt() == 0;
    sp.zoom = 0.0;
    auto servo = std::make_unique<refcam::VisualServo>(m_fov, sp);

    // Start from the position predicted by the points collected so far, when they are
    // spread enough; otherwise the PTZ must already see the target.
    std::vector<CalPoint> layerPts;
    for (const CalPoint &p : m_cal.points) {
        if (p.layer == currentLayer()) {
            layerPts.push_back(p);
        }
    }
    double pp = 0.0, pt = 0.0;
    if (refcam::canPredictFromPartial(layerPts) && m_map.hasLayer(currentLayer()) &&
        m_map.refToPtz(target.x, target.y, currentLayer() == 1 ? 1.0 : 0.0, pp, pt)) {
        servo->setStartPose(PtzPose{pp, pt, 0.0, false});
    }

    const bool refine = m_refineCheck->isChecked();
    QPointer<ReferenceCalibrationWizard> self(this);
    startProcess(std::move(servo), [self, target, refine, sp](bool ok, const QString &msg) {
        if (!self) {
            return;
        }
        auto *s = self->m_runner ? static_cast<refcam::VisualServo *>(self->m_runner->process()) : nullptr;
        if (!ok || !s || !s->converged()) {
            self->setBusy(false);
            self->setStatus(L("RefCam.Wizard.ServoFailed").arg(msg), true);
            return;
        }
        const PtzPose first = s->result();
        if (!refine) {
            self->setBusy(false);
            self->addPoint(target, first, true);
            return;
        }
        // Second pass zoomed in: the same 1% tolerance is then a much smaller angle.
        refcam::ServoParams sp2 = sp;
        sp2.setZoom = true;
        sp2.zoom = std::clamp(first.zoom + 0.4, 0.0, 1.0);
        sp2.tolerance = 0.008;
        auto servo2 = std::make_unique<refcam::VisualServo>(self->m_fov, sp2);
        self->startProcess(std::move(servo2), [self, target, first](bool ok2, const QString &msg2) {
            if (!self) {
                return;
            }
            auto *s2 = self->m_runner ? static_cast<refcam::VisualServo *>(self->m_runner->process()) : nullptr;
            self->setBusy(false);
            if (ok2 && s2 && s2->converged()) {
                self->addPoint(target, s2->result(), true);
            } else {
                self->setStatus(L("RefCam.Wizard.RefineFailed").arg(msg2), true);
                self->addPoint(target, first, true);
            }
        });
    });
}

void ReferenceCalibrationWizard::onAddPointManual()
{
    if (m_busy) {
        return;
    }
    Vec2 target;
    if (!currentRefTarget(target)) {
        setStatus(L("RefCam.Wizard.NeedTarget"), true);
        return;
    }
    QPointer<ReferenceCalibrationWizard> self(this);
    queryPose([self, target](bool ok, const PtzPose &pose) {
        if (!self) {
            return;
        }
        if (!ok) {
            self->setStatus(L("RefCam.Wizard.NoPose"), true);
            return;
        }
        self->addPoint(target, pose, false);
    });
}

void ReferenceCalibrationWizard::addPoint(const Vec2 &uv, const PtzPose &pose, bool automatic)
{
    CalPoint p;
    p.u = uv.x;
    p.v = uv.y;
    p.pan = pose.pan;
    p.tilt = pose.tilt;
    p.zoom = pose.zoom;
    p.layer = currentLayer();
    p.automatic = automatic;
    m_cal.points.push_back(p);
    if (m_refSize.isValid()) {
        m_cal.refWidth = m_refSize.width();
        m_cal.refHeight = m_refSize.height();
    }
    m_hasManualTarget = false;
    m_refStab.reset();
    refit();
    saveCalibration();
    refreshTable();
    refreshOverlays();
    setStatus(L("RefCam.Wizard.PointAdded").arg(m_cal.points.size()));
}

void ReferenceCalibrationWizard::onRemovePoint()
{
    const int row = m_table->currentRow();
    if (row < 0 || row >= static_cast<int>(m_cal.points.size())) {
        return;
    }
    m_cal.points.erase(m_cal.points.begin() + row);
    refit();
    saveCalibration();
    refreshTable();
    refreshOverlays();
}

void ReferenceCalibrationWizard::onTogglePoint()
{
    const int row = m_table->currentRow();
    if (row < 0 || row >= static_cast<int>(m_cal.points.size())) {
        return;
    }
    m_cal.points[static_cast<size_t>(row)].enabled = !m_cal.points[static_cast<size_t>(row)].enabled;
    refit();
    saveCalibration();
    refreshTable();
    refreshOverlays();
    m_table->selectRow(row);
}

void ReferenceCalibrationWizard::onClearPoints()
{
    if (m_cal.points.empty()) {
        return;
    }
    if (QMessageBox::question(this, windowTitle(), L("RefCam.Wizard.ClearConfirm")) != QMessageBox::Yes) {
        return;
    }
    m_cal.points.clear();
    refit();
    saveCalibration();
    refreshTable();
    refreshOverlays();
}

// ---------------------------------------------------------------------------
// Model, table, overlays
// ---------------------------------------------------------------------------

void ReferenceCalibrationWizard::refit()
{
    m_map = refcam::RefPtzMapping();
    m_map.fit(m_cal, m_fov.isValid() ? &m_fov : nullptr);
}

void ReferenceCalibrationWizard::saveCalibration()
{
    m_cal.updatedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();
    if (m_store->saveCalibration(m_cal)) {
        emit calibrationChanged(m_ref.id, m_link.cameraKey);
    } else {
        setStatus(L("RefCam.Wizard.SaveFailed"), true);
    }
}

void ReferenceCalibrationWizard::refreshTable()
{
    m_table->setRowCount(static_cast<int>(m_cal.points.size()));
    std::vector<const refcam::PointReport *> reports(m_cal.points.size(), nullptr);
    for (int layer = 0; layer < 2; ++layer) {
        for (const refcam::PointReport &r : m_map.report(layer).points) {
            if (r.index >= 0 && r.index < static_cast<int>(reports.size())) {
                reports[static_cast<size_t>(r.index)] = &r;
            }
        }
    }
    for (int i = 0; i < static_cast<int>(m_cal.points.size()); ++i) {
        const CalPoint &p = m_cal.points[static_cast<size_t>(i)];
        const refcam::PointReport *r = reports[static_cast<size_t>(i)];
        QString status;
        QColor color;
        if (!p.enabled) {
            status = L("RefCam.Status.Disabled");
            color = QColor(156, 163, 175);
        } else if (r && !r->inlier) {
            status = L("RefCam.Status.Outlier");
            color = QColor(248, 113, 113);
        } else if (r) {
            status = L("RefCam.Status.Ok");
            color = QColor(74, 222, 128);
        } else {
            status = L("RefCam.Status.Pending");
            color = QColor(250, 204, 21);
        }
        const QStringList cells = {
            QString::number(i + 1),
            p.layer == 0 ? L("RefCam.Wizard.LayerMainShort") : L("RefCam.Wizard.LayerSecondShort"),
            QStringLiteral("%1, %2").arg(p.u, 0, 'f', 3).arg(p.v, 0, 'f', 3),
            QString::number(p.pan, 'f', 4),
            QString::number(p.tilt, 'f', 4),
            r ? pct(r->residual) : QStringLiteral("-"),
            r ? pct(r->looResidual) : QStringLiteral("-"),
            status + (p.automatic ? QString() : QStringLiteral(" (%1)").arg(L("RefCam.Status.Manual")))};
        for (int c = 0; c < cells.size(); ++c) {
            auto *item = new QTableWidgetItem(cells.at(c));
            if (c == 7) {
                item->setForeground(color);
            }
            m_table->setItem(i, c, item);
        }
    }

    // Summary
    const refcam::Coverage cov = refcam::computeCoverage(m_cal.points, 4);
    int n0 = 0, n1 = 0;
    for (const CalPoint &p : m_cal.points) {
        if (p.enabled) {
            (p.layer == 0 ? n0 : n1) += 1;
        }
    }
    QString text = L("RefCam.Wizard.Summary")
                       .arg(n0 + n1)
                       .arg(cov.cellsCovered)
                       .arg(cov.cellsTotal)
                       .arg(pct(cov.hullArea));
    for (int layer = 0; layer < 2; ++layer) {
        const refcam::FitReport &rep = m_map.report(layer);
        if (rep.ok) {
            text += L("RefCam.Wizard.SummaryLayer")
                        .arg(layer == 0 ? L("RefCam.Wizard.LayerMainShort") : L("RefCam.Wizard.LayerSecondShort"))
                        .arg(QString::fromLatin1(refcam::modelKindName(rep.kind)))
                        .arg(pct(rep.rms))
                        .arg(pct(rep.looRms))
                        .arg(rep.inliers);
        }
    }
    if (n0 + n1 < 6 || cov.cellsCovered < 8) {
        text += QStringLiteral("<br><span style='color:#f59e0b'>%1</span>").arg(L("RefCam.Wizard.NeedMorePoints"));
    }
    if (!m_fov.isValid()) {
        text += QStringLiteral("<br><span style='color:#f59e0b'>%1</span>").arg(L("RefCam.Wizard.FovMissing"));
    }
    m_summaryLabel->setText(text);
}

void ReferenceCalibrationWizard::refreshOverlays()
{
    QVector<ReferenceViewWidget::Marker> markers;
    std::vector<bool> inlier(m_cal.points.size(), true);
    for (int layer = 0; layer < 2; ++layer) {
        for (const refcam::PointReport &r : m_map.report(layer).points) {
            if (r.index >= 0 && r.index < static_cast<int>(inlier.size())) {
                inlier[static_cast<size_t>(r.index)] = r.inlier;
            }
        }
    }
    for (int i = 0; i < static_cast<int>(m_cal.points.size()); ++i) {
        const CalPoint &p = m_cal.points[static_cast<size_t>(i)];
        ReferenceViewWidget::Marker m;
        m.pos = Vec2{p.u, p.v};
        m.label = QString::number(i + 1) + (p.layer == 1 ? QStringLiteral("B") : QString());
        m.color = !p.enabled ? QColor(156, 163, 175) : (inlier[static_cast<size_t>(i)] ? QColor(34, 197, 94) : QColor(239, 68, 68));
        double u2, v2;
        if (p.enabled && m_map.hasLayer(p.layer) && m_map.ptzToRef(p.pan, p.tilt, p.layer == 1 ? 1.0 : 0.0, u2, v2)) {
            // Where the model maps this PTZ position: the line is the point's error.
            m.hasLine = true;
            m.lineTo = Vec2{u2, v2};
        }
        markers.push_back(m);
    }
    if (m_hasManualTarget) {
        markers.push_back(ReferenceViewWidget::Marker{m_manualTarget, QColor(56, 189, 248), L("RefCam.Wizard.Target"), true,
                                                      false, Vec2{}});
    } else if (m_refBlob.found) {
        markers.push_back(ReferenceViewWidget::Marker{
            Vec2{m_refBlob.x, m_refBlob.y}, m_refStab.isStable() ? QColor(250, 204, 21) : QColor(249, 115, 22),
            m_refStab.isStable() ? L("RefCam.Wizard.Target") : QString(), true, false, Vec2{}});
    }
    m_refView->setMarkers(markers);

    QVector<bool> covered(16, false);
    for (const CalPoint &p : m_cal.points) {
        if (p.enabled) {
            covered[std::clamp(static_cast<int>(p.v * 4), 0, 3) * 4 + std::clamp(static_cast<int>(p.u * 4), 0, 3)] = true;
        }
    }
    m_refView->setCoverageGrid(4, covered);

    QVector<ReferenceViewWidget::Marker> ptzMarkers;
    if (m_ptzBlob.found) {
        ptzMarkers.push_back(ReferenceViewWidget::Marker{Vec2{m_ptzBlob.x, m_ptzBlob.y},
                                                         m_ptzBlob.ambiguous ? QColor(249, 115, 22) : QColor(250, 204, 21),
                                                         QString(), true, false, Vec2{}});
    }
    m_ptzView->setMarkers(ptzMarkers);
}

void ReferenceCalibrationWizard::closeEvent(QCloseEvent *event)
{
    if (m_runner && m_runner->isRunning()) {
        m_runner->cancel();
    }
    restoreIrCut();
    m_refShowing.clear();
    QDialog::closeEvent(event);
}

void ReferenceCalibrationWizard::reject()
{
    close();
}

} // namespace netdev
