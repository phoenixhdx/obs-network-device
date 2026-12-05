#include "core/kandao-app-api.hpp"

#include <QEventLoop>
#include <QJsonDocument>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace netdev {

namespace {

KandaoHttpResult runRequest(const QString &baseUrl, const QString &path, const QByteArray *postBody, int timeoutMs)
{
    KandaoHttpResult r;
    const QString base = KandaoAppApi::normalizeBaseUrl(baseUrl);
    if (base.isEmpty()) {
        r.error = QStringLiteral("URL de la Kandao vacia o invalida.");
        return r;
    }
    const QUrl url(base + (path.startsWith(QLatin1Char('/')) ? path : QLatin1Char('/') + path));
    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setTransferTimeout(timeoutMs);
    QNetworkReply *reply = nullptr;
    if (postBody) {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        reply = nam.post(req, *postBody);
    } else {
        reply = nam.get(req);
    }
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    guard.start(timeoutMs + 500);
    loop.exec();
    if (!reply->isFinished()) {
        reply->abort();
        r.error = QStringLiteral("Sin respuesta de %1 en %2 ms.").arg(url.toString()).arg(timeoutMs);
        delete reply;
        return r;
    }
    r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    r.body = reply->readAll();
    for (const auto &h : reply->rawHeaderPairs()) {
        r.headers.insert(h.first.toLower(), h.second);
    }
    const QJsonDocument doc = QJsonDocument::fromJson(r.body);
    if (doc.isObject()) {
        r.json = doc.object();
    }
    if (reply->error() != QNetworkReply::NoError && r.status == 0) {
        r.error = reply->errorString();
    } else if (r.status < 200 || r.status >= 300) {
        r.error = r.json.value(QStringLiteral("error")).toString();
        if (r.error.isEmpty()) {
            r.error = QStringLiteral("HTTP %1 de %2").arg(r.status).arg(url.path());
        }
    } else {
        r.ok = true;
    }
    delete reply;
    return r;
}

} // namespace

QString KandaoAppApi::normalizeBaseUrl(const QString &device)
{
    QString s = device.trimmed();
    if (s.isEmpty()) {
        return QString();
    }
    if (!s.contains(QStringLiteral("://"))) {
        s = QStringLiteral("http://") + s;
    }
    QUrl u(s);
    if (!u.isValid() || u.host().isEmpty()) {
        return QString();
    }
    if (u.port() < 0) {
        u.setPort(kDefaultPort);
    }
    return QStringLiteral("%1://%2:%3").arg(u.scheme(), u.host()).arg(u.port());
}

KandaoHttpResult KandaoAppApi::get(const QString &baseUrl, const QString &pathAndQuery, int timeoutMs)
{
    return runRequest(baseUrl, pathAndQuery, nullptr, timeoutMs);
}

KandaoHttpResult KandaoAppApi::post(const QString &baseUrl, const QString &path, const QJsonObject &body, int timeoutMs)
{
    const QByteArray bytes = QJsonDocument(body).toJson(QJsonDocument::Compact);
    return runRequest(baseUrl, path, &bytes, timeoutMs);
}

const QStringList &KandaoAppApi::controlKeys()
{
    static const QStringList keys{
        QStringLiteral("workMode"),      QStringLiteral("evValue"),        QStringLiteral("fovLock"),
        QStringLiteral("muteState"),     QStringLiteral("sysMicMute"),     QStringLiteral("volume"),
        QStringLiteral("mirrorState"),   QStringLiteral("panoramaState"),  QStringLiteral("rotationState"),
        QStringLiteral("aiSensitivityState"), QStringLiteral("focus"),     QStringLiteral("modeValue"),
        QStringLiteral("hdmiModeEnableSwitch"), QStringLiteral("hdmiResolution"), QStringLiteral("homeKeyEnable"),
        QStringLiteral("keyLed"),        QStringLiteral("cvExternalMode"), QStringLiteral("cvCommand"),
    };
    return keys;
}

const QStringList &KandaoAppApi::configKeys()
{
    static const QStringList keys{
        QStringLiteral("cameras"),          QStringLiteral("basePort"),        QStringLiteral("resolution"),
        QStringLiteral("strategy"),         QStringLiteral("format"),          QStringLiteral("bitrateMbps"),
        QStringLiteral("fps"),              QStringLiteral("webPort"),         QStringLiteral("rtspPort"),
        QStringLiteral("onvifEnabled"),     QStringLiteral("serviceName"),     QStringLiteral("h264Profile"),
        QStringLiteral("bitrateMode"),      QStringLiteral("iFrameIntervalSec"), QStringLiteral("lowLatencyMode"),
        QStringLiteral("rtspQueueSize"),    QStringLiteral("disableStabilization"), QStringLiteral("lockFpsRange"),
        QStringLiteral("audioEnabled"),     QStringLiteral("audioSampleRate"), QStringLiteral("audioChannels"),
        QStringLiteral("audioBitrateKbps"), QStringLiteral("ntpEnabled"),      QStringLiteral("ntpServer"),
        QStringLiteral("ntpSyncIntervalSec"), QStringLiteral("rtcpSrEnabled"),
    };
    return keys;
}

QJsonObject KandaoAppApi::pick(const QJsonObject &args, const QStringList &keys)
{
    QJsonObject out;
    for (const QString &k : keys) {
        if (args.contains(k) && !args.value(k).isNull()) {
            out.insert(k, args.value(k));
        }
    }
    return out;
}

QList<KandaoDevice> KandaoAppApi::discover(int timeoutMs)
{
    QList<KandaoDevice> found;
    KandaoDiscovery disc;
    QEventLoop loop;
    QObject::connect(&disc, &KandaoDiscovery::kandaoFound, &loop,
                     [&found](const KandaoDevice &d) { found.append(d); });
    QObject::connect(&disc, &KandaoDiscovery::finished, &loop, &QEventLoop::quit);
    if (!disc.start(timeoutMs)) {
        return found;
    }
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    guard.start(timeoutMs + 4000); // the /api/status checks may outlast the browse
    loop.exec();
    for (const KandaoDevice &d : found) {
        KandaoDirectory::instance().remember(d);
    }
    return found;
}

KandaoDirectory &KandaoDirectory::instance()
{
    static KandaoDirectory inst;
    return inst;
}

void KandaoDirectory::remember(const KandaoDevice &d)
{
    const QString base = KandaoAppApi::normalizeBaseUrl(d.baseUrl);
    if (base.isEmpty()) {
        return;
    }
    QMutexLocker lock(&m_mutex);
    for (KandaoDevice &k : m_devices) {
        if (KandaoAppApi::normalizeBaseUrl(k.baseUrl) == base) {
            if (!d.name.isEmpty()) {
                k.name = d.name;
            }
            if (!d.cameras.isEmpty()) {
                k.cameras = d.cameras;
            }
            if (!d.onvifUrl.isEmpty()) {
                k.onvifUrl = d.onvifUrl;
            }
            return;
        }
    }
    KandaoDevice n = d;
    n.baseUrl = base;
    m_devices.append(n);
}

QList<KandaoDevice> KandaoDirectory::devices() const
{
    QMutexLocker lock(&m_mutex);
    return m_devices;
}

void KandaoDirectory::clear()
{
    QMutexLocker lock(&m_mutex);
    m_devices.clear();
}

QString KandaoDirectory::resolve(const QString &device, const QString &fallbackBaseUrl, QString *error) const
{
    const QString d = device.trimmed();
    QMutexLocker lock(&m_mutex);
    if (d.isEmpty()) {
        const QString fb = KandaoAppApi::normalizeBaseUrl(fallbackBaseUrl);
        if (!fb.isEmpty()) {
            return fb;
        }
        if (m_devices.size() == 1) {
            return m_devices.first().baseUrl;
        }
        if (error) {
            *error = m_devices.isEmpty()
                         ? QStringLiteral("No hay Kandao configurada: indica 'device' (nombre, IP o URL) o busca con kandao_list_devices.")
                         : QStringLiteral("Hay %1 Kandaos: indica 'device' (nombre, IP o URL).").arg(m_devices.size());
        }
        return QString();
    }
    for (const KandaoDevice &k : m_devices) {
        if (k.name.compare(d, Qt::CaseInsensitive) == 0) {
            return k.baseUrl;
        }
    }
    const QString url = KandaoAppApi::normalizeBaseUrl(d);
    if (url.isEmpty() && error) {
        *error = QStringLiteral("Kandao desconocida: '%1'.").arg(d);
    }
    return url;
}

} // namespace netdev
