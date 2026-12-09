#include "face-tracking-settings-dialog.hpp"

#include "ui/refcam-text.hpp"
#include "ui/ui-icons.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

namespace netdev {

FaceTrackingSettingsDialog::FaceTrackingSettingsDialog(const FaceTrackingSettings &settings, const QString &ptzKey,
                                                       const QString &ptzName, const QString &engineStatus,
                                                       QWidget *parent)
    : QDialog(parent), m_s(settings), m_ptzKey(ptzKey)
{
    setWindowTitle(L("FaceTrack.Settings.Title"));
    setMinimumSize(560, 420);
    resize(620, 460);
    auto *root = new QVBoxLayout(this);
    root->setSpacing(10);

    auto *tabs = new QTabWidget(this);

    // Tab 1: Comportamiento y Seguimiento ------------------------------------------------
    auto *beh = new QWidget(tabs);
    auto *bf = new QFormLayout(beh);
    bf->setSpacing(8);
    m_keepOnProgram = new QCheckBox(L("FaceTrack.Settings.KeepOnProgram"), beh);
    m_keepOnProgram->setChecked(m_s.keepTrackingOnProgram);
    m_keepOnProgram->setToolTip(L("FaceTrack.Settings.KeepOnProgramTip"));
    bf->addRow(m_keepOnProgram);
    m_control = new QComboBox(beh);
    m_control->addItem(L("FaceTrack.Settings.Continuous"));
    m_control->addItem(L("FaceTrack.Settings.Absolute"));
    m_control->setCurrentIndex(m_s.absoluteSteps ? 1 : 0);
    m_control->setToolTip(L("FaceTrack.Settings.ControlTip"));
    bf->addRow(L("FaceTrack.Settings.Control"), m_control);
    m_maxSpeed = new QDoubleSpinBox(beh);
    m_maxSpeed->setRange(0.1, 5.0);
    m_maxSpeed->setSingleStep(0.1);
    m_maxSpeed->setValue(m_s.maxSpeedViews);
    m_maxSpeed->setSuffix(L("FaceTrack.Settings.ViewsPerSec"));
    m_maxSpeed->setToolTip(QStringLiteral("Velocidad máxima de giro de la PTZ durante el seguimiento."));
    bf->addRow(L("FaceTrack.Settings.MaxSpeed"), m_maxSpeed);
    m_searchTimeout = new QSpinBox(beh);
    m_searchTimeout->setRange(2, 600);
    m_searchTimeout->setValue(static_cast<int>(m_s.searchTimeoutSec));
    m_searchTimeout->setSuffix(QStringLiteral(" s"));
    m_searchTimeout->setToolTip(L("FaceTrack.Settings.SearchTimeoutTip"));
    bf->addRow(L("FaceTrack.Settings.SearchTimeout"), m_searchTimeout);
    m_refFps = new QSpinBox(beh);
    m_refFps->setRange(1, 30);
    m_refFps->setValue(m_s.referenceFps);
    m_refFps->setSuffix(QStringLiteral(" fps"));
    m_refFps->setToolTip(QStringLiteral("Frecuencia de análisis facial sobre la cámara de referencia (Kandao 360°)."));
    bf->addRow(L("FaceTrack.Settings.RefFps"), m_refFps);
    m_ptzFps = new QSpinBox(beh);
    m_ptzFps->setRange(1, 30);
    m_ptzFps->setValue(m_s.ptzFps);
    m_ptzFps->setSuffix(QStringLiteral(" fps"));
    m_ptzFps->setToolTip(QStringLiteral("Frecuencia de análisis facial sobre el video de la cámara PTZ."));
    bf->addRow(L("FaceTrack.Settings.PtzFps"), m_ptzFps);
    m_latency = new QSpinBox(beh);
    m_latency->setRange(0, 5000);
    m_latency->setSingleStep(50);
    m_latency->setSuffix(QStringLiteral(" ms"));
    m_latency->setValue(m_s.latencyFor(ptzKey));
    m_latency->setToolTip(L("FaceTrack.Settings.LatencyTip"));
    m_latency->setEnabled(!ptzKey.isEmpty());
    bf->addRow(L("FaceTrack.Settings.Latency").arg(ptzName.isEmpty() ? QStringLiteral("-") : ptzName), m_latency);
    m_showPtzView = new QCheckBox(L("FaceTrack.Settings.ShowPtzView"), beh);
    m_showPtzView->setChecked(m_s.showPtzView);
    m_showPtzView->setToolTip(QStringLiteral("Muestra una vista previa en vivo de la PTZ dentro del Dock de Referencia."));
    bf->addRow(m_showPtzView);
    tabs->addTab(beh, ui::makeIcon(ui::IconKind::Ptz), L("FaceTrack.Settings.Behaviour"));

    // Tab 2: Modelos IA y Motor ONNX (avanzado) ------------------------------------------
    auto *models = new QWidget(tabs);
    auto *mf = new QFormLayout(models);
    mf->setSpacing(8);
    m_detector = new QComboBox(models);
    m_detector->addItem(L("FaceTrack.Settings.YuNet"));
    m_detector->addItem(L("FaceTrack.Settings.Scrfd"));
    m_detector->setCurrentIndex(m_s.detector == facetrack::DetectorKind::Scrfd ? 1 : 0);
    m_detector->setToolTip(QStringLiteral("Modelo de detección de rostros (YuNet incluido por defecto)."));
    mf->addRow(L("FaceTrack.Settings.Detector"), m_detector);
    m_detectorPath = pathRow(mf, L("FaceTrack.Settings.ModelFile"), m_s.detectorModel, QStringLiteral("ONNX (*.onnx)"));
    m_recognizer = new QComboBox(models);
    m_recognizer->addItem(L("FaceTrack.Settings.SFace"));
    m_recognizer->addItem(L("FaceTrack.Settings.ArcFace"));
    m_recognizer->setCurrentIndex(m_s.embedder == facetrack::EmbedderKind::ArcFace ? 1 : 0);
    m_recognizer->setToolTip(QStringLiteral("Modelo de reconocimiento de identidad facial (SFace incluido por defecto)."));
    mf->addRow(L("FaceTrack.Settings.Recognizer"), m_recognizer);
    m_recognizerPath =
        pathRow(mf, L("FaceTrack.Settings.ModelFile"), m_s.embedderModel, QStringLiteral("ONNX (*.onnx)"));
    m_license = new QLabel(models);
    m_license->setWordWrap(true);
    m_license->setTextFormat(Qt::RichText);
    mf->addRow(m_license);
    m_threshold = new QDoubleSpinBox(models);
    m_threshold->setRange(0.0, 0.95);
    m_threshold->setSingleStep(0.01);
    m_threshold->setDecimals(3);
    m_threshold->setSpecialValueText(L("FaceTrack.Settings.ModelDefault"));
    m_threshold->setValue(m_s.matchThreshold);
    m_threshold->setToolTip(L("FaceTrack.Settings.ThresholdTip"));
    mf->addRow(L("FaceTrack.Settings.Threshold"), m_threshold);
    m_runtime = pathRow(mf, L("FaceTrack.Settings.Runtime"), m_s.runtimeLibrary,
                        QStringLiteral("ONNX Runtime (*onnxruntime*)"));
    m_runtime->setPlaceholderText(L("FaceTrack.Settings.RuntimeDefault"));
    m_gpu = new QCheckBox(L("FaceTrack.Settings.Gpu"), models);
    m_gpu->setChecked(m_s.preferGpu);
    m_gpu->setToolTip(L("FaceTrack.Settings.GpuTip"));
    mf->addRow(m_gpu);
    m_threads = new QSpinBox(models);
    m_threads->setRange(1, 16);
    m_threads->setValue(m_s.threads);
    m_threads->setToolTip(QStringLiteral("Cantidad de hilos de CPU para inferencia ONNX."));
    mf->addRow(L("FaceTrack.Settings.Threads"), m_threads);
    auto *status = new QLabel(engineStatus, models);
    status->setWordWrap(true);
    status->setStyleSheet(QStringLiteral("color: #9ca3af;"));
    mf->addRow(status);
    tabs->addTab(models, ui::makeIcon(ui::IconKind::Settings), L("FaceTrack.Settings.Models"));

    root->addWidget(tabs, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    if (QPushButton *okB = buttons->button(QDialogButtonBox::Ok)) {
        okB->setIcon(ui::makeIcon(ui::IconKind::Check));
        okB->setToolTip(QStringLiteral("Aplica y guarda los ajustes de seguimiento facial."));
    }
    if (QPushButton *canB = buttons->button(QDialogButtonBox::Cancel)) {
        canB->setIcon(ui::makeIcon(ui::IconKind::Close));
        canB->setToolTip(QStringLiteral("Cancela sin guardar cambios."));
    }
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    connect(m_detector, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { updateLicenseNotice(); });
    connect(m_recognizer, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { updateLicenseNotice(); });
    updateLicenseNotice();
}

QLineEdit *FaceTrackingSettingsDialog::pathRow(QFormLayout *form, const QString &label, const QString &value,
                                               const QString &filter)
{
    auto *row = new QWidget(this);
    auto *h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    auto *edit = new QLineEdit(value, row);
    auto *browse = new QPushButton(QStringLiteral("..."), row);
    browse->setMaximumWidth(32);
    h->addWidget(edit, 1);
    h->addWidget(browse);
    connect(browse, &QPushButton::clicked, this, [this, edit, filter]() {
        const QString f = QFileDialog::getOpenFileName(this, QString(), edit->text(), filter);
        if (!f.isEmpty()) {
            edit->setText(f);
        }
    });
    form->addRow(label, row);
    return edit;
}

void FaceTrackingSettingsDialog::updateLicenseNotice()
{
    const bool insight = m_detector->currentIndex() == 1 || m_recognizer->currentIndex() == 1;
    m_detectorPath->setPlaceholderText(m_detector->currentIndex() == 0 ? L("FaceTrack.Settings.Bundled")
                                                                       : L("FaceTrack.Settings.UserModel"));
    m_recognizerPath->setPlaceholderText(m_recognizer->currentIndex() == 0 ? L("FaceTrack.Settings.Bundled")
                                                                           : L("FaceTrack.Settings.UserModel"));
    m_license->setText(insight ? QStringLiteral("<span style='color:#f59e0b'>%1</span>").arg(L("FaceTrack.Settings.InsightLicense"))
                               : L("FaceTrack.Settings.DefaultLicense"));
}

FaceTrackingSettings FaceTrackingSettingsDialog::settings() const
{
    FaceTrackingSettings s = m_s;
    s.detector = m_detector->currentIndex() == 1 ? facetrack::DetectorKind::Scrfd : facetrack::DetectorKind::YuNet;
    s.detectorModel = m_detectorPath->text().trimmed();
    s.embedder = m_recognizer->currentIndex() == 1 ? facetrack::EmbedderKind::ArcFace : facetrack::EmbedderKind::SFace;
    s.embedderModel = m_recognizerPath->text().trimmed();
    s.runtimeLibrary = m_runtime->text().trimmed();
    s.preferGpu = m_gpu->isChecked();
    s.threads = m_threads->value();
    s.matchThreshold = m_threshold->value();
    s.keepTrackingOnProgram = m_keepOnProgram->isChecked();
    s.absoluteSteps = m_control->currentIndex() == 1;
    s.maxSpeedViews = m_maxSpeed->value();
    s.searchTimeoutSec = m_searchTimeout->value();
    s.referenceFps = m_refFps->value();
    s.ptzFps = m_ptzFps->value();
    if (!m_ptzKey.isEmpty()) {
        s.ptzLatencyMs.insert(m_ptzKey, m_latency->value());
    }
    s.showPtzView = m_showPtzView->isChecked();
    return s;
}

} // namespace netdev
