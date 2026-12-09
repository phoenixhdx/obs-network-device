#include "ui/sync-analyzer-dialog.hpp"

#include "core/kandao-panorama-hub.hpp"
#include "ui/ui-icons.hpp"

#include <obs.h>

#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace netdev {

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

SyncAnalyzerDialog::SyncAnalyzerDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Sincronización A/V y Tiempos RTSP (NTP / RTCP)"));
    resize(980, 520);

    auto *root = new QVBoxLayout(this);
    root->setSpacing(10);

    // Cartel obligatorio de advertencia NTP
    auto *ntpBanner = new QFrame(this);
    ntpBanner->setFrameShape(QFrame::StyledPanel);
    ntpBanner->setStyleSheet(QStringLiteral(
        "QFrame { background-color: #3a2b0c; border: 1px solid #d4a017; border-radius: 6px; padding: 8px; }"
        "QLabel { color: #ffe8a3; background: transparent; border: none; }"));
    auto *bannerLayout = new QVBoxLayout(ntpBanner);
    bannerLayout->setContentsMargins(10, 8, 10, 8);
    auto *bannerTitle = new QLabel(
        QStringLiteral("<b>⚠️ Requisito importante: Sincronización NTP</b><br>"
                       "Para que la auto-sincronización por timestamps RTCP/NTP sea precisa, asegurate de que "
                       "<b>todos los dispositivos</b> (Kandao Meeting Pro, PhoenixHDX, cámaras ONVIF y esta PC) "
                       "estén sincronizados al <b>mismo servidor NTP</b>. Si un equipo no tiene RTCP/NTP o querés "
                       "ajustar a ojo/oído, usá los botones <b>-50 / -10 / 0 / +10 / +50 ms</b> de cada canal."),
        ntpBanner);
    bannerTitle->setWordWrap(true);
    bannerLayout->addWidget(bannerTitle);
    root->addWidget(ntpBanner);

    // Barra de acciones principales
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(6);
    m_analyzeBtn = new QPushButton(ui::makeIcon(ui::IconKind::Sync), QStringLiteral("Analizar tiempos (RTCP/NTP)"), this);
    m_analyzeBtn->setToolTip(QStringLiteral(
        "Sondea durante ~2.4 s todas las fuentes RTSP de video y audio leyendo RTCP Sender Reports (NTP 64-bit)."));
    m_autoSyncBtn = new QPushButton(ui::makeIcon(ui::IconKind::Magic), QStringLiteral("Auto-sincronizar todo"), this);
    m_autoSyncBtn->setToolTip(QStringLiteral(
        "Alinea automáticamente las fuentes con RTCP/NTP agregando Render Delay (video) y Sync Offset (audio) "
        "respecto a la fuente más lenta."));
    m_autoSyncBtn->setEnabled(false);

    m_resetBtn = new QPushButton(ui::makeIcon(ui::IconKind::Reset), QStringLiteral("Restablecer offsets (0 ms)"), this);
    m_resetBtn->setToolTip(QStringLiteral("Pone todos los retardos de video y offsets de audio en 0 ms."));

    m_refreshBtn = new QPushButton(ui::makeIcon(ui::IconKind::Refresh), QStringLiteral("Actualizar fuentes"), this);
    m_refreshBtn->setToolTip(QStringLiteral("Vuelve a leer la lista de fuentes activas de OBS."));

    topBar->addWidget(m_analyzeBtn);
    topBar->addWidget(m_autoSyncBtn);
    topBar->addWidget(m_resetBtn);
    topBar->addStretch();
    topBar->addWidget(m_refreshBtn);
    root->addLayout(topBar);

    // Tabla de canales
    m_table = new QTableWidget(0, 7, this);
    m_table->setHorizontalHeaderLabels({
        QStringLiteral("Fuente OBS"),
        QStringLiteral("Tipo"),
        QStringLiteral("Estado RTCP / NTP"),
        QStringLiteral("Δ Tiempo (ms)"),
        QStringLiteral("FPS / Jitter"),
        QStringLiteral("Offset OBS"),
        QStringLiteral("Ajuste manual (adelantar / retrasar)"),
    });
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    root->addWidget(m_table, 1);

    // Estado inferior
    auto *bottomBar = new QHBoxLayout();
    m_statusLabel = new QLabel(QStringLiteral("Listo. Hacé clic en «Analizar tiempos» para medir RTCP/NTP."), this);
    m_statusLabel->setWordWrap(true);
    auto *closeBtn = new QPushButton(ui::makeIcon(ui::IconKind::Close), QStringLiteral("Cerrar"), this);
    closeBtn->setToolTip(QStringLiteral("Cierra el analizador de sincronización A/V."));
    bottomBar->addWidget(m_statusLabel, 1);
    bottomBar->addWidget(closeBtn);
    root->addLayout(bottomBar);

    connect(m_analyzeBtn, &QPushButton::clicked, this, &SyncAnalyzerDialog::onAnalyzeClicked);
    connect(m_autoSyncBtn, &QPushButton::clicked, this, &SyncAnalyzerDialog::onAutoSyncClicked);
    connect(m_resetBtn, &QPushButton::clicked, this, &SyncAnalyzerDialog::onResetAllClicked);
    connect(m_refreshBtn, &QPushButton::clicked, this, &SyncAnalyzerDialog::refreshSources);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    connect(&m_analyzer, &RtspSyncAnalyzer::probeProgress, this, &SyncAnalyzerDialog::onProbeProgress);
    connect(&m_analyzer, &RtspSyncAnalyzer::probeFinished, this, &SyncAnalyzerDialog::onProbeFinished);

    refreshSources();
}

SyncAnalyzerDialog::~SyncAnalyzerDialog()
{
    m_analyzer.cancel();
}

void SyncAnalyzerDialog::refreshSources()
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
        QStringLiteral("%1 fuente(s) detectadas en OBS. Hacé clic en «Analizar tiempos» para medir RTCP/NTP.")
            .arg(m_rows.size()));
}

void SyncAnalyzerDialog::onAnalyzeClicked()
{
    if (m_rows.isEmpty()) {
        refreshSources();
    }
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

void SyncAnalyzerDialog::onProbeProgress(int completed, int total)
{
    m_statusLabel->setText(QStringLiteral("Analizando RTCP/NTP: %1 / %2 fuentes...").arg(completed).arg(total));
}

void SyncAnalyzerDialog::onProbeFinished(const QList<RtspSyncResult> &results)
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
            QStringLiteral("Análisis completado: %1 fuente(s) con RTCP/NTP válido. Podés pulsar «Auto-sincronizar todo» "
                           "o ajustar manualmente cada canal.")
                .arg(rtcpCount));
    } else if (rtcpCount == 1) {
        m_statusLabel->setText(
            QStringLiteral("Solo 1 fuente devolvió RTCP/NTP válido. Necesitás al menos 2 para auto-sincronizar, "
                           "o podés ajustar manualmente con los botones de cada canal."));
    } else {
        m_statusLabel->setText(
            QStringLiteral("No se recibieron RTCP Sender Reports con NTP. Verificá que las cámaras estén activas "
                           "o usá los botones manuales por canal."));
    }
}

void SyncAnalyzerDialog::onAutoSyncClicked()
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
        QStringLiteral("Auto-sincronización aplicada en %1 fuente(s). Si querés afinar ±10 ms, usá los botones manuales.")
            .arg(applied));
}

void SyncAnalyzerDialog::onResetAllClicked()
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

void SyncAnalyzerDialog::adjustChannelOffset(int rowIndex, int deltaMs, bool resetToZero)
{
    if (rowIndex < 0 || rowIndex >= m_rows.size()) {
        return;
    }
    ChannelRow &row = m_rows[rowIndex];
    bool clampedVideoAtZero = false;

    if (row.target.hasVideo && !row.target.hasAudio) {
        const int next = resetToZero ? 0 : (row.currentVideoDelayMs + deltaMs);
        if (next < 0) {
            clampedVideoAtZero = true;
        }
        const int clamped = std::clamp(next, 0, 500);
        applyVideoDelayMs(row.target.name, clamped);
        row.currentVideoDelayMs = readVideoDelayMs(row.target.name);
    } else if (row.target.hasAudio && !row.target.hasVideo) {
        const int next = resetToZero ? 0 : (row.currentAudioOffsetMs + deltaMs);
        const int clamped = std::clamp(next, -950, 2000);
        applyAudioOffsetMs(row.target.name, clamped);
        row.currentAudioOffsetMs = readAudioOffsetMs(row.target.name);
    } else {
        // Video + Audio en la misma fuente
        const int nextVid = resetToZero ? 0 : (row.currentVideoDelayMs + deltaMs);
        if (nextVid < 0) {
            clampedVideoAtZero = true;
        }
        const int clampedVid = std::clamp(nextVid, 0, 500);
        applyVideoDelayMs(row.target.name, clampedVid);
        row.currentVideoDelayMs = readVideoDelayMs(row.target.name);

        const int nextAud = resetToZero ? 0 : (row.currentAudioOffsetMs + deltaMs);
        const int clampedAud = std::clamp(nextAud, -950, 2000);
        applyAudioOffsetMs(row.target.name, clampedAud);
        row.currentAudioOffsetMs = readAudioOffsetMs(row.target.name);
    }

    rebuildTable();
    if (clampedVideoAtZero) {
        m_statusLabel->setText(
            QStringLiteral("«%1» ya está en 0 ms de retardo de video (no se puede adelantar más un video en vivo; "
                           "retrasá las demás fuentes con +10/+50 ms).")
                .arg(row.target.name));
    } else {
        m_statusLabel->setText(QStringLiteral("Offset actualizado en «%1».").arg(row.target.name));
    }
}

void SyncAnalyzerDialog::rebuildTable()
{
    m_table->setRowCount(m_rows.size());

    double maxLatMs = std::numeric_limits<double>::lowest();
    bool hasAnyLat = false;
    for (const ChannelRow &r : m_rows) {
        if (r.result.hasRtcpNtp) {
            hasAnyLat = true;
            maxLatMs = std::max(maxLatMs, r.result.avgLatencyMs);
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
                QStringLiteral("RTCP SRs: %1 | RTP frames: %2 | Drift RTCP/RTP: %3 ms | Reloj NTP crudo vs PC: %4 ms")
                    .arg(row.result.rtcpSrCount)
                    .arg(row.result.rtpFrameCount)
                    .arg(row.result.rtcpDriftMs, 0, 'f', 2)
                    .arg(row.result.avgLatencyMs, 0, 'f', 1));
        }
        m_table->setItem(i, 2, statusItem);

        QString deltaStr = QStringLiteral("—");
        if (row.result.hasRtcpNtp && hasAnyLat) {
            const int rec = row.result.recommendedDelayMs;
            deltaStr = (rec == 0)
                           ? QStringLiteral("Referencia (0 ms)")
                           : QStringLiteral("+%1 ms sugerido").arg(rec);
        }
        m_table->setItem(i, 3, new QTableWidgetItem(deltaStr));

        QString fpsStr = QStringLiteral("—");
        if (row.result.probed && row.result.fps > 0.1) {
            fpsStr = row.result.hasRtcpNtp
                         ? QStringLiteral("%1 fps · jitter %2 ms")
                               .arg(row.result.fps, 0, 'f', 1)
                               .arg(row.result.jitterMs, 0, 'f', 0)
                         : QStringLiteral("%1 fps").arg(row.result.fps, 0, 'f', 1);
        }
        m_table->setItem(i, 4, new QTableWidgetItem(fpsStr));

        QString curOffStr;
        if (row.target.hasVideo && row.target.hasAudio) {
            curOffStr = QStringLiteral("V: +%1 ms | A: %2%3 ms")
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

        // Botones manuales por canal: adelantar (-50, -10) / 0 / retrasar (+10, +50)
        auto *btnBox = new QWidget(m_table);
        auto *hl = new QHBoxLayout(btnBox);
        hl->setContentsMargins(4, 2, 4, 2);
        hl->setSpacing(4);

        auto addBtn = [&](const QString &label, const QString &tip, int delta, bool reset) {
            auto *b = new QPushButton(label, btnBox);
            b->setMaximumWidth(46);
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

int SyncAnalyzerDialog::readVideoDelayMs(const QString &sourceName)
{
    obs_source_t *src = findSourceByName(sourceName);
    if (!src) {
        return 0;
    }
    obs_source_t *filter = obs_source_get_filter_by_name(src, kSyncDelayFilterName);
    int ms = 0;
    if (filter) {
        obs_data_t *s = obs_source_get_settings(filter);
        if (s) {
            ms = static_cast<int>(obs_data_get_int(s, "delay_ms"));
            obs_data_release(s);
        }
        obs_source_release(filter);
    }
    obs_source_release(src);
    return ms;
}

bool SyncAnalyzerDialog::applyVideoDelayMs(const QString &sourceName, int delayMs)
{
    obs_source_t *src = findSourceByName(sourceName);
    if (!src) {
        return false;
    }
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
        obs_data_t *s = obs_source_get_settings(filter);
        if (s) {
            obs_data_set_int(s, "delay_ms", clamped);
            obs_source_update(filter, s);
            obs_data_release(s);
        }
        obs_source_release(filter);
    }
    obs_source_release(src);
    return true;
}

int SyncAnalyzerDialog::readAudioOffsetMs(const QString &sourceName)
{
    obs_source_t *src = findSourceByName(sourceName);
    if (!src) {
        return 0;
    }
    const int64_t ns = obs_source_get_sync_offset(src);
    obs_source_release(src);
    return static_cast<int>(std::llround(static_cast<double>(ns) / 1000000.0));
}

bool SyncAnalyzerDialog::applyAudioOffsetMs(const QString &sourceName, int offsetMs)
{
    obs_source_t *src = findSourceByName(sourceName);
    if (!src) {
        return false;
    }
    const int clamped = std::clamp(offsetMs, -950, 2000);
    obs_source_set_sync_offset(src, static_cast<int64_t>(clamped) * 1000000LL);
    obs_source_release(src);
    return true;
}

} // namespace netdev
