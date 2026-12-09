#include "core/rtsp-sync-analyzer.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace netdev {

namespace {

constexpr double kNtpUnixEpochDelta = 2208988800.0;

uint16_t readU16BE(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readU32BE(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

} // namespace

class RtspSyncAnalyzer::SingleStreamProbe : public QObject {
    Q_OBJECT
public:
    SingleStreamProbe(const RtspProbeTarget &target, int durationMs, QObject *parent)
        : QObject(parent)
        , m_target(target)
        , m_durationMs(std::clamp(durationMs, 1000, 6000))
    {
        m_result.id = target.id;
        m_result.name = target.name;
        m_result.kind = target.kind;
        m_result.rtspUrl = target.rtspUrl;
        m_result.hasVideo = target.hasVideo;
        m_result.hasAudio = target.hasAudio;
        m_result.clockRate = (target.hasAudio && !target.hasVideo) ? 48000 : 90000;
    }

    void start()
    {
        const QUrl url(m_target.rtspUrl.trimmed());
        if (!url.isValid() || url.scheme().compare(QLatin1String("rtsp"), Qt::CaseInsensitive) != 0 ||
            url.host().isEmpty()) {
            m_result.probed = true;
            m_result.statusText = QStringLiteral("No es RTSP (ajuste manual)");
            emit done(m_result);
            return;
        }

        m_cleanUrl = QStringLiteral("rtsp://%1:%2%3")
                         .arg(url.host())
                         .arg(url.port(554))
                         .arg(url.path().isEmpty() ? QStringLiteral("/") : url.path());
        if (!url.query().isEmpty()) {
            m_cleanUrl += QLatin1Char('?') + url.query();
        }
        if (!url.userName().isEmpty()) {
            const QByteArray creds = (url.userName() + QLatin1Char(':') + url.password()).toUtf8().toBase64();
            m_authHeader = QStringLiteral("Authorization: Basic %1\r\n").arg(QString::fromLatin1(creds));
        }

        m_socket = new QTcpSocket(this);
        connect(m_socket, &QTcpSocket::connected, this, &SingleStreamProbe::onConnected);
        connect(m_socket, &QTcpSocket::readyRead, this, &SingleStreamProbe::onReadyRead);
        connect(m_socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
            if (!m_finished) {
                finalize(QStringLiteral("Error conexión: %1").arg(m_socket->errorString()));
            }
        });

        m_timeoutTimer = new QTimer(this);
        m_timeoutTimer->setSingleShot(true);
        connect(m_timeoutTimer, &QTimer::timeout, this, [this]() {
            finalize(QString());
        });
        m_timeoutTimer->start(m_durationMs + 1500);

        m_socket->connectToHost(url.host(), static_cast<quint16>(url.port(554)));
    }

    void stop()
    {
        if (m_finished) {
            return;
        }
        m_finished = true;
        if (m_timeoutTimer) {
            m_timeoutTimer->stop();
        }
        if (m_socket) {
            m_socket->abort();
        }
    }

signals:
    void done(const netdev::RtspSyncResult &result);

private slots:
    void onConnected()
    {
        m_state = State::Describe;
        sendRtsp(QStringLiteral("DESCRIBE %1 RTSP/1.0\r\nCSeq: 1\r\nAccept: application/sdp\r\n%2\r\n")
                     .arg(m_cleanUrl, m_authHeader));
    }

    void onReadyRead()
    {
        if (m_finished || !m_socket) {
            return;
        }
        const double recvEpochS = static_cast<double>(QDateTime::currentMSecsSinceEpoch()) / 1000.0;
        m_rxBuf.append(m_socket->readAll());

        if (m_state != State::Playing) {
            processRtspHandshake();
        }
        if (m_state == State::Playing) {
            processInterleaved(recvEpochS);
        }
    }

private:
    enum class State { Idle, Describe, Setup, Play, Playing };

    void sendRtsp(const QString &req)
    {
        if (m_socket && m_socket->state() == QAbstractSocket::ConnectedState) {
            m_socket->write(req.toUtf8());
            m_socket->flush();
        }
    }

    void processRtspHandshake()
    {
        for (;;) {
            const qsizetype hdrEnd = m_rxBuf.indexOf("\r\n\r\n");
            if (hdrEnd < 0) {
                return;
            }
            const QByteArray hdrBytes = m_rxBuf.left(hdrEnd);
            const QString hdrText = QString::fromLatin1(hdrBytes);
            int contentLen = 0;
            for (const QString &line : hdrText.split(QLatin1String("\r\n"))) {
                if (line.startsWith(QLatin1String("Content-Length:"), Qt::CaseInsensitive)) {
                    contentLen = line.mid(15).trimmed().toInt();
                } else if (line.startsWith(QLatin1String("Session:"), Qt::CaseInsensitive)) {
                    m_session = line.mid(8).trimmed().section(QLatin1Char(';'), 0, 0).trimmed();
                }
            }
            if (m_rxBuf.size() < hdrEnd + 4 + contentLen) {
                return;
            }
            const QString body = QString::fromLatin1(m_rxBuf.mid(hdrEnd + 4, contentLen));
            m_rxBuf.remove(0, hdrEnd + 4 + contentLen);

            const QString firstLine = hdrText.section(QLatin1String("\r\n"), 0, 0);
            if (!firstLine.contains(QLatin1String("200"))) {
                finalize(QStringLiteral("RTSP %1").arg(firstLine.trimmed()));
                return;
            }

            if (m_state == State::Describe) {
                parseSdp(body);
                m_state = State::Setup;
                sendRtsp(QStringLiteral("SETUP %1 RTSP/1.0\r\nCSeq: 2\r\nTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n%2\r\n")
                             .arg(m_trackUrl, m_authHeader));
            } else if (m_state == State::Setup) {
                m_state = State::Play;
                sendRtsp(QStringLiteral("PLAY %1 RTSP/1.0\r\nCSeq: 3\r\nSession: %2\r\nRange: npt=0.000-\r\n%3\r\n")
                             .arg(m_cleanUrl, m_session, m_authHeader));
            } else if (m_state == State::Play) {
                m_state = State::Playing;
                m_playStartMs = QDateTime::currentMSecsSinceEpoch();
                if (m_timeoutTimer) {
                    m_timeoutTimer->start(m_durationMs);
                }
                return;
            }
        }
    }

    void parseSdp(const QString &sdp)
    {
        const bool wantAudio = m_target.hasAudio && !m_target.hasVideo;
        const QString desiredMedia = wantAudio ? QStringLiteral("audio") : QStringLiteral("video");

        QString currentMedia;
        QString fallbackControl;
        int fallbackClock = m_result.clockRate;
        bool matched = false;

        for (const QString &rawLine : sdp.split(QLatin1Char('\n'))) {
            const QString line = rawLine.trimmed();
            if (line.startsWith(QLatin1String("m="))) {
                currentMedia = line.mid(2).section(QLatin1Char(' '), 0, 0).toLower();
                if (matched) {
                    break;
                }
            } else if (line.startsWith(QLatin1String("a=rtpmap:"))) {
                const QString rest = line.mid(9);
                const QString codecPart = rest.section(QLatin1Char(' '), 1, 1);
                const int rate = codecPart.section(QLatin1Char('/'), 1, 1).toInt();
                if (rate > 0) {
                    if (currentMedia == desiredMedia) {
                        m_result.clockRate = rate;
                    } else if (fallbackControl.isEmpty()) {
                        fallbackClock = rate;
                    }
                }
            } else if (line.startsWith(QLatin1String("a=control:"))) {
                const QString ctrl = line.mid(10).trimmed();
                if (ctrl.isEmpty() || ctrl == QLatin1String("*")) {
                    continue;
                }
                const QString resolved = ctrl.startsWith(QLatin1String("rtsp://"), Qt::CaseInsensitive)
                                             ? ctrl
                                             : (m_cleanUrl.endsWith(QLatin1Char('/'))
                                                    ? (m_cleanUrl + ctrl)
                                                    : (m_cleanUrl + QLatin1Char('/') + ctrl));
                if (currentMedia == desiredMedia) {
                    m_trackUrl = resolved;
                    matched = true;
                } else if (fallbackControl.isEmpty()) {
                    fallbackControl = resolved;
                }
            }
        }

        if (m_trackUrl.isEmpty()) {
            m_trackUrl = fallbackControl.isEmpty() ? m_cleanUrl : fallbackControl;
            if (!matched && fallbackClock > 0) {
                m_result.clockRate = fallbackClock;
            }
        }
    }

    void processInterleaved(double recvEpochS)
    {
        while (m_rxBuf.size() >= 4) {
            if (static_cast<uint8_t>(m_rxBuf[0]) != 0x24) { // '$'
                const qsizetype nextDollar = m_rxBuf.indexOf('$');
                if (nextDollar < 0) {
                    m_rxBuf.clear();
                    return;
                }
                m_rxBuf.remove(0, nextDollar);
                if (m_rxBuf.size() < 4) {
                    return;
                }
            }
            const uint8_t ch = static_cast<uint8_t>(m_rxBuf[1]);
            const uint16_t len = readU16BE(reinterpret_cast<const uint8_t *>(m_rxBuf.constData() + 2));
            if (m_rxBuf.size() < 4 + len) {
                return;
            }
            const uint8_t *pkt = reinterpret_cast<const uint8_t *>(m_rxBuf.constData() + 4);

            if (ch == 1 && len >= 28 && pkt[1] == 200) {
                // RTCP Sender Report (RFC 3550)
                const uint32_t ntpSec = readU32BE(pkt + 8);
                const uint32_t ntpFrac = readU32BE(pkt + 12);
                const uint32_t rtpTs = readU32BE(pkt + 16);
                if (ntpSec > static_cast<uint32_t>(kNtpUnixEpochDelta)) {
                    const double srNtpS = (static_cast<double>(ntpSec) - kNtpUnixEpochDelta) +
                                          (static_cast<double>(ntpFrac) / 4294967296.0);
                    if (m_hasSr) {
                        const double dNtpMs = (srNtpS - m_lastSrNtpS) * 1000.0;
                        const int32_t dRtp = static_cast<int32_t>(rtpTs - m_lastSrRtpTs);
                        const double dRtpMs = (static_cast<double>(dRtp) / std::max(1, m_result.clockRate)) * 1000.0;
                        m_driftSamplesMs.push_back(dRtpMs - dNtpMs);
                    }
                    m_lastSrNtpS = srNtpS;
                    m_lastSrRtpTs = rtpTs;
                    m_hasSr = true;
                    ++m_result.rtcpSrCount;
                    m_srLatenciesMs.push_back((recvEpochS - srNtpS) * 1000.0);
                }
            } else if (ch == 0 && len >= 12) {
                const bool marker = (pkt[1] & 0x80) != 0;
                const uint32_t rtpTs = readU32BE(pkt + 4);
                const bool isAudioOnly = m_target.hasAudio && !m_target.hasVideo;
                if (marker || isAudioOnly) {
                    ++m_result.rtpFrameCount;
                    if (!m_hasFirstRtp) {
                        m_hasFirstRtp = true;
                        m_firstRtpTs = rtpTs;
                        m_firstRtpRecvS = recvEpochS;
                    }
                    m_lastRtpTs = rtpTs;
                    m_lastRtpRecvS = recvEpochS;

                    if (m_hasSr) {
                        // Ignore initial 400 ms after PLAY so RTSP servers that burst a cached GOP
                        // (like HDX EagleEye) do not artificially inflate latency.
                        const qint64 elapsedPlayMs = QDateTime::currentMSecsSinceEpoch() - m_playStartMs;
                        if (elapsedPlayMs >= 400) {
                            const int32_t deltaRtp = static_cast<int32_t>(rtpTs - m_lastSrRtpTs);
                            const double frameNtpS =
                                m_lastSrNtpS + (static_cast<double>(deltaRtp) / std::max(1, m_result.clockRate));
                            const double latMs = (recvEpochS - frameNtpS) * 1000.0;
                            if (std::isfinite(latMs) && std::abs(latMs) < 60000.0) {
                                m_frameLatenciesMs.push_back(latMs);
                            }
                        }
                    }
                }
            }

            m_rxBuf.remove(0, 4 + len);
        }
    }

    void finalize(const QString &errorMsg)
    {
        if (m_finished) {
            return;
        }
        m_finished = true;
        if (m_timeoutTimer) {
            m_timeoutTimer->stop();
        }
        if (m_socket) {
            if (m_state == State::Playing && !m_session.isEmpty()) {
                sendRtsp(QStringLiteral("TEARDOWN %1 RTSP/1.0\r\nCSeq: 4\r\nSession: %2\r\n%3\r\n")
                             .arg(m_cleanUrl, m_session, m_authHeader));
            }
            m_socket->disconnectFromHost();
        }

        m_result.probed = true;
        if (m_result.rtpFrameCount >= 2) {
            const double spanS = m_lastRtpRecvS - m_firstRtpRecvS;
            if (spanS > 0.1) {
                m_result.fps = static_cast<double>(m_result.rtpFrameCount - 1) / spanS;
            }
        }

        const std::vector<double> &samples = !m_frameLatenciesMs.empty() ? m_frameLatenciesMs : m_srLatenciesMs;
        if (!samples.empty()) {
            m_result.hasRtcpNtp = true;
            double sum = 0.0;
            double mn = std::numeric_limits<double>::max();
            double mx = std::numeric_limits<double>::lowest();
            for (double v : samples) {
                sum += v;
                mn = std::min(mn, v);
                mx = std::max(mx, v);
            }
            m_result.avgLatencyMs = sum / static_cast<double>(samples.size());
            m_result.minLatencyMs = mn;
            m_result.maxLatencyMs = mx;
            m_result.jitterMs = mx - mn;
            if (!m_driftSamplesMs.empty()) {
                double dSum = 0.0;
                for (double d : m_driftSamplesMs) dSum += d;
                m_result.rtcpDriftMs = dSum / static_cast<double>(m_driftSamplesMs.size());
            }
            m_result.statusText = QStringLiteral("OK (RTCP NTP)");
        } else if (!errorMsg.isEmpty()) {
            m_result.statusText = errorMsg;
        } else if (m_result.rtpFrameCount > 0) {
            m_result.statusText = QStringLiteral("Sin RTCP NTP (ajuste manual)");
        } else {
            m_result.statusText = QStringLiteral("Sin paquetes RTP");
        }

        emit done(m_result);
    }

    RtspProbeTarget m_target;
    int m_durationMs = 2400;
    QString m_cleanUrl;
    QString m_trackUrl;
    QString m_authHeader;
    QString m_session;

    QTcpSocket *m_socket = nullptr;
    QTimer *m_timeoutTimer = nullptr;
    QByteArray m_rxBuf;
    State m_state = State::Idle;
    bool m_finished = false;
    qint64 m_playStartMs = 0;

    bool m_hasSr = false;
    double m_lastSrNtpS = 0.0;
    uint32_t m_lastSrRtpTs = 0;

    bool m_hasFirstRtp = false;
    uint32_t m_firstRtpTs = 0;
    uint32_t m_lastRtpTs = 0;
    double m_firstRtpRecvS = 0.0;
    double m_lastRtpRecvS = 0.0;

    std::vector<double> m_srLatenciesMs;
    std::vector<double> m_frameLatenciesMs;
    std::vector<double> m_driftSamplesMs;

    RtspSyncResult m_result;
};

RtspSyncAnalyzer::RtspSyncAnalyzer(QObject *parent)
    : QObject(parent)
{
}

RtspSyncAnalyzer::~RtspSyncAnalyzer()
{
    cancel();
}

void RtspSyncAnalyzer::cancel()
{
    for (SingleStreamProbe *p : m_probes) {
        if (p) {
            p->stop();
            p->deleteLater();
        }
    }
    m_probes.clear();
    m_running = false;
}

void RtspSyncAnalyzer::startProbe(const QList<RtspProbeTarget> &targets, int durationMs)
{
    cancel();
    m_results.clear();
    m_completedCount = 0;

    if (targets.isEmpty()) {
        emit probeFinished({});
        return;
    }

    m_running = true;
    m_results.resize(targets.size());

    for (int i = 0; i < targets.size(); ++i) {
        auto *probe = new SingleStreamProbe(targets[i], durationMs, this);
        m_probes.append(probe);
        connect(probe, &SingleStreamProbe::done, this, [this, i](const RtspSyncResult &res) {
            if (i >= 0 && i < m_results.size()) {
                m_results[i] = res;
            }
            ++m_completedCount;
            emit probeProgress(m_completedCount, static_cast<int>(m_results.size()));
            finishIfDone();
        });
        probe->start();
    }
}

void RtspSyncAnalyzer::finishIfDone()
{
    if (!m_running || m_completedCount < m_results.size()) {
        return;
    }
    m_running = false;
    for (SingleStreamProbe *p : m_probes) {
        if (p) {
            p->deleteLater();
        }
    }
    m_probes.clear();

    computeAutoSyncOffsets(m_results);
    emit probeFinished(m_results);
}

void RtspSyncAnalyzer::computeAutoSyncOffsets(QList<RtspSyncResult> &results)
{
    auto effectiveLatencyMs = [](const RtspSyncResult &r) -> double {
        double lat = r.avgLatencyMs;
        // Account for 1 sensor exposure/capture frame period on video streams
        // (RTSP servers stamp RTCP SR after capture/encode, so a 15 fps camera is ~27ms
        // behind a 25 fps camera even when their RTCP SR send times match).
        if (r.hasVideo && r.fps >= 5.0 && r.fps <= 120.0) {
            lat += (1000.0 / r.fps);
        }
        return lat;
    };

    bool hasAny = false;
    double maxLatMs = std::numeric_limits<double>::lowest();
    for (const RtspSyncResult &r : results) {
        if (r.hasRtcpNtp) {
            hasAny = true;
            maxLatMs = std::max(maxLatMs, effectiveLatencyMs(r));
        }
    }
    for (RtspSyncResult &r : results) {
        if (!hasAny || !r.hasRtcpNtp) {
            r.recommendedDelayMs = 0;
            continue;
        }
        const int deltaMs = static_cast<int>(std::lround(maxLatMs - effectiveLatencyMs(r)));
        r.recommendedDelayMs = std::clamp(deltaMs, 0, 500);
    }
}

} // namespace netdev

#include "rtsp-sync-analyzer.moc"
