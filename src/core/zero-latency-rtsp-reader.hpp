#pragma once

#include <QByteArray>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace netdev {

/**
 * Decodificador RTSP de cola cero (zero-frame-delay) usando ffmpeg con
 * `-threads 1 -flags low_delay -fflags nobuffer+discardcorrupt -fpsprobesize 0 -fps_mode passthrough`.
 *
 * Usa TCP por defecto (evita perdida de paquetes / cuelgues UDP en macOS con buffers de socket chicos)
 * y reporta metricas de FPS, latencia entre cuadros y clavadas (>250ms) por log.
 */
class ZeroLatencyRtspReader {
public:
    using FrameCallback = std::function<void(const uint8_t *rgba, uint32_t width, uint32_t height)>;
    using LogCallback = std::function<void(const QString &msg)>;

    ZeroLatencyRtspReader();
    ~ZeroLatencyRtspReader();

    static QString findFfmpegBinary();
    static bool isAvailable();

    void setLogCallback(LogCallback cb);
    void start(const QString &rtspUrl,
               int outWidth,
               int outHeight,
               FrameCallback onFrame,
               const QString &transport = QStringLiteral("tcp"));
    void stop();
    bool isRunning() const { return m_running.load(std::memory_order_acquire); }
    QString currentUrl() const;
    QString currentTransport() const;

private:
    void workerLoop(QString rtspUrl, int outWidth, int outHeight, QString transport);
    void emitLog(const QString &msg);

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};
    std::atomic<int> m_childPid{-1};

    mutable std::mutex m_mutex;
    QString m_url;
    QString m_transport = QStringLiteral("tcp");
    FrameCallback m_callback;
    LogCallback m_logCallback;
    std::thread m_thread;
};

} // namespace netdev
