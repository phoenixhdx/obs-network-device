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
 * `-threads 1 -flags low_delay -fflags nobuffer+discardcorrupt -fpsprobesize 0 -vsync 0`.
 *
 * Evita la cola interna de 6-8 cuadros del multithreading por cuadros de OBS ffmpeg_source
 * (que a 15 fps agrega 400-530 ms de latencia) sin depender del ABI interno de libavcodec de OBS.
 */
class ZeroLatencyRtspReader {
public:
    using FrameCallback = std::function<void(const uint8_t *rgba, uint32_t width, uint32_t height)>;

    ZeroLatencyRtspReader();
    ~ZeroLatencyRtspReader();

    static QString findFfmpegBinary();
    static bool isAvailable();

    void start(const QString &rtspUrl, int outWidth, int outHeight, FrameCallback onFrame);
    void stop();
    bool isRunning() const { return m_running.load(std::memory_order_acquire); }
    QString currentUrl() const;

private:
    void workerLoop(QString rtspUrl, int outWidth, int outHeight);

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};
    std::atomic<int> m_childPid{-1};

    mutable std::mutex m_mutex;
    QString m_url;
    FrameCallback m_callback;
    std::thread m_thread;
};

} // namespace netdev
