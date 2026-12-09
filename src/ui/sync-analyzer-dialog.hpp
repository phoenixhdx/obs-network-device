#pragma once

#include "core/rtsp-sync-analyzer.hpp"

#include <QList>
#include <QWidget>

class QCheckBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace netdev {

class VisualMetronomeWidget;

/**
 * Panel dockeable de OBS para analisis de tiempos A/V (RTCP SR / NTP),
 * marca de tiempo en vivo sobre videos, metronomo grafico/audible y ajuste manual por canal.
 */
class SyncAnalyzerWidget : public QWidget {
    Q_OBJECT
public:
    explicit SyncAnalyzerWidget(QWidget *parent = nullptr);
    ~SyncAnalyzerWidget() override;

    void refreshSources();

private slots:
    void onAnalyzeClicked();
    void onAutoSyncClicked();
    void onResetAllClicked();
    void onOverlayToggled(bool checked);
    void onProbeProgress(int completed, int total);
    void onProbeFinished(const QList<netdev::RtspSyncResult> &results);

private:
    struct ChannelRow {
        RtspProbeTarget target;
        RtspSyncResult result;
        int currentVideoDelayMs = 0;
        int currentAudioOffsetMs = 0;
    };

    void rebuildTable();
    void adjustChannelOffset(int rowIndex, int deltaMs, bool resetToZero);
    static int readVideoDelayMs(const QString &sourceName);
    static bool applyVideoDelayMs(const QString &sourceName, int delayMs);
    static int readAudioOffsetMs(const QString &sourceName);
    static bool applyAudioOffsetMs(const QString &sourceName, int offsetMs);

    RtspSyncAnalyzer m_analyzer;
    QList<ChannelRow> m_rows;

    QTableWidget *m_table = nullptr;
    QPushButton *m_analyzeBtn = nullptr;
    QPushButton *m_autoSyncBtn = nullptr;
    QPushButton *m_overlayBtn = nullptr;
    QPushButton *m_resetBtn = nullptr;
    QPushButton *m_refreshBtn = nullptr;
    QLabel *m_statusLabel = nullptr;

    VisualMetronomeWidget *m_metronome = nullptr;
    QPushButton *m_metroStartBtn = nullptr;
    QSpinBox *m_metroBpmSpin = nullptr;
    QCheckBox *m_metroBeepCheck = nullptr;
};

} // namespace netdev

void showNetworkDeviceSyncDock();
