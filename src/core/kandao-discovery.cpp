#include "core/kandao-discovery.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace netdev {

KandaoDiscovery::KandaoDiscovery(QObject *parent) : QObject(parent)
{
    connect(&m_browser, &MdnsBrowser::serviceFound, this, &KandaoDiscovery::onService);
    connect(&m_browser, &MdnsBrowser::finished, this, [this]() {
        m_browsing = false;
        maybeFinish();
    });
}

bool KandaoDiscovery::start(int timeoutMs)
{
    if (isRunning()) {
        return true;
    }
    m_seen.clear();
    // _kandao._tcp from the app since it has its own type; _http._tcp for the older builds.
    m_browsing = m_browser.browse({QStringLiteral("_kandao._tcp"), QStringLiteral("_http._tcp")}, timeoutMs);
    if (!m_browsing) {
        emit finished();
    }
    return m_browsing;
}

bool KandaoDiscovery::looksLikeMultiStreamer(const MdnsService &s)
{
    if (s.serviceType.compare(QLatin1String("_kandao._tcp"), Qt::CaseInsensitive) == 0) {
        return true;
    }
    // No TXT at all (lost packet): let /api/status decide.
    return s.txt.isEmpty() || (s.txt.contains(QStringLiteral("cameras")) && s.txt.contains(QStringLiteral("baseport")));
}

bool KandaoDiscovery::parseStatus(const QJsonObject &st, KandaoDevice &dev)
{
    if (!st.contains(QStringLiteral("channels")) || !st.contains(QStringLiteral("availableCameras")) ||
        !st.contains(QStringLiteral("webPort"))) {
        return false;
    }
    const QString mdnsName = st.value(QStringLiteral("mdnsName")).toString();
    if (!mdnsName.isEmpty()) {
        dev.name = mdnsName;
    }
    dev.onvifUrl = st.value(QStringLiteral("onvifEnabled")).toBool() ? st.value(QStringLiteral("onvifUrl")).toString()
                                                                       : QString();
    dev.cameras.clear();
    for (const QJsonValue &v : st.value(QStringLiteral("channels")).toArray()) {
        const QString id = v.toObject().value(QStringLiteral("cameraId")).toVariant().toString();
        if (!id.isEmpty()) {
            dev.cameras << id;
        }
    }
    if (dev.cameras.isEmpty()) {
        const QString cfg = st.value(QStringLiteral("config")).toObject().value(QStringLiteral("cameras")).toString();
        dev.cameras = cfg.split(QLatin1Char(','), Qt::SkipEmptyParts);
    }
    return true;
}

void KandaoDiscovery::onService(const MdnsService &s)
{
    if (!looksLikeMultiStreamer(s) || s.port == 0) {
        return;
    }
    const QString base = QStringLiteral("http://%1:%2").arg(s.address).arg(s.port);
    if (m_seen.contains(base)) {
        return;
    }
    m_seen.insert(base);

    KandaoDevice dev;
    dev.name = s.instance;
    dev.baseUrl = base;
    dev.address = s.address;
    dev.port = s.port;
    dev.cameras = s.txt.value(QStringLiteral("cameras")).split(QLatin1Char(','), Qt::SkipEmptyParts);

    QNetworkRequest req(QUrl(base + QStringLiteral("/api/status")));
    req.setTransferTimeout(2000);
    QNetworkReply *reply = m_nam.get(req);
    ++m_pending;
    connect(reply, &QNetworkReply::finished, this, [this, reply, dev]() mutable {
        reply->deleteLater();
        --m_pending;
        if (reply->error() == QNetworkReply::NoError) {
            const QJsonObject st = QJsonDocument::fromJson(reply->readAll()).object();
            if (parseStatus(st, dev)) {
                emit kandaoFound(dev);
            }
        }
        maybeFinish();
    });
}

void KandaoDiscovery::maybeFinish()
{
    if (!m_browsing && m_pending == 0) {
        emit finished();
    }
}

} // namespace netdev
