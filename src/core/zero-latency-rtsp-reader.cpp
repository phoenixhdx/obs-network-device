#include "core/zero-latency-rtsp-reader.hpp"

#include <QFileInfo>
#include <QStandardPaths>

#include <chrono>
#include <cstring>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace netdev {

namespace {

QString resolveFfmpegPath()
{
    static const QStringList candidates = {
        QStringLiteral("/opt/homebrew/bin/ffmpeg"),
        QStringLiteral("/opt/homebrew/opt/ffmpeg@7/bin/ffmpeg"),
        QStringLiteral("/usr/local/bin/ffmpeg"),
        QStringLiteral("/usr/bin/ffmpeg"),
    };
    for (const QString &p : candidates) {
        QFileInfo fi(p);
        if (fi.exists() && fi.isExecutable()) {
            return p;
        }
    }
    return QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
}

} // namespace

ZeroLatencyRtspReader::ZeroLatencyRtspReader() = default;

ZeroLatencyRtspReader::~ZeroLatencyRtspReader()
{
    stop();
}

QString ZeroLatencyRtspReader::findFfmpegBinary()
{
    return resolveFfmpegPath();
}

bool ZeroLatencyRtspReader::isAvailable()
{
#ifndef _WIN32
    return !resolveFfmpegPath().isEmpty();
#else
    return false;
#endif
}

QString ZeroLatencyRtspReader::currentUrl() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_url;
}

void ZeroLatencyRtspReader::start(const QString &rtspUrl, int outWidth, int outHeight, FrameCallback onFrame)
{
    stop();
    if (rtspUrl.trimmed().isEmpty() || outWidth <= 0 || outHeight <= 0 || !isAvailable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_url = rtspUrl.trimmed();
        m_callback = std::move(onFrame);
    }
    m_stopRequested.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_thread = std::thread(&ZeroLatencyRtspReader::workerLoop, this, rtspUrl.trimmed(), outWidth, outHeight);
}

void ZeroLatencyRtspReader::stop()
{
    m_stopRequested.store(true, std::memory_order_release);
#ifndef _WIN32
    const int pid = m_childPid.exchange(-1, std::memory_order_acq_rel);
    if (pid > 0) {
        kill(pid, SIGTERM);
    }
#endif
    if (m_thread.joinable()) {
        m_thread.join();
    }
    m_running.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_url.clear();
    m_callback = nullptr;
}

void ZeroLatencyRtspReader::workerLoop(QString rtspUrl, int outWidth, int outHeight)
{
#ifndef _WIN32
    const QString ffmpegBin = resolveFfmpegPath();
    if (ffmpegBin.isEmpty()) {
        m_running.store(false, std::memory_order_release);
        return;
    }

    const size_t frameBytes = static_cast<size_t>(outWidth) * static_cast<size_t>(outHeight) * 4u;
    std::vector<uint8_t> frameBuf(frameBytes);

    const QByteArray binUtf8 = ffmpegBin.toUtf8();
    const QByteArray urlUtf8 = rtspUrl.toUtf8();
    const QByteArray sizeUtf8 = QStringLiteral("%1x%2").arg(outWidth).arg(outHeight).toUtf8();

    while (!m_stopRequested.load(std::memory_order_acquire)) {
        int pipefd[2] = {-1, -1};
        if (pipe(pipefd) != 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        const pid_t pid = fork();
        if (pid == 0) {
            // Child process: redirect stdout -> pipe write end, stderr -> /dev/null
            dup2(pipefd[1], STDOUT_FILENO);
            close(pipefd[0]);
            close(pipefd[1]);
            const int devNull = open("/dev/null", O_WRONLY);
            if (devNull >= 0) {
                dup2(devNull, STDERR_FILENO);
                close(devNull);
            }

            const char *argv[] = {
                binUtf8.constData(),
                "-hide_banner",
                "-loglevel", "error",
                "-rtsp_transport", "udp",
                "-allowed_media_types", "video",
                "-fflags", "nobuffer+discardcorrupt",
                "-flags", "low_delay",
                "-probesize", "32768",
                "-analyzeduration", "0",
                "-fpsprobesize", "0",
                "-threads", "1",
                "-i", urlUtf8.constData(),
                "-an",
                "-fps_mode", "passthrough",
                "-f", "rawvideo",
                "-pix_fmt", "rgba",
                "-s", sizeUtf8.constData(),
                "-",
                nullptr
            };
            execv(binUtf8.constData(), const_cast<char *const *>(argv));
            _exit(127);
        }

        close(pipefd[1]);
        if (pid < 0) {
            close(pipefd[0]);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        m_childPid.store(static_cast<int>(pid), std::memory_order_release);

        size_t offset = 0;
        while (!m_stopRequested.load(std::memory_order_acquire)) {
            const ssize_t n = read(pipefd[0], frameBuf.data() + offset, frameBytes - offset);
            if (n <= 0) {
                break;
            }
            offset += static_cast<size_t>(n);
            if (offset == frameBytes) {
                offset = 0;
                FrameCallback cb;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    cb = m_callback;
                }
                if (cb) {
                    cb(frameBuf.data(), static_cast<uint32_t>(outWidth), static_cast<uint32_t>(outHeight));
                }
            }
        }

        close(pipefd[0]);
        const int curPid = m_childPid.exchange(-1, std::memory_order_acq_rel);
        if (curPid > 0) {
            kill(curPid, SIGTERM);
        }
        int status = 0;
        waitpid(pid, &status, 0);

        if (!m_stopRequested.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        }
    }
#else
    (void)rtspUrl;
    (void)outWidth;
    (void)outHeight;
#endif
    m_running.store(false, std::memory_order_release);
}

} // namespace netdev
