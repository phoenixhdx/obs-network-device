#include "ui/sync-analyzer-dialog.hpp"

#include "core/kandao-panorama-hub.hpp"
#include "core/sync-overlay-state.hpp"
#include "ui/ui-icons.hpp"

#include <obs.h>

#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QElapsedTimer>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace netdev {

class VisualMetronomeWidget : public QWidget {
    Q_OBJECT
public:
    explicit VisualMetronomeWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setMinimumHeight(180);
        m_timer.setInterval(16); // ~60 fps smooth sweep
        connect(&m_timer, &QTimer::timeout, this, &VisualMetronomeWidget::onTick);
    }

    void setBpm(int bpm) { m_bpm = std::clamp(bpm, 30, 240); }
    void setBeepEnabled(bool en) { m_beep = en; }
    bool isRunning() const { return m_running; }

    void start()
    {
        m_running = true;
        m_lastBeatIndex = -1;
        m_elapsed.start();
        m_timer.start();
        update();
    }

    void stop()
    {
        m_running = false;
        m_timer.stop();
        m_flashAlpha = 0.0;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRect r = rect();
        p.fillRect(r, QColor(15, 23, 42));

        // Flash background on beat
        if (m_flashAlpha > 0.01) {
            const bool accent = (m_beatInBar == 0);
            QColor flash = accent ? QColor(34, 197, 94) : QColor(56, 189, 248);
            flash.setAlphaF(m_flashAlpha * 0.65);
            p.fillRect(r, flash);
        }

        // Giant live HH:MM:SS.mmm clock
        const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"));
        QFont clockFont(QStringLiteral("Menlo"), std::max(18, r.height() / 7), QFont::Bold);
        clockFont.setStyleHint(QFont::Monospace);
        p.setFont(clockFont);
        p.setPen(QColor(248, 250, 252));
        p.drawText(QRect(0, 12, r.width(), r.height() / 3), Qt::AlignCenter, ts);

        // Sweeping bar track
        const int trackY = r.height() / 2 + 12;
        const int margin = 28;
        const int trackW = std::max(40, r.width() - margin * 2);
        const int centerX = r.width() / 2;

        p.setPen(QPen(QColor(71, 85, 105), 3));
        p.drawLine(margin, trackY, margin + trackW, trackY);

        // Center beat target line
        p.setPen(QPen(m_flashAlpha > 0.2 ? QColor(255, 255, 255) : QColor(250, 204, 21), 4));
        p.drawLine(centerX, trackY - 26, centerX, trackY + 26);

        // Sweeping indicator (crosses centerX exactly on every beat)
        const double xNorm = 0.5 + 0.48 * std::sin(m_phaseRad);
        const int dotX = margin + static_cast<int>(xNorm * trackW);
        p.setPen(Qt::NoPen);
        p.setBrush(m_flashAlpha > 0.25 ? QColor(255, 255, 255) : QColor(56, 189, 248));
        p.drawEllipse(QPoint(dotX, trackY), 14, 14);

        // Beat indicator dots (1..4)
        const int dotsY = r.height() - 28;
        for (int b = 0; b < 4; ++b) {
            const int bx = centerX - 54 + b * 36;
            const bool active = m_running && (m_beatInBar == b);
            p.setBrush(active ? (b == 0 ? QColor(34, 197, 94) : QColor(56, 189, 248)) : QColor(51, 65, 85));
            p.drawEllipse(QPoint(bx, dotsY), active ? 10 : 7, active ? 10 : 7);
        }
    }

private slots:
    void onTick()
    {
        if (!m_running) {
            return;
        }
        const double beatPeriodMs = 60000.0 / static_cast<double>(m_bpm);
        const double elapsedMs = static_cast<double>(m_elapsed.elapsed());
        const qint64 beatIdx = static_cast<qint64>(std::floor(elapsedMs / beatPeriodMs));
        const double frac = (elapsedMs - static_cast<double>(beatIdx) * beatPeriodMs) / beatPeriodMs;

        // Crosses center (sin == 0) at frac == 0
        m_phaseRad = ((beatIdx % 2 == 0) ? 1.0 : -1.0) * (frac * 3.14159265359);
        m_beatInBar = static_cast<int>(beatIdx % 4);
        m_flashAlpha = std::max(0.0, 1.0 - (frac * 5.0));

        if (beatIdx != m_lastBeatIndex) {
            m_lastBeatIndex = beatIdx;
            if (m_beep) {
                QApplication::beep();
            }
        }
        update();
    }

private:
    QTimer m_timer;
    QElapsedTimer m_elapsed;
    bool m_running = false;
    bool m_beep = true;
    int m_bpm = 60;
    qint64 m_lastBeatIndex = -1;
    int m_beatInBar = 0;
    double m_phaseRad = 0.0;
    double m_flashAlpha = 0.0;
};

namespace {

constexpr const char *kSyncDelayFilterName = "NetDev Sync Delay";
constexpr const char *kObsGpuDelayFilterId = "gpu_delay";

obs_source_t *findSourceByName(const QString &name)
{
    if (name.isEmpty()) {
        return nullptr;
    }
    return obs_get_source_by_name(name.toUtf8().constData());
}

QString extractRtspUrlForSource(obs_source_t *src, const QString &id)
{
    if (!src) {
        return {};
    }
    if (id == QLatin1String("kandao_panorama_source")) {
        const KandaoStreamConfig cfg = KandaoPanoramaHub::instance().streamConfig();
        return !cfg.rtspLeft.isEmpty() ? cfg.rtspLeft : cfg.rtspRight;
    }

    obs_data_t *settings = obs_source_get_settings(src);
    if (!settings) {
        return {};
    }
    QString url;
    if (id == QLatin1String("network_device_source")) {
        url = QString::fromUtf8(obs_data_get_string(settings, "rtsp_uri")).trimmed();
    } else if (id == QLatin1String("ffmpeg_source")) {
        const QString inp = QString::fromUtf8(obs_data_get_string(settings, "input")).trimmed();
        if (inp.startsWith(QLatin1String("rtsp://"), Qt::CaseInsensitive)) {
            url = inp;
        }
    }
    obs_data_release(settings);
    return url;
}

} // namespace

SyncAnalyzerWidget::SyncAnalyzerWidget(QWidget *parent)
    : QWidget(parent)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(8);

    // Cartel obligatorio de advertencia NTP
    auto *ntpBanner = new QFrame(this);
    ntpBanner->setFrameShape(QFrame::StyledPanel);
    ntpBanner->setStyleSheet(QStringLiteral(
        "QFrame { background-color: #3a2b0c; border: 1px solid #d4a017; border-radius: 6px; padding: 6px; }"
        "QLabel { color: #ffe8a3; background: transparent; border: none; }"));
    auto *bannerLayout = new QVBoxLayout(ntpBanner);
    bannerLayout->setContentsMargins(8, 6, 8, 6);
    auto *bannerTitle = new QLabel(
        QStringLiteral("<b>⚠️ Sincronización NTP requerida:</b> verificá que <b>todos los dispositivos</b> "
                       "(Kandao, PhoenixHDX, cámaras ONVIF y esta PC) usen el <b>mismo servidor NTP</b>. "
                       "También podés activar la marca de tiempo en video, usar el Metrónomo Gráfico y afinar "
                       "cada canal a mano con <b>-50 / -10 / 0 / +10 / +50 ms</b>."),
        ntpBanner);
    bannerTitle->setWordWrap(true);
    bannerLayout->addWidget(bannerTitle);
    root->addWidget(ntpBanner);

    auto *tabs = new QTabWidget(this);

    // ── Tab 1: Tiempos y Ajuste Manual ──
    auto *syncTab = new QWidget(tabs);
    auto *syncLay = new QVBoxLayout(syncTab);
    syncLay->setSpacing(8);

    auto *topBar1 = new QHBoxLayout();
    topBar1->setSpacing(6);
    m_analyzeBtn = new QPushButton(ui::makeIcon(ui::IconKind::Sync), QStringLiteral("Analizar (RTCP/NTP)"), syncTab);
    m_analyzeBtn->setToolTip(QStringLiteral(
        "Sondea durante ~2.4 s todas las fuentes RTSP leyendo RTCP Sender Reports (NTP 64-bit)."));
    m_autoSyncBtn = new QPushButton(ui::makeIcon(ui::IconKind::Magic), QStringLiteral("Auto-sincronizar"), syncTab);
    m_autoSyncBtn->setToolTip(QStringLiteral(
        "Alinea automáticamente todas las fuentes con RTCP/NTP agregando Render Delay (video) y Sync Offset (audio)."));
    m_autoSyncBtn->setEnabled(false);

    m_overlayBtn = new QPushButton(ui::makeIcon(ui::IconKind::Camera), QStringLiteral("Marca de tiempo: OFF"), syncTab);
    m_overlayBtn->setCheckable(true);
    m_overlayBtn->setChecked(isSyncTimecodeOverlayEnabled());
    m_overlayBtn->setToolTip(QStringLiteral(
        "Muestra u oculta una marca de tiempo en vivo (HH:MM:SS.mmm) sobre todos los videos del plugin en OBS."));

    topBar1->addWidget(m_analyzeBtn);
    topBar1->addWidget(m_autoSyncBtn);
    topBar1->addWidget(m_overlayBtn);
    topBar1->addStretch(1);
    syncLay->addLayout(topBar1);

    auto *topBar2 = new QHBoxLayout();
    topBar2->setSpacing(6);
    m_resetBtn = new QPushButton(ui::makeIcon(ui::IconKind::Reset), QStringLiteral("Restablecer offsets (0 ms)"), syncTab);
    m_resetBtn->setToolTip(QStringLiteral("Pone todos los retardos de video y offsets de audio en 0 ms."));
    m_refreshBtn = new QPushButton(ui::makeIcon(ui::IconKind::Refresh), QStringLiteral("Actualizar fuentes"), syncTab);
    m_refreshBtn->setToolTip(QStringLiteral("Vuelve a leer la lista de fuentes activas de OBS."));
    topBar2->addWidget(m_resetBtn);
    topBar2->addWidget(m_refreshBtn);
    topBar2->addStretch(1);
    syncLay->addLayout(topBar2);

    m_table = new QTableWidget(0, 7, syncTab);
    m_table->setHorizontalHeaderLabels({
        QStringLiteral("Fuente OBS"),
        QStringLiteral("Tipo"),
        QStringLiteral("Estado RTCP / NTP"),
        QStringLiteral("Δ Sugerido"),
        QStringLiteral("FPS / Jitter"),
        QStringLiteral("Offset OBS"),
        QStringLiteral("Ajuste manual (ms)"),
    });
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setStretchLastSection(true);
    for (int c = 0; c < 6; ++c) {
        m_table->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    }
    syncLay->addWidget(m_table, 1);

    m_statusLabel = new QLabel(QStringLiteral("Listo. Pulsá «Analizar (RTCP/NTP)» o ajustá manualmente cada canal."), syncTab);
    m_statusLabel->setWordWrap(true);
    syncLay->addWidget(m_statusLabel);

    tabs->addTab(syncTab, ui::makeIcon(ui::IconKind::Sync), QStringLiteral("Tiempos y Ajuste Manual"));

    // ── Tab 2: Metrónomo Gráfico ──
    auto *metroTab = new QWidget(tabs);
    auto *metroLay = new QVBoxLayout(metroTab);
    metroLay->setSpacing(8);

    auto *metroInfo = new QLabel(
        QStringLiteral("Apuntá tus cámaras a este metrónomo (o abrilo en ventana grande) y activá el sonido para "
                       "verificar visual y auditivamente el lipsync y la alineación entre cámaras al milisegundo."),
        metroTab);
    metroInfo->setWordWrap(true);
    metroInfo->setStyleSheet(QStringLiteral("color: #9ca3af;"));
    metroLay->addWidget(metroInfo);

    m_metronome = new VisualMetronomeWidget(metroTab);
    metroLay->addWidget(m_metronome, 1);

    auto *metroBar = new QHBoxLayout();
    metroBar->setSpacing(8);
    m_metroStartBtn = new QPushButton(ui::makeIcon(ui::IconKind::Play), QStringLiteral("Iniciar Metrónomo"), metroTab);
    m_metroStartBtn->setToolTip(QStringLiteral("Inicia o detiene el barrido visual y flash de pulso."));

    metroBar->addWidget(m_metroStartBtn);
    metroBar->addWidget(new QLabel(QStringLiteral("BPM:"), metroTab));
    m_metroBpmSpin = new QSpinBox(metroTab);
    m_metroBpmSpin->setRange(30, 240);
    m_metroBpmSpin->setValue(60);
    m_metroBpmSpin->setToolTip(QStringLiteral("Pulsos por minuto (60 BPM = 1 flash por segundo)."));
    metroBar->addWidget(m_metroBpmSpin);

    m_metroBeepCheck = new QCheckBox(QStringLiteral("Beep audible"), metroTab);
    m_metroBeepCheck->setChecked(true);
    m_metroBeepCheck->setToolTip(QStringLiteral("Emite un pitido en cada golpe para calibrar audio vs video."));
    metroBar->addWidget(m_metroBeepCheck);

    auto *popoutBtn = new QPushButton(ui::makeIcon(ui::IconKind::Panorama), QStringLiteral("Ventana grande"), metroTab);
    popoutBtn->setToolTip(QStringLiteral("Abre el metrónomo gráfico en una ventana grande para enfocar con las cámaras."));
    metroBar->addStretch(1);
    metroBar->addWidget(popoutBtn);
    metroLay->addLayout(metroBar);

    tabs->addTab(metroTab, ui::makeIcon(ui::IconKind::Play), QStringLiteral("Metrónomo Gráfico"));

    root->addWidget(tabs, 1);

    connect(m_analyzeBtn, &QPushButton::clicked, this, &SyncAnalyzerWidget::onAnalyzeClicked);
    connect(m_autoSyncBtn, &QPushButton::clicked, this, &SyncAnalyzerWidget::onAutoSyncClicked);
    connect(m_resetBtn, &QPushButton::clicked, this, &SyncAnalyzerWidget::onResetAllClicked);
    connect(m_refreshBtn, &QPushButton::clicked, this, &SyncAnalyzerWidget::refreshSources);
    connect(m_overlayBtn, &QPushButton::toggled, this, &SyncAnalyzerWidget::onOverlayToggled);

    connect(&m_analyzer, &RtspSyncAnalyzer::probeProgress, this, &SyncAnalyzerWidget::onProbeProgress);
    connect(&m_analyzer, &RtspSyncAnalyzer::probeFinished, this, &SyncAnalyzerWidget::onProbeFinished);

    connect(m_metroStartBtn, &QPushButton::clicked, this, [this]() {
        if (m_metronome->isRunning()) {
            m_metronome->stop();
            m_metroStartBtn->setText(QStringLiteral("Iniciar Metrónomo"));
        } else {
            m_metronome->setBpm(m_metroBpmSpin->value());
            m_metronome->setBeepEnabled(m_metroBeepCheck->isChecked());
            m_metronome->start();
            m_metroStartBtn->setText(QStringLiteral("Detener Metrónomo"));
        }
    });
    connect(m_metroBpmSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int bpm) {
        if (m_metronome) m_metronome->setBpm(bpm);
    });
    connect(m_metroBeepCheck, &QCheckBox::toggled, this, [this](bool en) {
        if (m_metronome) m_metronome->setBeepEnabled(en);
    });
    connect(popoutBtn, &QPushButton::clicked, this, [this]() {
        auto *dlg = new QDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowTitle(QStringLiteral("Metrónomo Gráfico de Sincronización A/V"));
        dlg->resize(820, 460);
        auto *l = new QVBoxLayout(dlg);
        auto *big = new VisualMetronomeWidget(dlg);
        big->setBpm(m_metroBpmSpin->value());
        big->setBeepEnabled(m_metroBeepCheck->isChecked());
        big->start();
        l->addWidget(big, 1);
        dlg->show();
    });

    onOverlayToggled(isSyncTimecodeOverlayEnabled());
    refreshSources();
}

SyncAnalyzerWidget::~SyncAnalyzerWidget()
{
    m_analyzer.cancel();
    if (m_metronome) {
        m_metronome->stop();
    }
}

void SyncAnalyzerWidget::onOverlayToggled(bool checked)
{
    setSyncTimecodeOverlayEnabled(checked);
    if (m_overlayBtn) {
        m_overlayBtn->setText(checked ? QStringLiteral("Marca de tiempo: ON") : QStringLiteral("Marca de tiempo: OFF"));
        m_overlayBtn->setStyleSheet(checked
                                        ? QStringLiteral("QPushButton { background-color: #166534; color: #ffffff; font-weight: bold; }")
                                        : QString());
    }
}

void SyncAnalyzerWidget::refreshSources()
{
    m_analyzer.cancel();
    m_rows.clear();

    struct EnumCtx {
        QList<ChannelRow> *rows = nullptr;
    };
    EnumCtx ctx{&m_rows};

    obs_enum_sources(
        [](void *param, obs_source_t *src) -> bool {
            auto *c = static_cast<EnumCtx *>(param);
            if (!src || obs_source_is_hidden(src)) {
                return true;
            }
            const uint32_t flags = obs_source_get_output_flags(src);
            const bool hasVideo = (flags & OBS_SOURCE_VIDEO) != 0;
            const bool hasAudio = (flags & OBS_SOURCE_AUDIO) != 0;
            if (!hasVideo && !hasAudio) {
                return true;
            }
            const QString id = QString::fromUtf8(obs_source_get_id(src));
            const QString name = QString::fromUtf8(obs_source_get_name(src));
            if (name.isEmpty()) {
                return true;
            }

            ChannelRow row;
            row.target.id = QString::fromUtf8(obs_source_get_uuid(src));
            row.target.name = name;
            row.target.kind = id;
            row.target.hasVideo = hasVideo;
            row.target.hasAudio = hasAudio;
            row.target.rtspUrl = extractRtspUrlForSource(src, id);

            row.result.id = row.target.id;
            row.result.name = name;
            row.result.kind = id;
            row.result.rtspUrl = row.target.rtspUrl;
            row.result.hasVideo = hasVideo;
            row.result.hasAudio = hasAudio;
            row.result.statusText =
                row.target.rtspUrl.isEmpty() ? QStringLiteral("Fuente local / sin RTSP") : QStringLiteral("Pendiente");

            row.currentVideoDelayMs = hasVideo ? readVideoDelayMs(name) : 0;
            row.currentAudioOffsetMs = hasAudio ? readAudioOffsetMs(name) : 0;
            c->rows->append(row);
            return true;
        },
        &ctx);

    rebuildTable();
    m_autoSyncBtn->setEnabled(false);
    m_statusLabel->setText(
        QStringLiteral("%1 fuente(s) detectadas en OBS. Pulsá «Analizar (RTCP/NTP)» o ajustá manualmente.")
            .arg(m_rows.size()));
}

void SyncAnalyzerWidget::onAnalyzeClicked()
{
    refreshSources();
    QList<RtspProbeTarget> targets;
    targets.reserve(m_rows.size());
    for (const ChannelRow &r : m_rows) {
        targets.append(r.target);
    }
    m_analyzeBtn->setEnabled(false);
    m_autoSyncBtn->setEnabled(false);
    m_statusLabel->setText(QStringLiteral("Analizando timestamps RTCP/NTP en %1 fuente(s) (~2.4 s)...")
                               .arg(targets.size()));
    m_analyzer.startProbe(targets, 2400);
}

void SyncAnalyzerWidget::onProbeProgress(int completed, int total)
{
    m_statusLabel->setText(QStringLiteral("Analizando RTCP/NTP: %1 / %2 fuentes...").arg(completed).arg(total));
}

void SyncAnalyzerWidget::onProbeFinished(const QList<RtspSyncResult> &results)
{
    m_analyzeBtn->setEnabled(true);
    int rtcpCount = 0;
    for (int i = 0; i < m_rows.size() && i < results.size(); ++i) {
        m_rows[i].result = results[i];
        m_rows[i].currentVideoDelayMs = m_rows[i].target.hasVideo ? readVideoDelayMs(m_rows[i].target.name) : 0;
        m_rows[i].currentAudioOffsetMs = m_rows[i].target.hasAudio ? readAudioOffsetMs(m_rows[i].target.name) : 0;
        if (results[i].hasRtcpNtp) {
            ++rtcpCount;
        }
    }
    rebuildTable();
    m_autoSyncBtn->setEnabled(rtcpCount >= 2);
    if (rtcpCount >= 2) {
        m_statusLabel->setText(
            QStringLiteral("Análisis completado: %1 fuente(s) con RTCP/NTP. Pulsá «Auto-sincronizar» o afiná a mano.")
                .arg(rtcpCount));
    } else {
        m_statusLabel->setText(
            QStringLiteral("Fuentes con RTCP/NTP: %1. Podés ajustar manualmente cada canal con los botones -50/-10/+10/+50 ms.")
                .arg(rtcpCount));
    }
}

void SyncAnalyzerWidget::onAutoSyncClicked()
{
    int applied = 0;
    for (ChannelRow &row : m_rows) {
        if (!row.result.hasRtcpNtp) {
            continue;
        }
        const int targetMs = row.result.recommendedDelayMs;
        if (row.target.hasVideo) {
            applyVideoDelayMs(row.target.name, targetMs);
            row.currentVideoDelayMs = readVideoDelayMs(row.target.name);
        }
        if (row.target.hasAudio) {
            applyAudioOffsetMs(row.target.name, targetMs);
            row.currentAudioOffsetMs = readAudioOffsetMs(row.target.name);
        }
        ++applied;
    }
    rebuildTable();
    m_statusLabel->setText(
        QStringLiteral("Auto-sincronización aplicada en %1 fuente(s). Afiná ±10/50 ms con el metrónomo si hace falta.")
            .arg(applied));
}

void SyncAnalyzerWidget::onResetAllClicked()
{
    for (ChannelRow &row : m_rows) {
        if (row.target.hasVideo) {
            applyVideoDelayMs(row.target.name, 0);
            row.currentVideoDelayMs = 0;
        }
        if (row.target.hasAudio) {
            applyAudioOffsetMs(row.target.name, 0);
            row.currentAudioOffsetMs = 0;
        }
    }
    rebuildTable();
    m_statusLabel->setText(QStringLiteral("Todos los retardos de video y offsets de audio fueron restablecidos a 0 ms."));
}

void SyncAnalyzerWidget::adjustChannelOffset(int rowIndex, int deltaMs, bool resetToZero)
{
    if (rowIndex < 0 || rowIndex >= m_rows.size()) {
        return;
    }
    ChannelRow &row = m_rows[rowIndex];
    bool clampedVideoAtZero = false;

    if (row.target.hasVideo && !row.target.hasAudio) {
        const int next = resetToZero ? 0 : (row.currentVideoDelayMs + deltaMs);
        if (next < 0) clampedVideoAtZero = true;
        applyVideoDelayMs(row.target.name, std::clamp(next, 0, 500));
        row.currentVideoDelayMs = readVideoDelayMs(row.target.name);
    } else if (row.target.hasAudio && !row.target.hasVideo) {
        const int next = resetToZero ? 0 : (row.currentAudioOffsetMs + deltaMs);
        applyAudioOffsetMs(row.target.name, std::clamp(next, -950, 2000));
        row.currentAudioOffsetMs = readAudioOffsetMs(row.target.name);
    } else {
        const int nextVid = resetToZero ? 0 : (row.currentVideoDelayMs + deltaMs);
        if (nextVid < 0) clampedVideoAtZero = true;
        applyVideoDelayMs(row.target.name, std::clamp(nextVid, 0, 500));
        row.currentVideoDelayMs = readVideoDelayMs(row.target.name);

        const int nextAud = resetToZero ? 0 : (row.currentAudioOffsetMs + deltaMs);
        applyAudioOffsetMs(row.target.name, std::clamp(nextAud, -950, 2000));
        row.currentAudioOffsetMs = readAudioOffsetMs(row.target.name);
    }

    rebuildTable();
    if (clampedVideoAtZero) {
        m_statusLabel->setText(
            QStringLiteral("«%1» ya está en 0 ms de video (retrasá las demás cámaras con +10/+50 ms).")
                .arg(row.target.name));
    } else {
        m_statusLabel->setText(QStringLiteral("Offset actualizado en «%1».").arg(row.target.name));
    }
}

void SyncAnalyzerWidget::rebuildTable()
{
    m_table->setRowCount(m_rows.size());

    bool hasAnyLat = false;
    for (const ChannelRow &r : m_rows) {
        if (r.result.hasRtcpNtp) {
            hasAnyLat = true;
            break;
        }
    }

    for (int i = 0; i < m_rows.size(); ++i) {
        const ChannelRow &row = m_rows[i];

        auto *nameItem = new QTableWidgetItem(row.target.name);
        nameItem->setToolTip(row.target.rtspUrl.isEmpty() ? row.target.kind : row.target.rtspUrl);
        m_table->setItem(i, 0, nameItem);

        QString typeStr;
        if (row.target.kind == QLatin1String("kandao_panorama_source")) {
            typeStr = QStringLiteral("Video 360° GPU");
        } else if (row.target.hasVideo && row.target.hasAudio) {
            typeStr = QStringLiteral("Video + Audio");
        } else if (row.target.hasVideo) {
            typeStr = QStringLiteral("Video");
        } else {
            typeStr = QStringLiteral("Audio");
        }
        m_table->setItem(i, 1, new QTableWidgetItem(typeStr));

        auto *statusItem = new QTableWidgetItem(row.result.statusText);
        if (row.result.hasRtcpNtp) {
            statusItem->setForeground(QColor(0x4c, 0xaf, 0x50));
            statusItem->setToolTip(
                QStringLiteral("RTCP SRs: %1 | RTP frames: %2 | Drift: %3 ms | NTP vs PC: %4 ms")
                    .arg(row.result.rtcpSrCount)
                    .arg(row.result.rtpFrameCount)
                    .arg(row.result.rtcpDriftMs, 0, 'f', 2)
                    .arg(row.result.avgLatencyMs, 0, 'f', 1));
        }
        m_table->setItem(i, 2, statusItem);

        QString deltaStr = QStringLiteral("—");
        if (row.result.hasRtcpNtp && hasAnyLat) {
            const int rec = row.result.recommendedDelayMs;
            deltaStr = (rec == 0) ? QStringLiteral("Ref (0 ms)") : QStringLiteral("+%1 ms").arg(rec);
        }
        m_table->setItem(i, 3, new QTableWidgetItem(deltaStr));

        QString fpsStr = QStringLiteral("—");
        if (row.result.probed && row.result.fps > 0.1) {
            fpsStr = row.result.hasRtcpNtp
                         ? QStringLiteral("%1 fps · ±%2 ms")
                               .arg(row.result.fps, 0, 'f', 1)
                               .arg(row.result.jitterMs, 0, 'f', 0)
                         : QStringLiteral("%1 fps").arg(row.result.fps, 0, 'f', 1);
        }
        m_table->setItem(i, 4, new QTableWidgetItem(fpsStr));

        QString curOffStr;
        if (row.target.hasVideo && row.target.hasAudio) {
            curOffStr = QStringLiteral("V:+%1 | A:%2%3 ms")
                            .arg(row.currentVideoDelayMs)
                            .arg(row.currentAudioOffsetMs >= 0 ? QStringLiteral("+") : QString())
                            .arg(row.currentAudioOffsetMs);
        } else if (row.target.hasVideo) {
            curOffStr = QStringLiteral("+%1 ms").arg(row.currentVideoDelayMs);
        } else {
            curOffStr = QStringLiteral("%1%2 ms")
                            .arg(row.currentAudioOffsetMs >= 0 ? QStringLiteral("+") : QString())
                            .arg(row.currentAudioOffsetMs);
        }
        m_table->setItem(i, 5, new QTableWidgetItem(curOffStr));

        auto *btnBox = new QWidget(m_table);
        auto *hl = new QHBoxLayout(btnBox);
        hl->setContentsMargins(2, 2, 2, 2);
        hl->setSpacing(3);

        auto addBtn = [&](const QString &label, const QString &tip, int delta, bool reset) {
            auto *b = new QPushButton(label, btnBox);
            b->setMaximumWidth(42);
            b->setToolTip(tip);
            connect(b, &QPushButton::clicked, this, [this, i, delta, reset]() {
                adjustChannelOffset(i, delta, reset);
            });
            hl->addWidget(b);
        };

        addBtn(QStringLiteral("-50"), QStringLiteral("Adelantar 50 ms"), -50, false);
        addBtn(QStringLiteral("-10"), QStringLiteral("Adelantar 10 ms"), -10, false);
        addBtn(QStringLiteral("0"), QStringLiteral("Restablecer a 0 ms"), 0, true);
        addBtn(QStringLiteral("+10"), QStringLiteral("Retrasar 10 ms"), 10, false);
        addBtn(QStringLiteral("+50"), QStringLiteral("Retrasar 50 ms"), 50, false);
        hl->addStretch();

        m_table->setCellWidget(i, 6, btnBox);
        m_table->setRowHeight(i, 34);
    }
}

int SyncAnalyzerWidget::readVideoDelayMs(const QString &sourceName)
{
    obs_source_t *src = findSourceByName(sourceName);
    if (!src) return 0;
    obs_source_t *filter = obs_source_get_filter_by_name(src, kSyncDelayFilterName);
    int ms = 0;
    if (filter) {
        if (obs_data_t *s = obs_source_get_settings(filter)) {
            ms = static_cast<int>(obs_data_get_int(s, "delay_ms"));
            obs_data_release(s);
        }
        obs_source_release(filter);
    }
    obs_source_release(src);
    return ms;
}

bool SyncAnalyzerWidget::applyVideoDelayMs(const QString &sourceName, int delayMs)
{
    obs_source_t *src = findSourceByName(sourceName);
    if (!src) return false;
    const int clamped = std::clamp(delayMs, 0, 500);
    obs_source_t *filter = obs_source_get_filter_by_name(src, kSyncDelayFilterName);

    if (clamped <= 0) {
        if (filter) {
            obs_source_filter_remove(src, filter);
            obs_source_release(filter);
        }
        obs_source_release(src);
        return true;
    }

    if (!filter) {
        obs_data_t *s = obs_data_create();
        obs_data_set_int(s, "delay_ms", clamped);
        filter = obs_source_create(kObsGpuDelayFilterId, kSyncDelayFilterName, s, nullptr);
        obs_data_release(s);
        if (filter) {
            obs_source_filter_add(src, filter);
            obs_source_release(filter);
        }
    } else {
        if (obs_data_t *s = obs_source_get_settings(filter)) {
            obs_data_set_int(s, "delay_ms", clamped);
            obs_source_update(filter, s);
            obs_data_release(s);
        }
        obs_source_release(filter);
    }
    obs_source_release(src);
    return true;
}

int SyncAnalyzerWidget::readAudioOffsetMs(const QString &sourceName)
{
    obs_source_t *src = findSourceByName(sourceName);
    if (!src) return 0;
    const int64_t ns = obs_source_get_sync_offset(src);
    obs_source_release(src);
    return static_cast<int>(std::llround(static_cast<double>(ns) / 1000000.0));
}

bool SyncAnalyzerWidget::applyAudioOffsetMs(const QString &sourceName, int offsetMs)
{
    obs_source_t *src = findSourceByName(sourceName);
    if (!src) return false;
    const int clamped = std::clamp(offsetMs, -950, 2000);
    obs_source_set_sync_offset(src, static_cast<int64_t>(clamped) * 1000000LL);
    obs_source_release(src);
    return true;
}

} // namespace netdev

#include "sync-analyzer-dialog.moc"
