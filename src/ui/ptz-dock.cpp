#include "ptz-dock.hpp"

#include <QMenu>

#include "core/device-registry.hpp"
#include "core/kandao-app-api.hpp"
#include "core/kandao-panorama-hub.hpp"
#include "core/obs-frame-capture.hpp"
#include "core/obs-websocket-bridge.hpp"
#include "ui/hdx-output-dialog.hpp"
#include "ui/mcp-settings-dialog.hpp"
#include "ui/sync-analyzer-dialog.hpp"
#include "ui/ui-icons.hpp"
#include "ui/panorama-scan-dialog.hpp"
#include "ui/panorama-view-widget.hpp"
#include "ui/refcam-text.hpp"
#include "ui/virtual-joystick-widget.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

extern void showNetworkDeviceReferenceDock();
extern void openNetworkDeviceExplorer();

namespace netdev {

namespace {

constexpr int kContinuousMoveThrottleMs = 120;

QString formatPtzSummary(const PtzPosition &pos, bool valid)
{
    if (!valid || !pos.hasPanTilt) {
        return QStringLiteral("Pos: --");
    }
    return QStringLiteral("P: %1  T: %2  Z: %3")
        .arg(pos.pan, 0, 'f', 2)
        .arg(pos.tilt, 0, 'f', 2)
        .arg(pos.zoom, 0, 'f', 2);
}

QIcon makeThumbnailIcon(const QImage &img)
{
    QPixmap pm(120, 68);
    pm.fill(QColor(24, 28, 36));
    if (!img.isNull()) {
        const QImage scaled =
            img.scaled(120, 68, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        pm = QPixmap::fromImage(scaled);
    }
    return QIcon(pm);
}

} // namespace

PtzDockWidget::PtzDockWidget(const QString &storageBaseDir, QWidget *parent)
    : QWidget(parent),
      m_store(storageBaseDir),
      m_refStore(QFileInfo(storageBaseDir).dir().filePath(QStringLiteral("reference")), storageBaseDir),
      m_scanner(&m_client, this),
      m_joystick(this),
      m_kandao(this),
      m_storageBaseDir(storageBaseDir)
{
    m_kandao.loadSettingsFromFile(kandaoConfigFilePath());
    m_wheelStopTimer.setSingleShot(true);
    m_wheelStopTimer.setInterval(240);
    connect(&m_wheelStopTimer, &QTimer::timeout, this, &PtzDockWidget::sendStop);

    m_digitalPtzTimer.setInterval(33);
    connect(&m_digitalPtzTimer, &QTimer::timeout, this, [this]() {
        PtzCameraEntry cam;
        if (!currentCamera(cam) ||
            (std::abs(m_dptzPanVel) < 1e-4 && std::abs(m_dptzTiltVel) < 1e-4 && std::abs(m_dptzZoomVel) < 1e-4)) {
            m_digitalPtzTimer.stop();
            return;
        }
        obs_source_t *src = obs_get_source_by_uuid(cam.sourceUuid.toUtf8().constData());
        if (!src) {
            m_digitalPtzTimer.stop();
            return;
        }
        if (obs_data_t *st = obs_source_get_settings(src)) {
            double zoom = std::clamp(obs_data_get_double(st, "dptz_zoom"), 1.0, 6.0);
            double pan = std::clamp(obs_data_get_double(st, "dptz_pan"), -1.0, 1.0);
            double tilt = std::clamp(obs_data_get_double(st, "dptz_tilt"), -1.0, 1.0);

            constexpr double dt = 0.033;
            zoom = std::clamp(zoom + m_dptzZoomVel * 1.8 * dt, 1.0, 6.0);
            pan = std::clamp(pan + m_dptzPanVel * 1.1 * dt, -1.0, 1.0);
            tilt = std::clamp(tilt + m_dptzTiltVel * 1.1 * dt, -1.0, 1.0);

            obs_data_set_bool(st, "dptz_enable", true);
            obs_data_set_double(st, "dptz_zoom", zoom);
            obs_data_set_double(st, "dptz_pan", pan);
            obs_data_set_double(st, "dptz_tilt", tilt);
            obs_source_update(src, st);
            obs_data_release(st);

            if (m_coordsLabel) {
                m_coordsLabel->setText(QStringLiteral("ePTZ P:%1 T:%2 Z:%3x")
                                           .arg(pan, 0, 'f', 2)
                                           .arg(tilt, 0, 'f', 2)
                                           .arg(zoom, 0, 'f', 2));
            }
        }
        obs_source_release(src);
    });

    m_statusRefreshTimer1.setSingleShot(true);
    m_statusRefreshTimer1.setInterval(650);
    connect(&m_statusRefreshTimer1, &QTimer::timeout, this, &PtzDockWidget::queryCurrentStatus);

    m_statusRefreshTimer2.setSingleShot(true);
    m_statusRefreshTimer2.setInterval(1700);
    connect(&m_statusRefreshTimer2, &QTimer::timeout, this, &PtzDockWidget::queryCurrentStatus);

    setupUi();

    connect(&DeviceRegistry::instance(), &DeviceRegistry::cameraListChanged,
            this, &PtzDockWidget::reloadCameras);
    connect(&DeviceRegistry::instance(), &DeviceRegistry::activeSourceChanged,
            this, &PtzDockWidget::onActiveSourceChanged);

    connect(&m_scanner, &PanoramaScanner::progressUpdated,
            this, &PtzDockWidget::onScanProgress);
    connect(&m_scanner, &PanoramaScanner::scanFinished,
            this, &PtzDockWidget::onScanFinished);
    connect(&m_scanner, &PanoramaScanner::scanCancelled,
            this, &PtzDockWidget::onScanCancelled);

    connect(&m_joystick, &JoystickController::axisChanged,
            this, &PtzDockWidget::onPhysicalJoystickAxis);
    connect(&m_joystick, &JoystickController::presetTriggered,
            this, &PtzDockWidget::onPhysicalJoystickPreset);
    connect(&m_joystick, &JoystickController::homeTriggered,
            this, &PtzDockWidget::onHomeClicked);
    connect(&m_joystick, &JoystickController::connectionStatusChanged,
            this, [this](const QString &status) {
                if (m_joystickStatusLabel) {
                    m_joystickStatusLabel->setText(status);
                }
            });

    connect(&m_kandao, &KandaoClient::livePanoramaReady,
            this, &PtzDockWidget::onKandaoLivePanoramaReady);
    // Every stitched panorama also feeds the "Kandao 360° (panoramica)" sources, which in
    // turn keep the live stream on while they are showing.
    connect(&m_kandao, &KandaoClient::livePanoramaReady, this,
            [](const QImage &pano) { KandaoPanoramaHub::instance().publish(pano); });
    connect(&KandaoPanoramaHub::instance(), &KandaoPanoramaHub::demandChanged,
            this, &PtzDockWidget::onKandaoSourceDemand);
    connect(&KandaoPanoramaHub::instance(), &KandaoPanoramaHub::calibrationUpdatedFromSource,
            this, [this](const FisheyeCalibration &, const FisheyeCalibration &newCal) {
                KandaoSettings ks = m_kandao.settings();
                if (ks.calibration != newCal) {
                    ks.calibration = newCal;
                    m_kandao.setSettings(ks);
                    m_kandao.saveSettingsToFile(kandaoConfigFilePath());
                }
            });
    connect(&m_kandao, &KandaoClient::audioAngleUpdated,
            this, &PtzDockWidget::onKandaoAudioUpdated);
    connect(&m_kandao, &KandaoClient::appEvent, this,
            [](const QJsonObject &ev) { ObsWebSocketBridge::instance().emitKandaoAppEvent(ev); });
    connect(&m_kandao, &KandaoClient::zoneSuggested,
            this, &PtzDockWidget::onKandaoZoneSuggested);
    connect(&m_kandao, &KandaoClient::zoneTriggered,
            this, &PtzDockWidget::onKandaoZoneTriggered);
    connect(&m_kandao, &KandaoClient::connectionStatusChanged,
            this, [this](const QString &status) {
                if (m_statusLabel) {
                    m_statusLabel->setText(status);
                }
            });

    onRefreshJoysticksClicked();
    reloadCameras();
    if (KandaoPanoramaHub::instance().demanded()) {
        onKandaoSourceDemand(true); // a source was already showing when the dock was created
    }
}

PtzDockWidget::~PtzDockWidget()
{
    m_kandao.stopLive();
    if (m_scanner.isRunning()) {
        m_scanner.cancelScan();
    }
    if (m_bigViewDialog) {
        m_bigViewDialog->close();
        delete m_bigViewDialog;
    }
}

void PtzDockWidget::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    // Barra rápida de flujo de trabajo unificado (acceso directo a todas las ventanas)
    auto *wfRow = new QHBoxLayout();
    wfRow->setSpacing(4);
    auto *wfExplorerBtn = new QPushButton(ui::makeIcon(ui::IconKind::Search), L("Workflow.BarExplorer"), this);
    wfExplorerBtn->setToolTip(L("Workflow.BarExplorerTip"));
    auto *wfHdxBtn = new QPushButton(ui::makeIcon(ui::IconKind::Hdx), L("Workflow.BarHdx"), this);
    wfHdxBtn->setToolTip(L("Workflow.BarHdxTip"));
    auto *wfRefBtn = new QPushButton(ui::makeIcon(ui::IconKind::Panorama), L("Workflow.BarRefCam"), this);
    wfRefBtn->setToolTip(L("Workflow.BarRefCamTip"));
    auto *wfSyncBtn = new QPushButton(ui::makeIcon(ui::IconKind::Sync), QStringLiteral("Sync A/V"), this);
    wfSyncBtn->setToolTip(QStringLiteral("Analizar timestamps RTCP/NTP, auto-sincronizar y ajustar delay manual por canal."));
    auto *wfMcpBtn = new QPushButton(ui::makeIcon(ui::IconKind::Mcp), L("Workflow.BarMcp"), this);
    wfMcpBtn->setToolTip(L("Workflow.BarMcpTip"));
    auto *wfHelpBtn = new QPushButton(ui::makeIcon(ui::IconKind::Help), QString(), this);
    wfHelpBtn->setMaximumWidth(32);
    wfHelpBtn->setToolTip(L("Workflow.BarHelpTip"));
    wfRow->addWidget(wfExplorerBtn);
    wfRow->addWidget(wfHdxBtn);
    wfRow->addWidget(wfRefBtn);
    wfRow->addWidget(wfSyncBtn);
    wfRow->addWidget(wfMcpBtn);
    wfRow->addStretch();
    wfRow->addWidget(wfHelpBtn);
    root->addLayout(wfRow);

    connect(wfExplorerBtn, &QPushButton::clicked, this, []() { openNetworkDeviceExplorer(); });
    connect(wfHdxBtn, &QPushButton::clicked, this, [this]() {
        HdxOutputDialog dlg(this);
        dlg.exec();
    });
    connect(wfRefBtn, &QPushButton::clicked, this, []() { showNetworkDeviceReferenceDock(); });
    connect(wfSyncBtn, &QPushButton::clicked, this, [this]() {
        SyncAnalyzerDialog dlg(this);
        dlg.exec();
    });
    connect(wfMcpBtn, &QPushButton::clicked, this, [this]() {
        McpSettingsDialog dlg(this);
        dlg.exec();
    });
    connect(wfHelpBtn, &QPushButton::clicked, this, [this]() {
        QMessageBox::information(this, L("Workflow.HelpTitle"), L("Workflow.HelpBody"));
    });

    // Barra superior unificada de operacion
    auto *camRow = new QHBoxLayout();
    m_cameraCombo = new QComboBox(this);
    m_followSceneCheck = new QCheckBox(QStringLiteral("Seguir escena"), this);
    m_followSceneCheck->setChecked(true);
    m_digitalPtzCheck = new QCheckBox(QStringLiteral("PTZ Digital"), this);
    m_digitalPtzCheck->setToolTip(QStringLiteral(
        "Usar el joystick, flechas, zoom y Home para controlar el PTZ Digital (ePTZ en GPU) de la fuente."));
    m_homeBtn = new QPushButton(ui::makeIcon(ui::IconKind::Home), QString(), this);
    m_homeBtn->setToolTip(QStringLiteral("Ir a posición Home (o centrar PTZ Digital a 1×)"));
    m_homeBtn->setMaximumWidth(34);
    m_refreshPosBtn = new QPushButton(ui::makeIcon(ui::IconKind::Refresh), QString(), this);
    m_refreshPosBtn->setToolTip(QStringLiteral("Actualizar posición PTZ actual desde la cámara"));
    m_refreshPosBtn->setMaximumWidth(34);
    m_settingsBtn = new QPushButton(ui::makeIcon(ui::IconKind::Settings), QStringLiteral("Configurar"), this);
    m_settingsBtn->setToolTip(QStringLiteral("Abrir configuración de Kandao 360°, zonas audio→PTZ, panorámica y joystick"));

    camRow->addWidget(m_cameraCombo, 1);
    camRow->addWidget(m_followSceneCheck);
    camRow->addWidget(m_digitalPtzCheck);
    camRow->addWidget(m_homeBtn);
    camRow->addWidget(m_refreshPosBtn);
    camRow->addWidget(m_settingsBtn);
    root->addLayout(camRow);

    // Barra rapida de Kandao 360 Live & Asistente de Audio
    auto *kandaoRow = new QHBoxLayout();
    m_kandaoLiveCheck = new QCheckBox(QStringLiteral("Kandao 360° Live"), this);
    m_assistModeCombo = new QComboBox(this);
    m_assistModeCombo->addItem(QStringLiteral("Audio: Manual"), static_cast<int>(KandaoAssistMode::Manual));
    m_assistModeCombo->addItem(QStringLiteral("Audio: Asistido"), static_cast<int>(KandaoAssistMode::Assisted));
    m_assistModeCombo->addItem(QStringLiteral("Audio: Auto PTZ"), static_cast<int>(KandaoAssistMode::Auto));
    m_assistModeCombo->setCurrentIndex(static_cast<int>(m_kandao.settings().assistMode));

    m_audioSuggestBtn = new QPushButton(this);
    m_audioSuggestBtn->setVisible(false);
    m_audioSuggestBtn->setStyleSheet(QStringLiteral("background:#16a34a;color:#ffffff;font-weight:600;padding:4px 10px;border-radius:6px;"));

    kandaoRow->addWidget(m_kandaoLiveCheck);
    kandaoRow->addWidget(m_assistModeCombo);
    kandaoRow->addWidget(m_audioSuggestBtn, 1);
    root->addLayout(kandaoRow);

    m_emptyLabel = new QLabel(
        QStringLiteral("Agrega una fuente 'Dispositivo de red' con soporte PTZ o activa 'Kandao 360° Live'."),
        this);
    m_emptyLabel->setWordWrap(true);
    m_emptyLabel->setAlignment(Qt::AlignCenter);
    root->addWidget(m_emptyLabel);

    // Consola unica de operacion: Panorama arriba + (Presets | Joystick) abajo
    m_controlsContainer = new QWidget(this);
    auto *ctrlLayout = new QVBoxLayout(m_controlsContainer);
    ctrlLayout->setContentsMargins(0, 0, 0, 0);
    ctrlLayout->setSpacing(6);

    auto *mainSplitter = new QSplitter(Qt::Vertical, m_controlsContainer);

    // 1) Panel superior: Panorama en vivo / PTZ
    auto *topPane = new QWidget(mainSplitter);
    auto *topLayout = new QVBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(4);

    m_panoramaView = new PanoramaViewWidget(topPane);
    m_panoramaView->setMinimumHeight(140);
    topLayout->addWidget(m_panoramaView, 1);

    m_scanPanel = new QWidget(topPane);
    m_scanPanel->setVisible(false);
    auto *scanLayout = new QHBoxLayout(m_scanPanel);
    scanLayout->setContentsMargins(0, 0, 0, 0);
    scanLayout->setSpacing(6);
    m_scanThumbLabel = new QLabel(m_scanPanel);
    m_scanThumbLabel->setFixedSize(64, 36);
    m_scanThumbLabel->setScaledContents(true);
    m_scanThumbLabel->setStyleSheet(QStringLiteral("background: #111827; border: 1px solid #374151;"));
    auto *scanMidCol = new QVBoxLayout();
    m_scanStatusLabel = new QLabel(QStringLiteral("Escaneando..."), m_scanPanel);
    m_scanProgress = new QProgressBar(m_scanPanel);
    m_scanProgress->setRange(0, 15);
    m_scanProgress->setMaximumHeight(10);
    scanMidCol->addWidget(m_scanStatusLabel);
    scanMidCol->addWidget(m_scanProgress);
    m_cancelScanBtn = new QPushButton(QStringLiteral("Cancelar"), m_scanPanel);
    scanLayout->addWidget(m_scanThumbLabel);
    scanLayout->addLayout(scanMidCol, 1);
    scanLayout->addWidget(m_cancelScanBtn);
    topLayout->addWidget(m_scanPanel);

    // 2) Panel inferior: Presets visuales (izq) + Joystick y Zoom (der)
    auto *bottomPane = new QWidget(mainSplitter);
    auto *bottomLayout = new QHBoxLayout(bottomPane);
    bottomLayout->setContentsMargins(0, 0, 0, 0);
    bottomLayout->setSpacing(8);

    // Izquierda: Presets visuales clicables
    auto *presetsCol = new QVBoxLayout();
    presetsCol->setSpacing(4);
    m_visualPresetsList = new QListWidget(bottomPane);
    m_visualPresetsList->setViewMode(QListView::IconMode);
    m_visualPresetsList->setResizeMode(QListView::Adjust);
    m_visualPresetsList->setMovement(QListView::Static);
    m_visualPresetsList->setWordWrap(true);
    m_visualPresetsList->setIconSize(QSize(96, 54));
    m_visualPresetsList->setGridSize(QSize(110, 86));
    m_visualPresetsList->setMinimumHeight(105);
    presetsCol->addWidget(m_visualPresetsList, 1);

    auto *visBtnRow = new QHBoxLayout();
    auto *saveVisBtn = new QPushButton(QStringLiteral("+ Guardar"), bottomPane);
    auto *gotoVisBtn = new QPushButton(QStringLiteral("Ir"), bottomPane);
    auto *delVisBtn = new QPushButton(QStringLiteral("Borrar"), bottomPane);
    visBtnRow->addWidget(saveVisBtn);
    visBtnRow->addWidget(gotoVisBtn);
    visBtnRow->addWidget(delVisBtn);
    presetsCol->addLayout(visBtnRow);
    bottomLayout->addLayout(presetsCol, 3);

    // Derecha: Joystick compacto + Zoom + Velocidad
    auto *joyCol = new QVBoxLayout();
    joyCol->setSpacing(4);
    m_virtualJoystick = new VirtualJoystickWidget(bottomPane);
    m_virtualJoystick->setMaximumSize(140, 140);
    joyCol->addWidget(m_virtualJoystick, 1, Qt::AlignCenter);

    auto *zoomRow = new QHBoxLayout();
    zoomRow->addWidget(makeMoveButton(QStringLiteral("Zoom −"), -1.0));
    zoomRow->addWidget(makeMoveButton(QStringLiteral("Zoom +"), 1.0));
    joyCol->addLayout(zoomRow);

    auto *speedRow = new QHBoxLayout();
    m_speedSlider = new QSlider(Qt::Horizontal, bottomPane);
    m_speedSlider->setRange(10, 100);
    m_speedSlider->setValue(55);
    m_speedValueLabel = new QLabel(QStringLiteral("55%"), bottomPane);
    m_speedValueLabel->setMinimumWidth(34);
    speedRow->addWidget(m_speedSlider, 1);
    speedRow->addWidget(m_speedValueLabel);
    joyCol->addLayout(speedRow);
    bottomLayout->addLayout(joyCol, 2);

    mainSplitter->setStretchFactor(0, 3);
    mainSplitter->setStretchFactor(1, 2);
    ctrlLayout->addWidget(mainSplitter, 1);

    root->addWidget(m_controlsContainer, 1);

    auto *footerRow = new QHBoxLayout();
    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    m_coordsLabel = new QLabel(QStringLiteral("Pos: --"), this);
    m_coordsLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    footerRow->addWidget(m_statusLabel, 1);
    footerRow->addWidget(m_coordsLabel);
    root->addLayout(footerRow);

    // Construir el dialogo unificado de configuracion (oculto hasta pulsar Configurar)
    buildSettingsDialog();

    connect(m_cameraCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &PtzDockWidget::onCameraSelectionChanged);
    connect(m_homeBtn, &QPushButton::clicked, this, &PtzDockWidget::onHomeClicked);
    connect(m_refreshPosBtn, &QPushButton::clicked, this, &PtzDockWidget::onRefreshPositionClicked);
    connect(m_settingsBtn, &QPushButton::clicked, this, &PtzDockWidget::onOpenSettingsClicked);
    connect(m_kandaoLiveCheck, &QCheckBox::toggled, this, &PtzDockWidget::onKandaoLiveToggled);
    connect(m_assistModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &PtzDockWidget::onAssistModeChanged);
    connect(m_audioSuggestBtn, &QPushButton::clicked, this, [this]() {
        if (!m_suggestedZoneId.isEmpty()) {
            onAudioZoneClicked(m_suggestedZoneId);
        }
    });

    connect(m_panoramaView, &PanoramaViewWidget::pointClicked,
            this, &PtzDockWidget::onPanoramaPointClicked);
    connect(m_panoramaView, &PanoramaViewWidget::areaSelected,
            this, &PtzDockWidget::onPanoramaAreaSelected);
    connect(m_panoramaView, &PanoramaViewWidget::presetPinClicked,
            this, &PtzDockWidget::onPanoramaPresetPinClicked);
    connect(m_panoramaView, &PanoramaViewWidget::savePresetRequested,
            this, &PtzDockWidget::onSaveVisualPresetClicked);
    connect(m_panoramaView, &PanoramaViewWidget::zoomRequested,
            this, &PtzDockWidget::onPanoramaZoomRequested);
    connect(m_panoramaView, &PanoramaViewWidget::audioZoneClicked,
            this, &PtzDockWidget::onAudioZoneClicked);
    connect(m_cancelScanBtn, &QPushButton::clicked,
            this, &PtzDockWidget::onCancelScanClicked);

    connect(m_visualPresetsList, &QListWidget::itemClicked,
            this, [this](QListWidgetItem *) { onGotoVisualPresetClicked(); });
    connect(saveVisBtn, &QPushButton::clicked, this, &PtzDockWidget::onSaveVisualPresetClicked);
    connect(gotoVisBtn, &QPushButton::clicked, this, &PtzDockWidget::onGotoVisualPresetClicked);
    connect(delVisBtn, &QPushButton::clicked, this, &PtzDockWidget::onDeleteVisualPresetClicked);

    connect(m_virtualJoystick, &VirtualJoystickWidget::moved,
            this, &PtzDockWidget::onVirtualJoystickMoved);
    connect(m_virtualJoystick, &VirtualJoystickWidget::released,
            this, &PtzDockWidget::onVirtualJoystickReleased);
    connect(m_speedSlider, &QSlider::valueChanged,
            this, &PtzDockWidget::onSpeedChanged);
}

void PtzDockWidget::buildSettingsDialog()
{
    m_settingsDialog = new QDialog(this);
    m_settingsDialog->setWindowTitle(QStringLiteral("Configuración - Consola PTZ & Kandao 360°"));
    m_settingsDialog->setMinimumSize(680, 500);
    m_settingsDialog->resize(780, 580);

    auto *dlgLayout = new QVBoxLayout(m_settingsDialog);
    dlgLayout->setSpacing(10);
    m_tabs = new QTabWidget(m_settingsDialog);
    m_tabs->addTab(createKandaoSetupTab(m_tabs), ui::makeIcon(ui::IconKind::Panorama),
                   QStringLiteral("Kandao 360° & Audio→PTZ"));
    m_tabs->addTab(createPanoramaSetupTab(m_tabs), ui::makeIcon(ui::IconKind::Ptz),
                   QStringLiteral("Panorámica & ONVIF"));
    m_tabs->addTab(createJoystickSetupTab(m_tabs), ui::makeIcon(ui::IconKind::Settings),
                   QStringLiteral("Joystick & Ejes"));
    dlgLayout->addWidget(m_tabs, 1);

    auto *closeBtn = new QPushButton(ui::makeIcon(ui::IconKind::Close), QStringLiteral("Cerrar"), m_settingsDialog);
    closeBtn->setToolTip(QStringLiteral("Cierra el panel de configuración."));
    connect(closeBtn, &QPushButton::clicked, m_settingsDialog, &QDialog::accept);
    dlgLayout->addWidget(closeBtn, 0, Qt::AlignRight);
}

QWidget *PtzDockWidget::createKandaoSetupTab(QWidget *parent)
{
    auto *tab = new QWidget(parent);
    auto *outerLayout = new QVBoxLayout(tab);
    outerLayout->setSpacing(8);

    const KandaoSettings &ks = m_kandao.settings();

    auto *subTabs = new QTabWidget(tab);

    // ── Sub-tab 1: Conexión y Calibración 360° ──
    auto *connTab = new QWidget(subTabs);
    auto *layout = new QVBoxLayout(connTab);
    layout->setSpacing(8);

    auto *urlRow = new QHBoxLayout();
    urlRow->addWidget(new QLabel(QStringLiteral("URL Kandao:"), connTab));
    m_kandaoUrlEdit = new QLineEdit(ks.baseUrl, connTab);
    m_kandaoUrlEdit->setToolTip(QStringLiteral("Dirección HTTP de Kandao MultiStreamer (ej. http://192.168.1.100:8088)"));
    urlRow->addWidget(m_kandaoUrlEdit, 1);
    m_kandaoFindBtn = new QPushButton(ui::makeIcon(ui::IconKind::Search), QStringLiteral("Buscar en la red"), connTab);
    m_kandaoFindBtn->setToolTip(QStringLiteral("Busca la app Kandao MultiStreamer en la red local (mDNS) y verifica /api/status"));
    connect(m_kandaoFindBtn, &QPushButton::clicked, this, &PtzDockWidget::onKandaoFindClicked);
    urlRow->addWidget(m_kandaoFindBtn);
    layout->addLayout(urlRow);

    m_kandaoFindLabel = new QLabel(connTab);
    m_kandaoFindLabel->setWordWrap(true);
    m_kandaoFindLabel->setStyleSheet(QStringLiteral("color: #9ca3af;"));
    m_kandaoFindLabel->setVisible(false);
    layout->addWidget(m_kandaoFindLabel);

    auto *actionRow = new QHBoxLayout();
    actionRow->setSpacing(6);
    auto *previewLiveBtn = new QPushButton(ui::makeIcon(ui::IconKind::Play), QStringLiteral("Ver Stitch 360° en vivo"), connTab);
    previewLiveBtn->setToolTip(QStringLiteral("Aplica la configuración y muestra el panorama 360° cosido de ambas lentes en vivo"));
    connect(previewLiveBtn, &QPushButton::clicked, this, [this]() {
        onApplyKandaoSettingsClicked();
        if (m_kandaoLiveCheck && !m_kandaoLiveCheck->isChecked()) {
            m_kandaoLiveCheck->setChecked(true);
        } else {
            m_kandao.startLive();
        }
    });
    auto *importCalibBtn = new QPushButton(ui::makeIcon(ui::IconKind::Download), QStringLiteral("Importar calibración de fábrica"), connTab);
    importCalibBtn->setToolTip(QStringLiteral("Lee /api/kandao/calibration de la Kandao (refined.txt de fábrica) y aplica cx/cy/radio/roll/FOV"));
    connect(importCalibBtn, &QPushButton::clicked, this, [this]() {
        const QString base = m_kandaoUrlEdit ? m_kandaoUrlEdit->text().trimmed() : m_kandao.settings().baseUrl;
        if (base.isEmpty()) return;
        const KandaoHttpResult res = KandaoAppApi::get(base, QStringLiteral("/api/kandao/calibration"), 5000);
        if (!res.ok || !res.json.value(QStringLiteral("ok")).toBool(false)) {
            const QString err = !res.error.isEmpty() ? res.error : res.json.value(QStringLiteral("error")).toString();
            if (m_kandaoFindLabel) {
                m_kandaoFindLabel->setText(QStringLiteral("No se pudo importar calibración: %1").arg(err));
                m_kandaoFindLabel->setVisible(true);
            }
            return;
        }
        const QJsonObject rec = res.json.value(QStringLiteral("recommended")).toObject();
        KandaoSettings ksCur = m_kandao.settings();
        ksCur.calibration.cx1 = rec.value(QStringLiteral("cx1")).toDouble(ksCur.calibration.cx1);
        ksCur.calibration.cy1 = rec.value(QStringLiteral("cy1")).toDouble(ksCur.calibration.cy1);
        ksCur.calibration.r1 = rec.value(QStringLiteral("r1")).toDouble(ksCur.calibration.r1);
        ksCur.calibration.roll1Deg = rec.value(QStringLiteral("roll1Deg")).toDouble(ksCur.calibration.roll1Deg);
        ksCur.calibration.cx2 = rec.value(QStringLiteral("cx2")).toDouble(ksCur.calibration.cx2);
        ksCur.calibration.cy2 = rec.value(QStringLiteral("cy2")).toDouble(ksCur.calibration.cy2);
        ksCur.calibration.r2 = rec.value(QStringLiteral("r2")).toDouble(ksCur.calibration.r2);
        ksCur.calibration.roll2Deg = rec.value(QStringLiteral("roll2Deg")).toDouble(ksCur.calibration.roll2Deg);
        ksCur.calibration.fovDeg = rec.value(QStringLiteral("fovDeg")).toDouble(ksCur.calibration.fovDeg);
        ksCur.calibration.cropTop = rec.value(QStringLiteral("cropTop")).toDouble(ksCur.calibration.cropTop);
        ksCur.calibration.cropBottom = rec.value(QStringLiteral("cropBottom")).toDouble(ksCur.calibration.cropBottom);
        ksCur.calibration.sanitize();

        m_kandao.setSettings(ksCur);
        m_kandao.saveSettingsToFile(kandaoConfigFilePath());

        if (m_kandaoRadiusSpin) { m_kandaoRadiusSpin->blockSignals(true); m_kandaoRadiusSpin->setValue(ksCur.calibration.r1); m_kandaoRadiusSpin->blockSignals(false); }
        if (m_kandaoFovSpin) { m_kandaoFovSpin->blockSignals(true); m_kandaoFovSpin->setValue(ksCur.calibration.fovDeg); m_kandaoFovSpin->blockSignals(false); }
        if (m_kandaoCropTopSpin) { m_kandaoCropTopSpin->blockSignals(true); m_kandaoCropTopSpin->setValue(ksCur.calibration.cropTop); m_kandaoCropTopSpin->blockSignals(false); }
        if (m_kandaoCropBottomSpin) { m_kandaoCropBottomSpin->blockSignals(true); m_kandaoCropBottomSpin->setValue(ksCur.calibration.cropBottom); m_kandaoCropBottomSpin->blockSignals(false); }

        if (m_kandaoFindLabel) {
            m_kandaoFindLabel->setText(QStringLiteral("Calibración de fábrica importada: L1(cx=%1, cy=%2, r=%3) · L2(cx=%4, cy=%5, r=%6) · FOV=%7°")
                                           .arg(ksCur.calibration.cx1, 0, 'f', 3)
                                           .arg(ksCur.calibration.cy1, 0, 'f', 3)
                                           .arg(ksCur.calibration.r1, 0, 'f', 3)
                                           .arg(ksCur.calibration.cx2, 0, 'f', 3)
                                           .arg(ksCur.calibration.cy2, 0, 'f', 3)
                                           .arg(ksCur.calibration.r2, 0, 'f', 3)
                                           .arg(ksCur.calibration.fovDeg, 0, 'f', 1));
            m_kandaoFindLabel->setVisible(true);
        }
        if (m_kandaoLiveCheck && !m_kandaoLiveCheck->isChecked()) {
            m_kandaoLiveCheck->setChecked(true);
        }
    });
    actionRow->addWidget(previewLiveBtn);
    actionRow->addWidget(importCalibBtn);
    actionRow->addStretch(1);
    layout->addLayout(actionRow);

    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);

    grid->addWidget(new QLabel(QStringLiteral("Lente Izq:"), connTab), 0, 0);
    m_kandaoCamLeftEdit = new QLineEdit(ks.camLeftId, connTab);
    m_kandaoCamLeftEdit->setMaximumWidth(64);
    m_kandaoCamLeftEdit->setToolTip(QStringLiteral("ID de cámara fisheye izquierda en Kandao MultiStreamer (por defecto 2)"));
    grid->addWidget(m_kandaoCamLeftEdit, 0, 1);

    grid->addWidget(new QLabel(QStringLiteral("Lente Der:"), connTab), 0, 2);
    m_kandaoCamRightEdit = new QLineEdit(ks.camRightId, connTab);
    m_kandaoCamRightEdit->setMaximumWidth(64);
    m_kandaoCamRightEdit->setToolTip(QStringLiteral("ID de cámara fisheye derecha en Kandao MultiStreamer (por defecto 3)"));
    grid->addWidget(m_kandaoCamRightEdit, 0, 3);

    grid->addWidget(new QLabel(QStringLiteral("Radio:"), connTab), 0, 4);
    m_kandaoRadiusSpin = new QDoubleSpinBox(connTab);
    m_kandaoRadiusSpin->setRange(0.25, 0.80);
    m_kandaoRadiusSpin->setSingleStep(0.01);
    m_kandaoRadiusSpin->setDecimals(3);
    m_kandaoRadiusSpin->setValue(ks.calibration.r1);
    m_kandaoRadiusSpin->setToolTip(QStringLiteral("Radio normalizado del círculo fisheye (0.485 para Kandao 1080p)"));
    grid->addWidget(m_kandaoRadiusSpin, 0, 5);

    grid->addWidget(new QLabel(QStringLiteral("Recorte Sup:"), connTab), 1, 0);
    m_kandaoCropTopSpin = new QDoubleSpinBox(connTab);
    m_kandaoCropTopSpin->setRange(0.0, 0.45);
    m_kandaoCropTopSpin->setSingleStep(0.05);
    m_kandaoCropTopSpin->setValue(ks.calibration.cropTop);
    m_kandaoCropTopSpin->setToolTip(QStringLiteral("Fracción de techo recortada de la panorámica (0.00 a 0.45)"));
    grid->addWidget(m_kandaoCropTopSpin, 1, 1);

    grid->addWidget(new QLabel(QStringLiteral("Recorte Inf:"), connTab), 1, 2);
    m_kandaoCropBottomSpin = new QDoubleSpinBox(connTab);
    m_kandaoCropBottomSpin->setRange(0.0, 0.45);
    m_kandaoCropBottomSpin->setSingleStep(0.05);
    m_kandaoCropBottomSpin->setValue(ks.calibration.cropBottom);
    m_kandaoCropBottomSpin->setToolTip(QStringLiteral("Fracción de piso/mesa recortada de la panorámica (0.00 a 0.45)"));
    grid->addWidget(m_kandaoCropBottomSpin, 1, 3);

    grid->addWidget(new QLabel(QStringLiteral("FOV (°):"), connTab), 1, 4);
    m_kandaoFovSpin = new QDoubleSpinBox(connTab);
    m_kandaoFovSpin->setRange(160.0, 230.0);
    m_kandaoFovSpin->setValue(ks.calibration.fovDeg);
    m_kandaoFovSpin->setToolTip(QStringLiteral("Campo de visión de cada lente fisheye en grados (típico 200°–205°)"));
    grid->addWidget(m_kandaoFovSpin, 1, 5);

    grid->addWidget(new QLabel(QStringLiteral("Yaw (°):"), connTab), 2, 0);
    m_kandaoYawSpin = new QDoubleSpinBox(connTab);
    m_kandaoYawSpin->setRange(0.0, 359.0);
    m_kandaoYawSpin->setValue(ks.calibration.yawOffsetDeg);
    m_kandaoYawSpin->setToolTip(QStringLiteral("Desplazamiento horizontal global para centrar la vista 360°"));
    grid->addWidget(m_kandaoYawSpin, 2, 1);

    layout->addLayout(grid);

    m_kandaoPreviewLabel = new QLabel(QStringLiteral("Vista previa Stitch 360° (pulsá «Ver Stitch 360° en vivo» para ver ambas lentes cosidas)"), connTab);
    m_kandaoPreviewLabel->setAlignment(Qt::AlignCenter);
    m_kandaoPreviewLabel->setWordWrap(true);
    m_kandaoPreviewLabel->setMinimumHeight(140);
    m_kandaoPreviewLabel->setMaximumHeight(210);
    m_kandaoPreviewLabel->setStyleSheet(QStringLiteral("background:#0f172a;color:#94a3b8;border:1px solid #334155;border-radius:6px;"));
    layout->addWidget(m_kandaoPreviewLabel, 1);

    connect(&m_kandao, &KandaoClient::livePanoramaReady, this, [this](const QImage &pano) {
        if (!m_kandaoPreviewLabel || !m_kandaoPreviewLabel->isVisible() || pano.isNull()) return;
        const QSize target = m_kandaoPreviewLabel->size();
        if (target.width() > 20 && target.height() > 20) {
            m_kandaoPreviewLabel->setPixmap(QPixmap::fromImage(
                pano.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
        }
    });

    auto liveApply = [this](double) { onApplyKandaoSettingsClicked(); };
    connect(m_kandaoCropTopSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, liveApply);
    connect(m_kandaoCropBottomSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, liveApply);
    connect(m_kandaoFovSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, liveApply);
    connect(m_kandaoYawSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, liveApply);
    connect(m_kandaoRadiusSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, liveApply);

    subTabs->addTab(connTab, ui::makeIcon(ui::IconKind::Panorama), QStringLiteral("Conexión y Stitch 360°"));

    // ── Sub-tab 2: Zonas de Audio (DOA) → PTZ ──
    auto *zonesTab = new QWidget(subTabs);
    auto *zLay = new QVBoxLayout(zonesTab);
    zLay->setSpacing(8);

    auto *zInfo = new QLabel(
        QStringLiteral("Vinculá cada sector angular de micrófonos de la Kandao (0°–360°) con un preset visual de tu PTZ. "
                       "Cuando alguien hable sostenidamente en esa zona, el sistema sugerirá o disparará el preset automáticamente."),
        zonesTab);
    zInfo->setWordWrap(true);
    zInfo->setStyleSheet(QStringLiteral("color: #9ca3af;"));
    zLay->addWidget(zInfo);

    auto *timingRow = new QHBoxLayout();
    timingRow->setSpacing(8);
    timingRow->addWidget(new QLabel(QStringLiteral("Hold voz (ms):"), zonesTab));
    m_kandaoHoldSpin = new QSpinBox(zonesTab);
    m_kandaoHoldSpin->setRange(100, 5000);
    m_kandaoHoldSpin->setSingleStep(100);
    m_kandaoHoldSpin->setValue(ks.holdMs);
    m_kandaoHoldSpin->setToolTip(QStringLiteral("Tiempo mínimo continuo de voz en una zona antes de activar la PTZ."));
    timingRow->addWidget(m_kandaoHoldSpin);

    timingRow->addWidget(new QLabel(QStringLiteral("Cooldown (ms):"), zonesTab));
    m_kandaoCooldownSpin = new QSpinBox(zonesTab);
    m_kandaoCooldownSpin->setRange(500, 15000);
    m_kandaoCooldownSpin->setSingleStep(250);
    m_kandaoCooldownSpin->setValue(ks.cooldownMs);
    m_kandaoCooldownSpin->setToolTip(QStringLiteral("Pausa mínima entre dos cambios automáticos de PTZ para evitar saltos constantes."));
    timingRow->addWidget(m_kandaoCooldownSpin);
    timingRow->addStretch(1);
    zLay->addLayout(timingRow);

    m_kandaoZonesList = new QListWidget(zonesTab);
    m_kandaoZonesList->setToolTip(QStringLiteral("Hacé doble clic o pulsá «Asignar preset seleccionado» para vincular la zona con un preset visual."));
    for (const auto &z : ks.zones) {
        auto *item = new QListWidgetItem(
            ui::makeIcon(ui::IconKind::Audio),
            QStringLiteral("%1  [%2° - %3°]  →  Preset: %4")
                .arg(z.name)
                .arg(z.startAngleDeg, 0, 'f', 0)
                .arg(z.endAngleDeg, 0, 'f', 0)
                .arg(z.targetPresetId.isEmpty() ? QStringLiteral("(sin asignar)") : z.targetPresetId),
            m_kandaoZonesList);
        item->setData(Qt::UserRole, z.id);
    }
    zLay->addWidget(m_kandaoZonesList, 1);

    auto assignZoneFn = [this](QListWidgetItem *item) {
        if (!item || !m_visualPresetsList || !m_visualPresetsList->currentItem()) {
            if (m_statusLabel) {
                m_statusLabel->setText(QStringLiteral("Seleccioná primero un preset visual en la consola para asignarlo a la zona."));
            }
            return;
        }
        const QString zoneId = item->data(Qt::UserRole).toString();
        const QString presetId = m_visualPresetsList->currentItem()->data(Qt::UserRole).toString();
        PtzCameraEntry cam;
        currentCamera(cam);
        KandaoSettings ksCur = m_kandao.settings();
        for (auto &z : ksCur.zones) {
            if (z.id == zoneId) {
                z.targetPresetId = presetId;
                z.targetCameraUuid = cam.sourceUuid;
                item->setText(QStringLiteral("%1  [%2° - %3°]  →  Preset: %4")
                                  .arg(z.name)
                                  .arg(z.startAngleDeg, 0, 'f', 0)
                                  .arg(z.endAngleDeg, 0, 'f', 0)
                                  .arg(presetId));
                break;
            }
        }
        m_kandao.setSettings(ksCur);
        m_kandao.saveSettingsToFile(kandaoConfigFilePath());
        m_panoramaView->setAudioZones(ksCur.zones, ksCur.calibration.yawOffsetDeg);
    };

    connect(m_kandaoZonesList, &QListWidget::itemDoubleClicked, this, assignZoneFn);

    auto *zoneBtnRow = new QHBoxLayout();
    auto *assignBtn = new QPushButton(ui::makeIcon(ui::IconKind::Check), QStringLiteral("Asignar preset seleccionado"), zonesTab);
    assignBtn->setToolTip(QStringLiteral("Vincula la zona de audio seleccionada con el preset visual activo en la consola."));
    connect(assignBtn, &QPushButton::clicked, this, [this, assignZoneFn]() {
        assignZoneFn(m_kandaoZonesList ? m_kandaoZonesList->currentItem() : nullptr);
    });
    auto *clearZoneBtn = new QPushButton(ui::makeIcon(ui::IconKind::Trash), QStringLiteral("Quitar asignación"), zonesTab);
    clearZoneBtn->setToolTip(QStringLiteral("Desvincula el preset asignado a la zona seleccionada."));
    connect(clearZoneBtn, &QPushButton::clicked, this, [this]() {
        QListWidgetItem *item = m_kandaoZonesList ? m_kandaoZonesList->currentItem() : nullptr;
        if (!item) return;
        const QString zoneId = item->data(Qt::UserRole).toString();
        KandaoSettings ksCur = m_kandao.settings();
        for (auto &z : ksCur.zones) {
            if (z.id == zoneId) {
                z.targetPresetId.clear();
                z.targetCameraUuid.clear();
                item->setText(QStringLiteral("%1  [%2° - %3°]  →  Preset: (sin asignar)")
                                  .arg(z.name)
                                  .arg(z.startAngleDeg, 0, 'f', 0)
                                  .arg(z.endAngleDeg, 0, 'f', 0));
                break;
            }
        }
        m_kandao.setSettings(ksCur);
        m_kandao.saveSettingsToFile(kandaoConfigFilePath());
        m_panoramaView->setAudioZones(ksCur.zones, ksCur.calibration.yawOffsetDeg);
    });
    zoneBtnRow->addWidget(assignBtn);
    zoneBtnRow->addWidget(clearZoneBtn);
    zoneBtnRow->addStretch(1);
    zLay->addLayout(zoneBtnRow);

    subTabs->addTab(zonesTab, ui::makeIcon(ui::IconKind::Audio), QStringLiteral("Zonas de Audio (DOA) → PTZ"));

    outerLayout->addWidget(subTabs, 1);

    auto *applyBtn = new QPushButton(ui::makeIcon(ui::IconKind::Save), QStringLiteral("Guardar y aplicar configuración Kandao"), tab);
    applyBtn->setToolTip(QStringLiteral("Guarda todos los parámetros de Kandao 360° y zonas de audio en disco y los aplica en vivo."));
    connect(applyBtn, &QPushButton::clicked, this, &PtzDockWidget::onApplyKandaoSettingsClicked);
    outerLayout->addWidget(applyBtn);

    return tab;
}

QWidget *PtzDockWidget::createPanoramaSetupTab(QWidget *parent)
{
    auto *tab = new QWidget(parent);
    auto *layout = new QVBoxLayout(tab);
    layout->setSpacing(6);

    auto *panoRow = new QHBoxLayout();
    m_capturePanoBtn = new QPushButton(QStringLiteral("Capturar panoramica PTZ..."), tab);
    m_bigViewBtn = new QPushButton(QStringLiteral("Ventana grande"), tab);
    panoRow->addWidget(m_capturePanoBtn);
    panoRow->addWidget(m_bigViewBtn);
    layout->addLayout(panoRow);

    auto *zoomRow = new QHBoxLayout();
    zoomRow->addWidget(new QLabel(QStringLiteral("Zoom optico max:"), tab));
    m_maxOpticalZoomSpin = new QDoubleSpinBox(tab);
    m_maxOpticalZoomSpin->setRange(2.0, 40.0);
    m_maxOpticalZoomSpin->setDecimals(0);
    m_maxOpticalZoomSpin->setSingleStep(1.0);
    m_maxOpticalZoomSpin->setSuffix(QStringLiteral("x"));
    m_maxOpticalZoomSpin->setValue(12.0);
    zoomRow->addWidget(m_maxOpticalZoomSpin);
    zoomRow->addStretch();
    layout->addLayout(zoomRow);

    auto *visEditRow = new QHBoxLayout();
    auto *photoBtn = new QPushButton(QStringLiteral("Actualizar foto preset"), tab);
    auto *renBtn = new QPushButton(QStringLiteral("Renombrar preset"), tab);
    visEditRow->addWidget(photoBtn);
    visEditRow->addWidget(renBtn);
    layout->addLayout(visEditRow);

    auto *camPresetsGroup = new QGroupBox(QStringLiteral("Presets internos de la camara (ONVIF)"), tab);
    auto *camPresetsLayout = new QVBoxLayout(camPresetsGroup);
    m_presetsList = new QListWidget(camPresetsGroup);
    camPresetsLayout->addWidget(m_presetsList, 1);

    auto *presetBtnRow = new QHBoxLayout();
    auto *gotoBtn = new QPushButton(QStringLiteral("Ir"), camPresetsGroup);
    auto *saveBtn = new QPushButton(QStringLiteral("Guardar"), camPresetsGroup);
    auto *removeBtn = new QPushButton(QStringLiteral("Borrar"), camPresetsGroup);
    auto *reloadBtn = new QPushButton(QStringLiteral("↻"), camPresetsGroup);
    reloadBtn->setMaximumWidth(32);
    presetBtnRow->addWidget(gotoBtn);
    presetBtnRow->addWidget(saveBtn);
    presetBtnRow->addWidget(removeBtn);
    presetBtnRow->addWidget(reloadBtn);
    camPresetsLayout->addLayout(presetBtnRow);
    layout->addWidget(camPresetsGroup, 1);

    connect(m_maxOpticalZoomSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, &PtzDockWidget::onMaxOpticalZoomChanged);
    connect(m_capturePanoBtn, &QPushButton::clicked, this, &PtzDockWidget::onCapturePanoramaClicked);
    connect(m_bigViewBtn, &QPushButton::clicked, this, &PtzDockWidget::onOpenBigPanoramaClicked);
    connect(photoBtn, &QPushButton::clicked, this, &PtzDockWidget::onUpdateVisualPresetPhotoClicked);
    connect(renBtn, &QPushButton::clicked, this, &PtzDockWidget::onRenameVisualPresetClicked);
    connect(gotoBtn, &QPushButton::clicked, this, &PtzDockWidget::onGotoPresetClicked);
    connect(saveBtn, &QPushButton::clicked, this, &PtzDockWidget::onSavePresetClicked);
    connect(removeBtn, &QPushButton::clicked, this, &PtzDockWidget::onRemovePresetClicked);
    connect(reloadBtn, &QPushButton::clicked, this, &PtzDockWidget::onLoadPresetsClicked);
    connect(m_presetsList, &QListWidget::itemDoubleClicked,
            this, [this](QListWidgetItem *) { onGotoPresetClicked(); });

    return tab;
}

QWidget *PtzDockWidget::createJoystickSetupTab(QWidget *parent)
{
    auto *tab = new QWidget(parent);
    auto *layout = new QVBoxLayout(tab);
    layout->setSpacing(6);

    auto *invRow = new QHBoxLayout();
    m_invertPanCheck = new QCheckBox(QStringLiteral("Invertir Pan"), tab);
    m_invertTiltCheck = new QCheckBox(QStringLiteral("Invertir Tilt"), tab);
    invRow->addWidget(m_invertPanCheck);
    invRow->addWidget(m_invertTiltCheck);
    invRow->addStretch();
    layout->addLayout(invRow);

    auto *hwGroup = new QGroupBox(QStringLiteral("Joystick fisico USB / Gamepad"), tab);
    auto *hwLayout = new QVBoxLayout(hwGroup);
    auto *devRow = new QHBoxLayout();
    m_joystickCombo = new QComboBox(hwGroup);
    auto *refreshJoyBtn = new QPushButton(QStringLiteral("↻"), hwGroup);
    refreshJoyBtn->setMaximumWidth(32);
    devRow->addWidget(m_joystickCombo, 1);
    devRow->addWidget(refreshJoyBtn);
    hwLayout->addLayout(devRow);

    m_joystickStatusLabel = new QLabel(QStringLiteral("Joystick fisico desactivado"), hwGroup);
    m_joystickStatusLabel->setWordWrap(true);
    hwLayout->addWidget(m_joystickStatusLabel);
    layout->addWidget(hwGroup);
    layout->addStretch();

    connect(m_invertPanCheck, &QCheckBox::toggled, this, &PtzDockWidget::onInvertAxisToggled);
    connect(m_invertTiltCheck, &QCheckBox::toggled, this, &PtzDockWidget::onInvertAxisToggled);
    connect(m_joystickCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &PtzDockWidget::onJoystickDeviceChanged);
    connect(refreshJoyBtn, &QPushButton::clicked, this, &PtzDockWidget::onRefreshJoysticksClicked);

    return tab;
}

QString PtzDockWidget::kandaoConfigFilePath() const
{
    return m_storageBaseDir + QStringLiteral("/kandao_config.json");
}

void PtzDockWidget::onOpenSettingsClicked()
{
    if (m_settingsDialog) {
        m_settingsDialog->show();
        m_settingsDialog->raise();
        m_settingsDialog->activateWindow();
    }
}

void PtzDockWidget::onKandaoLiveToggled(bool enabled)
{
    m_panoramaView->setKandaoLiveMode(enabled);
    m_panoramaView->setAudioZones(m_kandao.settings().zones, m_kandao.settings().calibration.yawOffsetDeg);
    if (enabled) {
        m_controlsContainer->setVisible(true);
        m_emptyLabel->setVisible(false);
        m_kandaoLiveForSource = false; // the operator owns it now
        m_kandao.startLive();
        if (m_statusLabel) {
            m_statusLabel->setText(QStringLiteral("Kandao 360° Live activo (%1)").arg(m_kandao.settings().baseUrl));
        }
    } else {
        if (KandaoPanoramaHub::instance().demanded()) {
            m_kandaoLiveForSource = true; // a panorama source still needs it: keep it running
        } else {
            m_kandao.stopLive();
        }
        m_audioSuggestBtn->setVisible(false);
        syncPanoramaViews();
    }
}

void PtzDockWidget::onKandaoFindClicked()
{
    if (!m_kandaoDiscovery) {
        m_kandaoDiscovery = new KandaoDiscovery(this);
        connect(m_kandaoDiscovery, &KandaoDiscovery::kandaoFound, this,
                [this](const KandaoDevice &dev) { m_kandaoFound.append(dev); });
        connect(m_kandaoDiscovery, &KandaoDiscovery::finished, this, &PtzDockWidget::onKandaoFindFinished);
    }
    if (m_kandaoDiscovery->isRunning()) {
        return;
    }
    m_kandaoFound.clear();
    m_kandaoFindBtn->setEnabled(false);
    m_kandaoFindBtn->setText(QStringLiteral("Buscando..."));
    m_kandaoFindLabel->setVisible(false);
    m_kandaoDiscovery->start(3000); // emits finished also when it cannot start
}

void PtzDockWidget::onKandaoFindFinished()
{
    m_kandaoFindBtn->setEnabled(true);
    m_kandaoFindBtn->setText(QStringLiteral("Buscar en la red"));
    m_kandaoFindLabel->setVisible(true);
    const auto describe = [](const KandaoDevice &d) {
        return QStringLiteral("%1 (%2, camaras %3)").arg(d.name, d.baseUrl, d.cameras.join(QLatin1Char(',')));
    };
    const auto choose = [this, describe](const KandaoDevice &d) {
        m_kandaoUrlEdit->setText(d.baseUrl);
        m_kandaoFindLabel->setText(QStringLiteral("Encontrada: %1. Guarda la configuracion para usarla.").arg(describe(d)));
    };
    if (m_kandaoFound.isEmpty()) {
        m_kandaoFindLabel->setText(QStringLiteral("No se encontro ninguna Kandao. Revisa que la app Kandao MultiStreamer "
                                                  "este corriendo en el celular de la Kandao y en la misma red que esta PC."));
        return;
    }
    if (m_kandaoFound.size() == 1) {
        choose(m_kandaoFound.first());
        return;
    }
    QMenu menu(m_kandaoFindBtn);
    for (const KandaoDevice &d : m_kandaoFound) {
        QAction *a = menu.addAction(describe(d));
        connect(a, &QAction::triggered, this, [choose, d]() { choose(d); });
    }
    m_kandaoFindLabel->setText(QStringLiteral("Se encontraron %1 Kandao: elegi una.").arg(m_kandaoFound.size()));
    menu.exec(m_kandaoFindBtn->mapToGlobal(QPoint(0, m_kandaoFindBtn->height())));
}

void PtzDockWidget::onKandaoSourceDemand(bool demanded)
{
    const bool operatorLive = m_kandaoLiveCheck && m_kandaoLiveCheck->isChecked();
    if (demanded && !m_kandao.isLiveRunning()) {
        m_kandaoLiveForSource = true;
        m_kandao.startLive();
        if (m_statusLabel) {
            m_statusLabel->setText(QStringLiteral("Kandao 360° en vivo para la fuente panoramica (%1)")
                                       .arg(m_kandao.settings().baseUrl));
        }
    } else if (!demanded && m_kandaoLiveForSource && !operatorLive) {
        m_kandaoLiveForSource = false;
        m_kandao.stopLive();
    }
}

void PtzDockWidget::onAssistModeChanged(int index)
{
    KandaoSettings ks = m_kandao.settings();
    ks.assistMode = static_cast<KandaoAssistMode>(std::clamp(index, 0, 2));
    m_kandao.setSettings(ks);
    m_kandao.saveSettingsToFile(kandaoConfigFilePath());
    if (ks.assistMode != KandaoAssistMode::Assisted) {
        m_audioSuggestBtn->setVisible(false);
    }
}

void PtzDockWidget::onKandaoLivePanoramaReady(const QImage &pano)
{
    if (!m_kandaoLiveCheck || !m_kandaoLiveCheck->isChecked() || pano.isNull()) return;
    m_kandaoLivePanoramaImage = pano;
    PanoramaMeta meta;
    meta.width = pano.width();
    meta.height = pano.height();
    meta.panMin = -1.0;
    meta.panMax = 1.0;
    meta.tiltMin = -0.5;
    meta.tiltMax = 0.5;
    m_panoramaView->setPanorama(pano, meta);
    if (m_bigPanoramaView) {
        m_bigPanoramaView->setKandaoLiveMode(true);
        m_bigPanoramaView->setAudioZones(m_kandao.settings().zones, m_kandao.settings().calibration.yawOffsetDeg);
        m_bigPanoramaView->setPanorama(pano, meta);
    }
}

void PtzDockWidget::onKandaoAudioUpdated(const KandaoAudioEvent &ev)
{
    m_lastKandaoAudio = ev;
    ObsWebSocketBridge::instance().emitKandaoAudioEvent(ev);
    // Same mapping as the DOA drawn on the panorama: the reference dock follows the speaker.
    KandaoPanoramaHub::instance().publishSpeaker(m_kandao.stitcher().angleDegToNormX(ev.angleDeg), ev.angleDeg,
                                                 ev.speaking, ev.level);
    m_panoramaView->setAudioDoa(ev.angleDeg, ev.speaking, m_suggestedZoneId);
    if (m_bigPanoramaView) {
        m_bigPanoramaView->setAudioDoa(ev.angleDeg, ev.speaking, m_suggestedZoneId);
    }
}

void PtzDockWidget::onKandaoZoneSuggested(const KandaoAudioZone &zone)
{
    m_suggestedZoneId = zone.id;
    m_audioSuggestBtn->setText(QStringLiteral("Voz en %1 — Ir ahora").arg(zone.name));
    m_audioSuggestBtn->setVisible(true);
}

void PtzDockWidget::onKandaoZoneTriggered(const KandaoAudioZone &zone)
{
    m_suggestedZoneId = zone.id;
    if (KandaoPanoramaHub::instance().followSpeakerActive()) {
        // The reference dock aims at the speaker's face: a preset now would fight it.
        if (m_statusLabel) {
            m_statusLabel->setText(QStringLiteral("Zona '%1': sin mover (\"Seguir a quien habla\" esta activo en la "
                                                  "camara de referencia)").arg(zone.name));
        }
        return;
    }
    triggerZonePreset(zone);
}

void PtzDockWidget::onAudioZoneClicked(const QString &zoneId)
{
    for (const auto &z : m_kandao.settings().zones) {
        if (z.id == zoneId) {
            triggerZonePreset(z);
            break;
        }
    }
}

void PtzDockWidget::triggerZonePreset(const KandaoAudioZone &zone)
{
    if (!zone.targetCameraUuid.isEmpty()) {
        selectCameraBySourceUuid(zone.targetCameraUuid);
    }
    if (!zone.targetPresetId.isEmpty()) {
        onPanoramaPresetPinClicked(zone.targetPresetId);
        if (m_statusLabel) {
            m_statusLabel->setText(QStringLiteral("Zona '%1' -> Preset %2").arg(zone.name, zone.targetPresetId));
        }
    } else if (m_statusLabel) {
        m_statusLabel->setText(QStringLiteral("Zona '%1' sin preset asignado (configuralo en ⚙ Configurar)").arg(zone.name));
    }
    m_audioSuggestBtn->setVisible(false);
}

void PtzDockWidget::onApplyKandaoSettingsClicked()
{
    KandaoSettings ks = m_kandao.settings();
    ks.baseUrl = m_kandaoUrlEdit->text().trimmed();
    ks.camLeftId = m_kandaoCamLeftEdit->text().trimmed();
    ks.camRightId = m_kandaoCamRightEdit->text().trimmed();
    ks.calibration.cropTop = m_kandaoCropTopSpin->value();
    ks.calibration.cropBottom = m_kandaoCropBottomSpin->value();
    ks.calibration.fovDeg = m_kandaoFovSpin->value();
    ks.calibration.yawOffsetDeg = m_kandaoYawSpin->value();
    if (m_kandaoRadiusSpin) {
        ks.calibration.r1 = m_kandaoRadiusSpin->value();
        ks.calibration.r2 = m_kandaoRadiusSpin->value();
    }
    ks.holdMs = m_kandaoHoldSpin->value();
    ks.cooldownMs = m_kandaoCooldownSpin->value();
    ks.calibration.sanitize();
    m_kandao.setSettings(ks);
    m_kandao.saveSettingsToFile(kandaoConfigFilePath());
    m_panoramaView->setAudioZones(ks.zones, ks.calibration.yawOffsetDeg);
    if (m_kandao.isLiveRunning()) { // the operator's live or a panorama source's
        m_kandao.stopLive();
        m_kandao.startLive();
    }
    if (m_statusLabel) {
        m_statusLabel->setText(QStringLiteral("Configuracion Kandao guardada."));
    }
}

QImage PtzDockWidget::currentDisplayedPanorama(PanoramaMeta &metaOut, bool &isKandaoLiveOut) const
{
    isKandaoLiveOut = (m_kandaoLiveCheck && m_kandaoLiveCheck->isChecked() && !m_kandaoLivePanoramaImage.isNull());
    if (isKandaoLiveOut) {
        metaOut.width = m_kandaoLivePanoramaImage.width();
        metaOut.height = m_kandaoLivePanoramaImage.height();
        metaOut.panMin = -1.0;
        metaOut.panMax = 1.0;
        metaOut.tiltMin = -0.5;
        metaOut.tiltMax = 0.5;
        return m_kandaoLivePanoramaImage;
    }
    metaOut = m_activeProfile.panorama;
    return m_activePanoramaImage;
}

QJsonObject PtzDockWidget::kandaoStatusJson() const
{
    QJsonObject o = m_kandao.settings().toJson();
    o.insert(QStringLiteral("liveRunning"), m_kandao.isLiveRunning());
    o.insert(QStringLiteral("lastAudioAngleDeg"), m_lastKandaoAudio.angleDeg);
    o.insert(QStringLiteral("speaking"), m_lastKandaoAudio.speaking);
    o.insert(QStringLiteral("matchedZoneId"), m_lastKandaoAudio.matchedZoneId);
    return o;
}

void PtzDockWidget::moveAbsoluteFromExternal(double pan, double tilt, double zoom)
{
    if (zoom >= 0.0) {
        onPanoramaAreaSelected(pan, tilt, zoom, QRectF());
    } else {
        onPanoramaPointClicked(pan, tilt);
    }
}

void PtzDockWidget::triggerHomeFromExternal()
{
    onHomeClicked();
}

void PtzDockWidget::triggerStopFromExternal()
{
    sendStop();
}

void PtzDockWidget::gotoPresetByIdFromExternal(const QString &presetId)
{
    onPanoramaPresetPinClicked(presetId);
}

void PtzDockWidget::setAssistModeFromExternal(int modeIndex)
{
    if (m_assistModeCombo) {
        m_assistModeCombo->setCurrentIndex(std::clamp(modeIndex, 0, 2));
    } else {
        onAssistModeChanged(modeIndex);
    }
}

QPushButton *PtzDockWidget::makeMoveButton(const QString &text, double zoomDir)
{
    auto *btn = new QPushButton(text, m_controlsContainer);
    btn->setAutoRepeat(false);
    btn->setMinimumHeight(30);

    connect(btn, &QPushButton::pressed, this, [this, zoomDir]() {
        m_btnZoomDir = zoomDir;
        updateContinuousMotion(true);
    });
    connect(btn, &QPushButton::released, this, [this]() {
        m_btnZoomDir = 0.0;
        updateContinuousMotion(true);
    });
    return btn;
}

void PtzDockWidget::reloadCameras()
{
    const QString prevId = m_cameraCombo->currentData().toString();
    const QVector<PtzCameraEntry> cams = DeviceRegistry::instance().cameras();

    m_cameraCombo->blockSignals(true);
    m_cameraCombo->clear();

    int restoreIdx = 0;
    for (int i = 0; i < static_cast<int>(cams.size()); ++i) {
        const PtzCameraEntry &cam = cams.at(i);
        const QString label = cam.sourceName.isEmpty() ? cam.deviceName : cam.sourceName;
        m_cameraCombo->addItem(label, cam.sourceUuid);
        if (cam.sourceUuid == prevId) {
            restoreIdx = i;
        }
    }

    if (!cams.isEmpty()) {
        m_cameraCombo->setCurrentIndex(restoreIdx);
    }
    m_cameraCombo->blockSignals(false);

    const bool hasCams = !cams.isEmpty();
    setControlsEnabled(hasCams);
    if (hasCams) {
        onCameraSelectionChanged();
    } else {
        m_activeProfile = CameraPtzProfile{};
        m_activePanoramaImage = QImage();
        m_hasCurrentPos = false;
        m_hasTarget = false;
        syncPanoramaViews();
        if (m_visualPresetsList) {
            m_visualPresetsList->clear();
        }
        m_presetsList->clear();
        m_statusLabel->clear();
        m_coordsLabel->setText(QStringLiteral("Pos: --"));
    }
}

void PtzDockWidget::setControlsEnabled(bool enabled)
{
    m_emptyLabel->setVisible(!enabled);
    m_controlsContainer->setVisible(enabled);
    m_cameraCombo->setEnabled(enabled);
    m_homeBtn->setEnabled(enabled);
    m_refreshPosBtn->setEnabled(enabled);
}

bool PtzDockWidget::currentCamera(PtzCameraEntry &out) const
{
    const QString id = m_cameraCombo->currentData().toString();
    if (id.isEmpty()) {
        return false;
    }
    return DeviceRegistry::instance().cameraById(id, out);
}

void PtzDockWidget::onCameraSelectionChanged()
{
    if (m_scanner.isRunning()) {
        m_scanner.cancelScan();
    }
    m_hasCurrentPos = false;
    m_hasTarget = false;
    m_coordsLabel->setText(QStringLiteral("Pos: --"));

    loadCurrentCameraProfile();
    onLoadPresetsClicked();
    queryCurrentStatus();
}

void PtzDockWidget::loadCurrentCameraProfile()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }

    m_activeProfile = CameraPtzProfile{};
    m_activePanoramaImage = QImage();

    const bool loaded = m_store.loadProfile(
        cam.cameraKey, cam.fallbackHostKey, m_activeProfile, m_activePanoramaImage);

    if (!loaded || m_activeProfile.cameraKey.isEmpty()) {
        m_activeProfile.cameraKey = cam.cameraKey;
    }
    m_activeProfile.cameraName = cam.deviceName.isEmpty() ? cam.sourceName : cam.deviceName;
    if (!cam.manufacturer.isEmpty()) {
        m_activeProfile.manufacturer = cam.manufacturer;
    }
    if (!cam.model.isEmpty()) {
        m_activeProfile.model = cam.model;
    }
    if (!cam.serialNumber.isEmpty()) {
        m_activeProfile.serialNumber = cam.serialNumber;
    }
    m_activeProfile.deviceServiceUrl = cam.deviceServiceUrl;
    m_activeProfile.ptzServiceUrl = cam.ptzServiceUrl;
    m_activeFov = refcam::FovModel();
    m_refStore.loadFovModel(cam.cameraKey, cam.fallbackHostKey, m_activeFov);

    if (m_invertPanCheck && m_invertTiltCheck) {
        m_invertPanCheck->blockSignals(true);
        m_invertTiltCheck->blockSignals(true);
        m_invertPanCheck->setChecked(m_activeProfile.invertPan);
        m_invertTiltCheck->setChecked(m_activeProfile.invertTilt);
        m_invertPanCheck->blockSignals(false);
        m_invertTiltCheck->blockSignals(false);
    }
    if (m_maxOpticalZoomSpin) {
        m_maxOpticalZoomSpin->blockSignals(true);
        m_maxOpticalZoomSpin->setValue(std::clamp(m_activeProfile.maxOpticalZoom, 2.0, 40.0));
        m_maxOpticalZoomSpin->blockSignals(false);
    }
    m_hasTarget = false;
    m_hasTargetBox = false;

    refreshVisualPresetsList();
    syncPanoramaViews();
}

void PtzDockWidget::refreshVisualPresetsList()
{
    if (!m_visualPresetsList) {
        return;
    }
    const QString prevSelectedId =
        m_visualPresetsList->currentItem()
            ? m_visualPresetsList->currentItem()->data(Qt::UserRole).toString()
            : QString();

    m_visualPresetsList->clear();
    for (int i = 0; i < static_cast<int>(m_activeProfile.savedPresets.size()); ++i) {
        const SavedPtzPreset &p = m_activeProfile.savedPresets.at(i);
        const QImage thumb =
            m_store.loadPresetThumbnail(m_activeProfile.cameraKey, p.thumbnailFile);
        const QString displayText = QStringLiteral("%1. %2").arg(i + 1).arg(p.name);

        auto *item = new QListWidgetItem(makeThumbnailIcon(thumb), displayText, m_visualPresetsList);
        item->setData(Qt::UserRole, p.id);
        item->setToolTip(
            p.hasPosition
                ? QStringLiteral("%1\nPan: %2  Tilt: %3  Zoom: %4")
                      .arg(p.name)
                      .arg(p.pan, 0, 'f', 2)
                      .arg(p.tilt, 0, 'f', 2)
                      .arg(p.zoom, 0, 'f', 2)
                : p.name);
        if (p.id == prevSelectedId) {
            m_visualPresetsList->setCurrentItem(item);
        }
    }

    syncPanoramaViews();
}

void PtzDockWidget::syncPanoramaViews()
{
    const auto applyToView = [this](PanoramaViewWidget *view) {
        if (!view) {
            return;
        }
        view->setMaxOpticalZoom(m_activeProfile.maxOpticalZoom);
        view->setFovModel(m_activeFov);
        if (!m_activePanoramaImage.isNull() && m_activeProfile.panorama.isValid()) {
            view->setPanorama(m_activePanoramaImage, m_activeProfile.panorama);
        } else {
            view->clearPanorama();
        }
        view->setSavedPresets(m_activeProfile.savedPresets);
        view->setCurrentPosition(m_currentPos, m_hasCurrentPos);
        view->setTargetPosition(m_targetPan, m_targetTilt, m_hasTarget);
        view->setTargetBox(m_targetBoxImage, m_hasTargetBox);
    };

    applyToView(m_panoramaView);
    if (m_bigPanoramaView) {
        applyToView(m_bigPanoramaView.data());
    }
}

void PtzDockWidget::selectCameraBySourceUuid(const QString &sourceUuid)
{
    if (sourceUuid.isEmpty() || m_scanner.isRunning()) {
        return;
    }

    auto findIndex = [this, &sourceUuid]() -> int {
        for (int i = 0; i < m_cameraCombo->count(); ++i) {
            if (m_cameraCombo->itemData(i).toString() == sourceUuid) {
                return i;
            }
        }
        return -1;
    };

    int idx = findIndex();
    if (idx < 0) {
        reloadCameras();
        idx = findIndex();
    }
    if (idx >= 0 && m_cameraCombo->currentIndex() != idx) {
        m_cameraCombo->setCurrentIndex(idx);
    }
}

void PtzDockWidget::onActiveSourceChanged(const QString &sourceKey)
{
    if (!m_followSceneCheck->isChecked() || sourceKey.isEmpty() || m_scanner.isRunning()) {
        return;
    }

    PtzCameraEntry entry;
    if (!DeviceRegistry::instance().cameraById(sourceKey, entry) &&
        !DeviceRegistry::instance().findBySourceName(sourceKey, entry)) {
        return;
    }

    for (int i = 0; i < m_cameraCombo->count(); ++i) {
        if (m_cameraCombo->itemData(i).toString() == entry.sourceUuid) {
            if (m_cameraCombo->currentIndex() != i) {
                m_cameraCombo->setCurrentIndex(i);
            }
            break;
        }
    }
}

void PtzDockWidget::onSpeedChanged(int value)
{
    m_speedValueLabel->setText(QStringLiteral("%1%").arg(value));
}

void PtzDockWidget::onHomeClicked()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }
    const bool useDigital = (cam.ptzServiceUrl == QLatin1String("digital://eptz")) ||
                            (m_digitalPtzCheck && m_digitalPtzCheck->isChecked());
    if (useDigital) {
        m_digitalPtzTimer.stop();
        m_dptzPanVel = m_dptzTiltVel = m_dptzZoomVel = 0.0;
        if (obs_source_t *src = obs_get_source_by_uuid(cam.sourceUuid.toUtf8().constData())) {
            if (obs_data_t *st = obs_source_get_settings(src)) {
                obs_data_set_double(st, "dptz_zoom", 1.0);
                obs_data_set_double(st, "dptz_pan", 0.0);
                obs_data_set_double(st, "dptz_tilt", 0.0);
                obs_source_update(src, st);
                obs_data_release(st);
            }
            obs_source_release(src);
        }
        m_statusLabel->setText(QStringLiteral("PTZ Digital centrado (1.00x)."));
        if (m_coordsLabel) {
            m_coordsLabel->setText(QStringLiteral("ePTZ P:0.00 T:0.00 Z:1.00x"));
        }
        return;
    }
    m_statusLabel->setText(QStringLiteral("Moviendo a Home..."));
    QPointer<PtzDockWidget> self(this);
    m_client.gotoHome(cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password,
                      cam.clockOffsetSecs,
                      [self](bool ok, const QString &err) {
                          if (!self) {
                              return;
                          }
                          self->m_statusLabel->setText(
                              ok ? QStringLiteral("Posicion Home enviada.")
                                 : QStringLiteral("Home fallo: %1").arg(err));
                          if (ok) {
                              self->scheduleStatusRefresh();
                          }
                      });
}

void PtzDockWidget::onRefreshPositionClicked()
{
    queryCurrentStatus();
}

void PtzDockWidget::scheduleStatusRefresh()
{
    m_movingPollCount = 0;
    m_statusRefreshTimer1.start();
    m_statusRefreshTimer2.start();
}

void PtzDockWidget::queryCurrentStatus()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam) || m_scanner.isRunning()) {
        return;
    }

    const QString camUuid = cam.sourceUuid;
    QPointer<PtzDockWidget> self(this);
    m_client.getPtzStatus(
        cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
        [self, camUuid](bool ok, const PtzStatus &st, const QString &) {
            if (!self) {
                return;
            }
            PtzCameraEntry curCam;
            if (!self->currentCamera(curCam) || curCam.sourceUuid != camUuid) {
                return;
            }
            if (ok && st.valid && st.position.hasPanTilt) {
                self->m_currentPos = st.position;
                self->m_hasCurrentPos = true;
                self->m_coordsLabel->setText(formatPtzSummary(st.position, true));
                self->syncPanoramaViews();
                if ((st.panTiltMoving || st.zoomMoving) && self->m_movingPollCount < 8) {
                    ++self->m_movingPollCount;
                    QTimer::singleShot(500, self.data(), &PtzDockWidget::queryCurrentStatus);
                }
            }
        });
}

void PtzDockWidget::onCapturePanoramaClicked()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }

    PanoramaScanDialog dlg(&m_client, cam, m_activeProfile.invertPan, m_activeProfile.invertTilt,
                           FrameCaptureMode::AutoOnvifThenObs, this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const PanoramaScanSettings scanCfg = dlg.settings();
    if (m_invertPanCheck && m_invertTiltCheck) {
        m_invertPanCheck->blockSignals(true);
        m_invertTiltCheck->blockSignals(true);
        m_invertPanCheck->setChecked(scanCfg.invertPan);
        m_invertTiltCheck->setChecked(scanCfg.invertTilt);
        m_invertPanCheck->blockSignals(false);
        m_invertTiltCheck->blockSignals(false);
    }
    m_activeProfile.invertPan = scanCfg.invertPan;
    m_activeProfile.invertTilt = scanCfg.invertTilt;
    m_store.saveProfile(m_activeProfile);

    m_scanProgress->setRange(0, std::max(1, scanCfg.cols * scanCfg.rows));
    m_scanProgress->setValue(0);
    m_scanThumbLabel->clear();
    m_scanStatusLabel->setText(QStringLiteral("Iniciando captura..."));
    m_scanPanel->setVisible(true);
    m_capturePanoBtn->setEnabled(false);

    m_scanner.setKnownFovModel(m_activeFov);
    m_scanner.startScan(cam, scanCfg);
}

void PtzDockWidget::onCancelScanClicked()
{
    m_scanner.cancelScan();
}

void PtzDockWidget::onScanProgress(int completed,
                                   int total,
                                   const QString &statusText,
                                   const QImage &lastTile)
{
    m_scanProgress->setRange(0, std::max(1, total));
    m_scanProgress->setValue(completed);
    m_scanStatusLabel->setText(statusText);
    if (!lastTile.isNull()) {
        m_scanThumbLabel->setPixmap(QPixmap::fromImage(
            lastTile.scaled(64, 36, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
    }
}

void PtzDockWidget::onScanFinished(bool ok,
                                   const QImage &panorama,
                                   const PanoramaMeta &meta,
                                   const QString &error)
{
    m_scanPanel->setVisible(false);
    m_capturePanoBtn->setEnabled(true);

    if (!ok || panorama.isNull()) {
        m_statusLabel->setText(QStringLiteral("Panoramica fallo: %1").arg(error));
        return;
    }

    m_activePanoramaImage = panorama;
    m_hasTarget = false;
    m_hasTargetBox = false;
    // The scanner measures which way the image moves and fixes the axis directions itself.
    m_activeProfile.invertPan = meta.invertPan;
    m_activeProfile.invertTilt = meta.invertTilt;
    if (m_invertPanCheck && m_invertTiltCheck) {
        m_invertPanCheck->blockSignals(true);
        m_invertTiltCheck->blockSignals(true);
        m_invertPanCheck->setChecked(meta.invertPan);
        m_invertTiltCheck->setChecked(meta.invertTilt);
        m_invertPanCheck->blockSignals(false);
        m_invertTiltCheck->blockSignals(false);
    }
    if (!m_store.savePanorama(m_activeProfile, panorama, meta)) {
        m_statusLabel->setText(QStringLiteral("Panoramica creada, pero fallo el guardado en disco."));
    } else if (meta.scaleSource == QStringLiteral("assumed")) {
        m_statusLabel->setText(
            QStringLiteral("Panoramica guardada, pero las fotos no se solapan y no se pudo medir el campo de "
                           "vision: el clic sera aproximado. Usa mas columnas/filas o una zona con textura."));
    } else {
        m_statusLabel->setText(
            QStringLiteral("Panoramica guardada (%1x%2 px, escala %3).")
                .arg(panorama.width())
                .arg(panorama.height())
                .arg(meta.scaleSource == QStringLiteral("measured") ? QStringLiteral("medida")
                                                                     : QStringLiteral("por solapamiento")));
    }
    syncPanoramaViews();
    scheduleStatusRefresh();
}

void PtzDockWidget::onScanCancelled()
{
    m_scanPanel->setVisible(false);
    m_capturePanoBtn->setEnabled(true);
    m_statusLabel->setText(QStringLiteral("Captura de panoramica cancelada."));
}

void PtzDockWidget::onPanoramaPointClicked(double pan, double tilt)
{
    PtzCameraEntry cam;
    if (!currentCamera(cam) || m_scanner.isRunning()) {
        return;
    }

    m_targetPan = pan;
    m_targetTilt = tilt;
    m_hasTarget = true;
    m_hasTargetBox = false;
    syncPanoramaViews();

    const bool useZoom = m_hasCurrentPos && m_currentPos.hasZoom;
    const double targetZoom = useZoom ? m_currentPos.zoom : m_activeProfile.panorama.scanZoom;
    m_statusLabel->setText(
        QStringLiteral("Moviendo a P=%1, T=%2...").arg(pan, 0, 'f', 2).arg(tilt, 0, 'f', 2));

    QPointer<PtzDockWidget> self(this);
    m_client.absoluteMove(
        cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
        pan, tilt, targetZoom, useZoom, 0.85,
        [self, cam, pan, tilt](bool ok, const QString &err) {
            if (!self) {
                return;
            }
            if (!ok) {
                self->m_client.absoluteMove(
                    cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password,
                    cam.clockOffsetSecs, pan, tilt, 0.0, false, 0.85,
                    [self, err](bool ok2, const QString &err2) {
                        if (!self) {
                            return;
                        }
                        self->m_statusLabel->setText(
                            ok2 ? QStringLiteral("Camara movida al punto.")
                                : QStringLiteral("AbsoluteMove fallo: %1")
                                      .arg(err2.isEmpty() ? err : err2));
                        if (ok2) {
                            self->scheduleStatusRefresh();
                        }
                    });
                return;
            }
            self->m_statusLabel->setText(QStringLiteral("Camara movida al punto."));
            self->scheduleStatusRefresh();
        });
}

void PtzDockWidget::onPanoramaPresetPinClicked(const QString &presetId)
{
    for (const SavedPtzPreset &p : m_activeProfile.savedPresets) {
        if (p.id == presetId) {
            recallSavedPreset(p);
            return;
        }
    }
}

void PtzDockWidget::onPanoramaAreaSelected(double pan,
                                           double tilt,
                                           double zoom,
                                           const QRectF &imageRect)
{
    PtzCameraEntry cam;
    if (!currentCamera(cam) || m_scanner.isRunning()) {
        return;
    }

    m_targetPan = pan;
    m_targetTilt = tilt;
    m_hasTarget = true;
    m_targetBoxImage = imageRect;
    m_hasTargetBox = true;
    syncPanoramaViews();

    m_statusLabel->setText(
        QStringLiteral("Encuadrando cuadro: P=%1, T=%2, Z=%3...")
            .arg(pan, 0, 'f', 2)
            .arg(tilt, 0, 'f', 2)
            .arg(zoom, 0, 'f', 2));

    QPointer<PtzDockWidget> self(this);
    m_client.absoluteMove(
        cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
        pan, tilt, zoom, true, 0.85,
        [self, cam, pan, tilt](bool ok, const QString &err) {
            if (!self) {
                return;
            }
            if (!ok) {
                self->m_client.absoluteMove(
                    cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password,
                    cam.clockOffsetSecs, pan, tilt, 0.0, false, 0.85,
                    [self, err](bool ok2, const QString &err2) {
                        if (!self) {
                            return;
                        }
                        self->m_statusLabel->setText(
                            ok2 ? QStringLiteral("Camara movida al centro del cuadro (sin zoom absoluto).")
                                : QStringLiteral("AbsoluteMove fallo: %1")
                                      .arg(err2.isEmpty() ? err : err2));
                        if (ok2) {
                            self->scheduleStatusRefresh();
                        }
                    });
                return;
            }
            self->m_statusLabel->setText(QStringLiteral("Camara encuadrada al cuadro (P/T/Z)."));
            self->scheduleStatusRefresh();
        });
}

void PtzDockWidget::onMaxOpticalZoomChanged(double value)
{
    m_activeProfile.maxOpticalZoom = std::clamp(value, 2.0, 40.0);
    if (!m_activeProfile.cameraKey.isEmpty()) {
        m_store.saveProfile(m_activeProfile);
    }
    syncPanoramaViews();
}

void PtzDockWidget::onPanoramaZoomRequested(int deltaSteps)
{
    PtzCameraEntry cam;
    if (!currentCamera(cam) || m_scanner.isRunning()) {
        return;
    }
    const double dir = (deltaSteps >= 0) ? 0.5 : -0.5;
    sendMove(0.0, 0.0, dir);
    m_wheelStopTimer.start();
}

void PtzDockWidget::onOpenBigPanoramaClicked()
{
    if (m_bigViewDialog) {
        m_bigViewDialog->show();
        m_bigViewDialog->raise();
        m_bigViewDialog->activateWindow();
        syncPanoramaViews();
        return;
    }

    auto *dlg = new QDialog(this);
    dlg->setWindowTitle(QStringLiteral("Mapa Panoramico PTZ"));
    dlg->resize(920, 520);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);

    auto *layout = new QVBoxLayout(dlg);
    auto *bigView = new PanoramaViewWidget(dlg);
    bigView->setMinimumHeight(340);
    layout->addWidget(bigView, 1);

    auto *bar = new QHBoxLayout();
    auto *saveBtn = new QPushButton(QStringLiteral("Guardar punto actual"), dlg);
    auto *homeBtn = new QPushButton(QStringLiteral("Home"), dlg);
    auto *zoomOutBtn = new QPushButton(QStringLiteral("Zoom -"), dlg);
    auto *zoomInBtn = new QPushButton(QStringLiteral("Zoom +"), dlg);
    auto *closeBtn = new QPushButton(QStringLiteral("Cerrar"), dlg);
    bar->addWidget(saveBtn);
    bar->addWidget(homeBtn);
    bar->addStretch();
    bar->addWidget(zoomOutBtn);
    bar->addWidget(zoomInBtn);
    bar->addWidget(closeBtn);
    layout->addLayout(bar);

    connect(bigView, &PanoramaViewWidget::pointClicked,
            this, &PtzDockWidget::onPanoramaPointClicked);
    connect(bigView, &PanoramaViewWidget::areaSelected,
            this, &PtzDockWidget::onPanoramaAreaSelected);
    connect(bigView, &PanoramaViewWidget::presetPinClicked,
            this, &PtzDockWidget::onPanoramaPresetPinClicked);
    connect(bigView, &PanoramaViewWidget::savePresetRequested,
            this, &PtzDockWidget::onSaveVisualPresetClicked);
    connect(bigView, &PanoramaViewWidget::zoomRequested,
            this, &PtzDockWidget::onPanoramaZoomRequested);

    connect(saveBtn, &QPushButton::clicked, this, &PtzDockWidget::onSaveVisualPresetClicked);
    connect(homeBtn, &QPushButton::clicked, this, &PtzDockWidget::onHomeClicked);
    connect(zoomOutBtn, &QPushButton::pressed, this, [this]() {
        m_btnZoomDir = -1.0;
        updateContinuousMotion(true);
    });
    connect(zoomOutBtn, &QPushButton::released, this, [this]() {
        m_btnZoomDir = 0.0;
        updateContinuousMotion(true);
    });
    connect(zoomInBtn, &QPushButton::pressed, this, [this]() {
        m_btnZoomDir = 1.0;
        updateContinuousMotion(true);
    });
    connect(zoomInBtn, &QPushButton::released, this, [this]() {
        m_btnZoomDir = 0.0;
        updateContinuousMotion(true);
    });
    connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::close);

    m_bigViewDialog = dlg;
    m_bigPanoramaView = bigView;
    syncPanoramaViews();
    dlg->show();
}

void PtzDockWidget::onVirtualJoystickMoved(double x, double y)
{
    m_vJoyPan = x;
    m_vJoyTilt = y;
    updateContinuousMotion(false);
}

void PtzDockWidget::onVirtualJoystickReleased()
{
    m_vJoyPan = 0.0;
    m_vJoyTilt = 0.0;
    updateContinuousMotion(true);
}

void PtzDockWidget::onRefreshJoysticksClicked()
{
    if (!m_joystickCombo) {
        return;
    }
    const QString prevId = m_joystickCombo->currentData().toString();
    const QVector<JoystickDeviceInfo> devs = m_joystick.enumerateDevices();

    m_joystickCombo->blockSignals(true);
    m_joystickCombo->clear();
    m_joystickCombo->addItem(QStringLiteral("Desactivado"), QString());
    m_joystickCombo->addItem(QStringLiteral("Auto (primer joystick/gamepad)"), QStringLiteral("auto"));
    for (const JoystickDeviceInfo &d : devs) {
        m_joystickCombo->addItem(d.name, d.id);
    }
    const int restoreIdx = m_joystickCombo->findData(prevId);
    m_joystickCombo->setCurrentIndex(restoreIdx >= 0 ? restoreIdx : 0);
    m_joystickCombo->blockSignals(false);
    onJoystickDeviceChanged();
}

void PtzDockWidget::onJoystickDeviceChanged()
{
    if (!m_joystickCombo) {
        return;
    }
    m_joystick.setSelectedDeviceId(m_joystickCombo->currentData().toString());
}

void PtzDockWidget::onPhysicalJoystickAxis(double pan, double tilt, double zoom)
{
    m_pJoyPan = pan;
    m_pJoyTilt = tilt;
    m_pJoyZoom = zoom;
    updateContinuousMotion(false);
}

void PtzDockWidget::onPhysicalJoystickPreset(int index)
{
    if (index >= 0 && index < static_cast<int>(m_activeProfile.savedPresets.size())) {
        recallSavedPreset(m_activeProfile.savedPresets.at(index));
    }
}

void PtzDockWidget::onInvertAxisToggled()
{
    m_activeProfile.invertPan = m_invertPanCheck->isChecked();
    m_activeProfile.invertTilt = m_invertTiltCheck->isChecked();
    m_store.saveProfile(m_activeProfile);
}

void PtzDockWidget::updateContinuousMotion(bool forceImmediate)
{
    if (m_scanner.isRunning()) {
        return;
    }

    const double pan = std::clamp(m_vJoyPan + m_pJoyPan, -1.0, 1.0);
    const double tilt = std::clamp(m_vJoyTilt + m_pJoyTilt, -1.0, 1.0);
    const double zoom = std::clamp(m_pJoyZoom + m_btnZoomDir, -1.0, 1.0);
    const bool moving = (std::abs(pan) > 1e-3) || (std::abs(tilt) > 1e-3) ||
                        (std::abs(zoom) > 1e-3);

    if (!moving) {
        if (m_isMovingContinuous) {
            m_isMovingContinuous = false;
            sendStop();
            scheduleStatusRefresh();
        }
        return;
    }

    if (!forceImmediate && m_isMovingContinuous && m_moveThrottleTimer.isValid() &&
        m_moveThrottleTimer.elapsed() < kContinuousMoveThrottleMs) {
        return;
    }

    m_isMovingContinuous = true;
    m_moveThrottleTimer.restart();
    sendMove(pan, tilt, zoom);
}

void PtzDockWidget::sendMove(double panDir, double tiltDir, double zoomDir)
{
    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }

    const double speed = static_cast<double>(m_speedSlider->value()) / 100.0;
    const double panSign = (m_invertPanCheck && m_invertPanCheck->isChecked()) ? -1.0 : 1.0;
    const double tiltSign = (m_invertTiltCheck && m_invertTiltCheck->isChecked()) ? -1.0 : 1.0;

    const bool useDigital = (cam.ptzServiceUrl == QLatin1String("digital://eptz")) ||
                            (m_digitalPtzCheck && m_digitalPtzCheck->isChecked());
    if (useDigital) {
        m_dptzPanVel = panDir * speed * panSign;
        m_dptzTiltVel = tiltDir * speed * tiltSign;
        m_dptzZoomVel = zoomDir * speed;
        if (!m_digitalPtzTimer.isActive()) {
            m_digitalPtzTimer.start();
        }
        return;
    }

    QPointer<PtzDockWidget> self(this);
    m_client.continuousMove(
        cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
        panDir * speed * panSign, tiltDir * speed * tiltSign, zoomDir * speed,
        [self](bool ok, const QString &err) {
            if (!self) {
                return;
            }
            if (!ok) {
                self->m_statusLabel->setText(QStringLiteral("PTZ: %1").arg(err));
            }
        });
}

void PtzDockWidget::sendStop()
{
    m_dptzPanVel = m_dptzTiltVel = m_dptzZoomVel = 0.0;
    m_digitalPtzTimer.stop();

    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }
    const bool useDigital = (cam.ptzServiceUrl == QLatin1String("digital://eptz")) ||
                            (m_digitalPtzCheck && m_digitalPtzCheck->isChecked());
    if (useDigital) {
        return;
    }
    m_client.stopPtz(cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password,
                     cam.clockOffsetSecs, nullptr);
}

void PtzDockWidget::captureCurrentFrameForCamera(const PtzCameraEntry &cam,
                                                 std::function<void(const QImage &)> cb)
{
    if (!cb) {
        return;
    }
    QPointer<PtzDockWidget> self(this);
    auto obsFallback = [self, sourceUuid = cam.sourceUuid, cb]() {
        if (!self) {
            return;
        }
        captureObsSourceFrameAsync(sourceUuid, self.data(), cb);
    };

    if (!cam.snapshotUri.trimmed().isEmpty()) {
        m_client.fetchSnapshotToCallback(
            cam.snapshotUri, cam.username, cam.password,
            [self, obsFallback, cb](bool ok, const QImage &image, const QString &) {
                if (!self) {
                    return;
                }
                if (ok && !image.isNull()) {
                    cb(image);
                } else {
                    obsFallback();
                }
            });
        return;
    }

    obsFallback();
}

void PtzDockWidget::onSaveVisualPresetClicked()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam) || m_scanner.isRunning()) {
        return;
    }

    bool okInput = false;
    const QString defaultName =
        QStringLiteral("Vista %1").arg(m_activeProfile.savedPresets.size() + 1);
    const QString name = QInputDialog::getText(
        this, QStringLiteral("Guardar preset visual PTZ"),
        QStringLiteral("Nombre de la vista:"), QLineEdit::Normal, defaultName, &okInput);
    if (!okInput || name.trimmed().isEmpty()) {
        return;
    }

    const QString trimmedName = name.trimmed();
    m_statusLabel->setText(QStringLiteral("Capturando posicion e imagen para '%1'...").arg(trimmedName));

    QPointer<PtzDockWidget> self(this);
    m_client.getPtzStatus(
        cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
        [self, cam, trimmedName](bool okStatus, const PtzStatus &st, const QString &) {
            if (!self) {
                return;
            }
            self->captureCurrentFrameForCamera(
                cam,
                [self, cam, trimmedName, okStatus, st](const QImage &img) {
                    if (!self) {
                        return;
                    }
                    PtzCameraEntry curCam;
                    if (!self->currentCamera(curCam) || curCam.sourceUuid != cam.sourceUuid) {
                        return;
                    }

                    SavedPtzPreset preset;
                    preset.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                    preset.name = trimmedName;
                    preset.createdAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                    if (okStatus && st.valid && st.position.hasPanTilt) {
                        preset.hasPosition = true;
                        preset.pan = st.position.pan;
                        preset.tilt = st.position.tilt;
                        preset.zoom = st.position.hasZoom ? st.position.zoom : 0.0;
                    } else if (self->m_hasCurrentPos) {
                        preset.hasPosition = true;
                        preset.pan = self->m_currentPos.pan;
                        preset.tilt = self->m_currentPos.tilt;
                        preset.zoom = self->m_currentPos.zoom;
                    }
                    if (!img.isNull()) {
                        preset.thumbnailFile = self->m_store.savePresetThumbnail(
                            self->m_activeProfile.cameraKey, preset.id, img);
                    }

                    self->m_activeProfile.savedPresets.push_back(preset);
                    self->m_store.saveProfile(self->m_activeProfile);
                    self->refreshVisualPresetsList();
                    self->m_statusLabel->setText(
                        QStringLiteral("Vista '%1' guardada.").arg(trimmedName));
                });
        });
}

void PtzDockWidget::onGotoVisualPresetClicked()
{
    if (!m_visualPresetsList) {
        return;
    }
    QListWidgetItem *item = m_visualPresetsList->currentItem();
    if (!item) {
        return;
    }
    const QString id = item->data(Qt::UserRole).toString();
    for (const SavedPtzPreset &p : m_activeProfile.savedPresets) {
        if (p.id == id) {
            recallSavedPreset(p);
            return;
        }
    }
}

void PtzDockWidget::recallSavedPreset(const SavedPtzPreset &preset)
{
    PtzCameraEntry cam;
    if (!currentCamera(cam) || m_scanner.isRunning()) {
        return;
    }

    if (preset.hasPosition) {
        m_targetPan = preset.pan;
        m_targetTilt = preset.tilt;
        m_hasTarget = true;
        syncPanoramaViews();

        m_statusLabel->setText(QStringLiteral("Yendo a '%1'...").arg(preset.name));
        QPointer<PtzDockWidget> self(this);
        m_client.absoluteMove(
            cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password,
            cam.clockOffsetSecs, preset.pan, preset.tilt, preset.zoom, true, 0.85,
            [self, cam, preset](bool ok, const QString &err) {
                if (!self) {
                    return;
                }
                if (ok) {
                    self->m_statusLabel->setText(
                        QStringLiteral("Preset '%1' aplicado.").arg(preset.name));
                    self->scheduleStatusRefresh();
                    return;
                }
                if (!preset.cameraPresetToken.isEmpty()) {
                    self->m_client.gotoPreset(
                        cam.ptzServiceUrl, cam.profileToken, preset.cameraPresetToken,
                        cam.username, cam.password, cam.clockOffsetSecs,
                        [self, preset](bool ok2, const QString &err2) {
                            if (!self) {
                                return;
                            }
                            self->m_statusLabel->setText(
                                ok2 ? QStringLiteral("Preset '%1' aplicado.").arg(preset.name)
                                    : QStringLiteral("Error al ir a '%1': %2")
                                          .arg(preset.name, err2));
                            if (ok2) {
                                self->scheduleStatusRefresh();
                            }
                        });
                    return;
                }
                self->m_statusLabel->setText(
                    QStringLiteral("Error al mover a '%1': %2").arg(preset.name, err));
            });
        return;
    }

    if (!preset.cameraPresetToken.isEmpty()) {
        m_statusLabel->setText(QStringLiteral("Yendo a '%1'...").arg(preset.name));
        QPointer<PtzDockWidget> self(this);
        m_client.gotoPreset(
            cam.ptzServiceUrl, cam.profileToken, preset.cameraPresetToken,
            cam.username, cam.password, cam.clockOffsetSecs,
            [self, preset](bool ok, const QString &err) {
                if (!self) {
                    return;
                }
                self->m_statusLabel->setText(
                    ok ? QStringLiteral("Preset '%1' aplicado.").arg(preset.name)
                       : QStringLiteral("Error al ir a '%1': %2").arg(preset.name, err));
                if (ok) {
                    self->scheduleStatusRefresh();
                }
            });
    }
}

void PtzDockWidget::onUpdateVisualPresetPhotoClicked()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam) || !m_visualPresetsList) {
        return;
    }
    QListWidgetItem *item = m_visualPresetsList->currentItem();
    if (!item) {
        return;
    }
    const QString id = item->data(Qt::UserRole).toString();
    m_statusLabel->setText(QStringLiteral("Actualizando miniatura..."));

    QPointer<PtzDockWidget> self(this);
    captureCurrentFrameForCamera(
        cam,
        [self, cam, id](const QImage &img) {
            if (!self || img.isNull()) {
                if (self) {
                    self->m_statusLabel->setText(QStringLiteral("No se pudo capturar miniatura."));
                }
                return;
            }
            for (SavedPtzPreset &p : self->m_activeProfile.savedPresets) {
                if (p.id == id) {
                    p.thumbnailFile = self->m_store.savePresetThumbnail(
                        self->m_activeProfile.cameraKey, p.id, img);
                    self->m_store.saveProfile(self->m_activeProfile);
                    self->refreshVisualPresetsList();
                    self->m_statusLabel->setText(QStringLiteral("Miniatura actualizada."));
                    return;
                }
            }
        });
}

void PtzDockWidget::onRenameVisualPresetClicked()
{
    if (!m_visualPresetsList) {
        return;
    }
    QListWidgetItem *item = m_visualPresetsList->currentItem();
    if (!item) {
        return;
    }
    const QString id = item->data(Qt::UserRole).toString();
    for (SavedPtzPreset &p : m_activeProfile.savedPresets) {
        if (p.id == id) {
            bool ok = false;
            const QString nextName = QInputDialog::getText(
                this, QStringLiteral("Renombrar vista"),
                QStringLiteral("Nuevo nombre:"), QLineEdit::Normal, p.name, &ok);
            if (ok && !nextName.trimmed().isEmpty()) {
                p.name = nextName.trimmed();
                m_store.saveProfile(m_activeProfile);
                refreshVisualPresetsList();
            }
            return;
        }
    }
}

void PtzDockWidget::onDeleteVisualPresetClicked()
{
    if (!m_visualPresetsList) {
        return;
    }
    QListWidgetItem *item = m_visualPresetsList->currentItem();
    if (!item) {
        return;
    }
    const QString id = item->data(Qt::UserRole).toString();
    for (int i = 0; i < static_cast<int>(m_activeProfile.savedPresets.size()); ++i) {
        if (m_activeProfile.savedPresets.at(i).id == id) {
            m_store.removePresetThumbnail(
                m_activeProfile.cameraKey, m_activeProfile.savedPresets.at(i).thumbnailFile);
            m_activeProfile.savedPresets.removeAt(i);
            m_store.saveProfile(m_activeProfile);
            refreshVisualPresetsList();
            m_statusLabel->setText(QStringLiteral("Vista eliminada."));
            return;
        }
    }
}

void PtzDockWidget::onLoadPresetsClicked()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }

    m_statusLabel->setText(QStringLiteral("Cargando presets..."));
    QPointer<PtzDockWidget> self(this);
    m_client.getPresets(
        cam.ptzServiceUrl, cam.profileToken, cam.username, cam.password, cam.clockOffsetSecs,
        [self](bool ok, const QVector<PtzPreset> &presets, const QString &err) {
            if (!self) {
                return;
            }
            self->m_presetsList->clear();
            if (!ok) {
                self->m_statusLabel->setText(QStringLiteral("Presets ONVIF: %1").arg(err));
                return;
            }
            for (const PtzPreset &p : presets) {
                auto *item = new QListWidgetItem(p.name, self->m_presetsList);
                item->setData(Qt::UserRole, p.token);
            }
            self->m_statusLabel->setText(
                QStringLiteral("%1 preset(s) ONVIF cargado(s).").arg(presets.size()));
        });
}

void PtzDockWidget::onGotoPresetClicked()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }
    QListWidgetItem *item = m_presetsList->currentItem();
    if (!item) {
        return;
    }

    const QString token = item->data(Qt::UserRole).toString();
    m_statusLabel->setText(QStringLiteral("Yendo a '%1'...").arg(item->text()));
    QPointer<PtzDockWidget> self(this);
    m_client.gotoPreset(
        cam.ptzServiceUrl, cam.profileToken, token, cam.username, cam.password, cam.clockOffsetSecs,
        [self](bool ok, const QString &err) {
            if (!self) {
                return;
            }
            self->m_statusLabel->setText(
                ok ? QStringLiteral("Preset aplicado.")
                   : QStringLiteral("Error al ir al preset: %1").arg(err));
            if (ok) {
                self->scheduleStatusRefresh();
            }
        });
}

void PtzDockWidget::onSavePresetClicked()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }

    bool okInput = false;
    const QString name = QInputDialog::getText(
        this, QStringLiteral("Guardar preset ONVIF"),
        QStringLiteral("Nombre del preset:"), QLineEdit::Normal, QString(), &okInput);
    if (!okInput || name.trimmed().isEmpty()) {
        return;
    }

    QPointer<PtzDockWidget> self(this);
    m_client.setPreset(
        cam.ptzServiceUrl, cam.profileToken, name.trimmed(), cam.username, cam.password,
        cam.clockOffsetSecs,
        [self](bool ok, const QString &err) {
            if (!self) {
                return;
            }
            if (ok) {
                self->m_statusLabel->setText(QStringLiteral("Preset guardado."));
                QTimer::singleShot(300, self.data(), &PtzDockWidget::onLoadPresetsClicked);
            } else {
                self->m_statusLabel->setText(
                    QStringLiteral("Error guardando preset: %1").arg(err));
            }
        });
}

void PtzDockWidget::onRemovePresetClicked()
{
    PtzCameraEntry cam;
    if (!currentCamera(cam)) {
        return;
    }
    QListWidgetItem *item = m_presetsList->currentItem();
    if (!item) {
        return;
    }

    const QString token = item->data(Qt::UserRole).toString();
    QPointer<PtzDockWidget> self(this);
    m_client.removePreset(
        cam.ptzServiceUrl, cam.profileToken, token, cam.username, cam.password, cam.clockOffsetSecs,
        [self](bool ok, const QString &err) {
            if (!self) {
                return;
            }
            if (ok) {
                self->m_statusLabel->setText(QStringLiteral("Preset eliminado."));
                QTimer::singleShot(300, self.data(), &PtzDockWidget::onLoadPresetsClicked);
            } else {
                self->m_statusLabel->setText(
                    QStringLiteral("Error borrando preset: %1").arg(err));
            }
        });
}

} // namespace netdev
