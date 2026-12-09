#pragma once

#include <QList>
#include <QObject>
#include <QString>

#include <cstdint>

namespace netdev {

struct RtspProbeTarget {
    QString id;          // OBS source UUID or unique key
    QString name;        // Human-readable source name
    QString kind;        // e.g. "network_device_source", "kandao_panorama_source", "ffmpeg_source"
    QString rtspUrl;     // rtsp://... (empty if non-RTSP local/audio source)
    bool hasVideo = false;
    bool hasAudio = false;
};

struct RtspSyncResult {
    QString id;
    QString name;
    QString kind;
    QString rtspUrl;
    bool hasVideo = false;
    bool hasAudio = false;

    bool probed = false;
    bool hasRtcpNtp = false;
    double avgLatencyMs = 0.0;   // (localRecvUnixMs - frameNtpUnixMs)
    double minLatencyMs = 0.0;
    double maxLatencyMs = 0.0;
    double jitterMs = 0.0;
    double fps = 0.0;
    double rtcpDriftMs = 0.0;
    int clockRate = 90000;
    int rtcpSrCount = 0;
    int rtpFrameCount = 0;
    int recommendedDelayMs = 0;  // computed relative to slowest RTCP-NTP source
    QString statusText;
};

/**
 * Sondea en paralelo multiples streams RTSP (video y audio) sobre TCP interleaved,
 * leyendo RTCP Sender Reports (RFC 3550, timestamp NTP de 64 bits) y paquetes RTP
 * para medir latencia real, jitter, FPS y deriva RTCP->RTP sin dependencias externas.
 */
class RtspSyncAnalyzer : public QObject {
    Q_OBJECT
public:
    explicit RtspSyncAnalyzer(QObject *parent = nullptr);
    ~RtspSyncAnalyzer() override;

    void startProbe(const QList<RtspProbeTarget> &targets, int durationMs = 2400);
    void cancel();
    bool isRunning() const { return m_running; }

    static void computeAutoSyncOffsets(QList<RtspSyncResult> &results);

signals:
    void probeProgress(int completed, int total);
    void probeFinished(const QList<RtspSyncResult> &results);

private:
    class SingleStreamProbe;

    void finishIfDone();

    bool m_running = false;
    QList<SingleStreamProbe *> m_probes;
    QList<RtspSyncResult> m_results;
    int m_completedCount = 0;
};

} // namespace netdev
