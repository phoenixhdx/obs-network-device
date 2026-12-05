#include "core/hdx-client.hpp"

#include "core/mdns-browser.hpp"

#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkCookie>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QTimer>
#include <QUrl>

namespace netdev {

namespace {

struct HttpRes {
    bool ok = false;
    int status = 0;
    QJsonObject json;
    QString error;
};

HttpRes runRequest(QNetworkAccessManager &nam, const QString &method, const QUrl &url, const QJsonObject &body,
                   const QString &bearerToken, int timeoutMs)
{
    HttpRes out;
    QNetworkRequest req{url};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!bearerToken.isEmpty()) {
        req.setRawHeader("Authorization", ("Bearer " + bearerToken).toUtf8());
    }

    QNetworkReply *reply = nullptr;
    const QByteArray payload = body.isEmpty() ? QByteArray() : QJsonDocument(body).toJson(QJsonDocument::Compact);
    if (method == QLatin1String("POST")) {
        reply = nam.post(req, payload);
    } else if (method == QLatin1String("PUT")) {
        reply = nam.put(req, payload);
    } else {
        reply = nam.get(req);
    }

    QObject::connect(reply, &QNetworkReply::sslErrors, reply,
                     [reply](const QList<QSslError> &) { reply->ignoreSslErrors(); });

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        out.error = QStringLiteral("Timeout conectando a PhoenixHDX (%1)").arg(url.toString());
        reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();
    timer.stop();

    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray raw = reply->readAll();
    if (reply->error() == QNetworkReply::NoError && out.status >= 200 && out.status < 300) {
        out.ok = true;
    } else if (out.error.isEmpty()) {
        out.error = reply->errorString();
    }

    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (doc.isObject()) {
        out.json = doc.object();
        if (!out.ok) {
            const QString apiErr = out.json.value(QStringLiteral("error")).toString();
            const QString apiMsg = out.json.value(QStringLiteral("message")).toString();
            if (!apiMsg.isEmpty()) {
                out.error = apiMsg;
            } else if (!apiErr.isEmpty()) {
                out.error = apiErr;
            }
        }
    }
    reply->deleteLater();
    return out;
}

QString authenticate(QNetworkAccessManager &nam, const QString &baseUrl, const QString &passwordOrToken, int timeoutMs)
{
    const QString secret = passwordOrToken.trimmed();
    if (secret.isEmpty()) {
        return {};
    }

    // Try admin password login first (sets session cookie on nam's cookieJar, and may also return a token).
    QJsonObject loginBody;
    loginBody.insert(QStringLiteral("role"), QStringLiteral("admin"));
    loginBody.insert(QStringLiteral("password"), secret);
    const HttpRes loginRes =
        runRequest(nam, QStringLiteral("POST"), QUrl(baseUrl + QStringLiteral("/api/v1/auth/login")), loginBody, {},
                   timeoutMs);
    if (loginRes.ok) {
        const QString tok = loginRes.json.value(QStringLiteral("token")).toString();
        return tok; // may be empty if cookie-based; cookieJar already stores the session cookie
    }

    // Fallback: treat secret as a direct API Bearer token.
    return secret;
}

} // namespace

QString HdxClient::normalizeBaseUrl(const QString &hostOrUrl)
{
    QString s = hostOrUrl.trimmed();
    if (s.isEmpty()) {
        return {};
    }
    if (!s.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) &&
        !s.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        s = QStringLiteral("http://") + s;
    }
    while (s.endsWith(QLatin1Char('/'))) {
        s.chop(1);
    }
    return s;
}

HdxRxInfo HdxClient::parseRxInfoJson(const QString &baseUrl, const QJsonObject &obj)
{
    HdxRxInfo info;
    info.baseUrl = baseUrl;
    info.raw = obj;
    info.enabled = obj.value(QStringLiteral("enabled")).toBool(false);
    info.receiverUp = obj.value(QStringLiteral("receiver")).toBool(false);
    info.key = obj.value(QStringLiteral("key")).toString();
    info.keyMode = obj.value(QStringLiteral("keyMode")).toString();
    info.srtLatencyMs = obj.value(QStringLiteral("srtLatencyMs")).toInt(80);

    const QJsonObject ports = obj.value(QStringLiteral("ports")).toObject();
    info.rtmpPort = ports.value(QStringLiteral("rtmp")).toInt(1935);
    info.srtPort = ports.value(QStringLiteral("srt")).toInt(9000);

    const QJsonObject urls = obj.value(QStringLiteral("urls")).toObject();
    info.dvi1SrtUrl = urls.value(QStringLiteral("srt")).toString();
    info.dvi1RtmpUrl = urls.value(QStringLiteral("rtmp")).toString();

    const QJsonObject urls2 = obj.value(QStringLiteral("urlsDvi2")).toObject();
    info.dvi2SrtUrl = urls2.value(QStringLiteral("srt")).toString();
    info.dvi2RtmpUrl = urls2.value(QStringLiteral("rtmp")).toString();

    const QJsonObject dvi2 = obj.value(QStringLiteral("dvi2")).toObject();
    info.dvi2Enabled = dvi2.value(QStringLiteral("enabled")).toBool(!info.dvi2SrtUrl.isEmpty());
    info.dvi2Why = dvi2.value(QStringLiteral("why")).toString();

    // Fallback synthesis if the HDX returned host + key without prebuilt urls
    const QString host = QUrl(baseUrl).host();
    if (info.dvi1SrtUrl.isEmpty() && !host.isEmpty()) {
        info.dvi1SrtUrl = info.key.isEmpty()
                              ? QStringLiteral("srt://%1:%2").arg(host).arg(info.srtPort)
                              : QStringLiteral("srt://%1:%2?streamid=%3").arg(host).arg(info.srtPort).arg(info.key);
    }
    if (info.dvi2SrtUrl.isEmpty() && !host.isEmpty()) {
        info.dvi2SrtUrl =
            info.key.isEmpty()
                ? QStringLiteral("srt://%1:%2?streamid=dvi2").arg(host).arg(info.srtPort)
                : QStringLiteral("srt://%1:%2?streamid=dvi2/%3").arg(host).arg(info.srtPort).arg(info.key);
    }

    info.ok = true;
    return info;
}

HdxRxInfo HdxClient::fetchRxInfo(const QString &hostOrUrl, const QString &passwordOrToken, int timeoutMs)
{
    HdxRxInfo info;
    const QString base = normalizeBaseUrl(hostOrUrl);
    if (base.isEmpty()) {
        info.error = QStringLiteral("Falta la IP o URL del equipo PhoenixHDX.");
        return info;
    }

    QNetworkAccessManager nam;
    nam.setCookieJar(new QNetworkCookieJar(&nam));
    const QString bearer = authenticate(nam, base, passwordOrToken, timeoutMs);
    const HttpRes r = runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/rx")), {}, bearer,
                                 timeoutMs);
    if (!r.ok) {
        info.baseUrl = base;
        info.error = r.error.isEmpty() ? QStringLiteral("HTTP %1 en /api/v1/rx").arg(r.status) : r.error;
        return info;
    }
    return parseRxInfoJson(base, r.json);
}

QJsonObject HdxClient::fetchRxState(const QString &hostOrUrl, const QString &passwordOrToken, int timeoutMs)
{
    const QString base = normalizeBaseUrl(hostOrUrl);
    if (base.isEmpty()) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Falta IP/URL HDX.")}};
    }
    QNetworkAccessManager nam;
    nam.setCookieJar(new QNetworkCookieJar(&nam));
    const QString bearer = authenticate(nam, base, passwordOrToken, timeoutMs);
    const HttpRes r = runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/rx/state")), {},
                                 bearer, timeoutMs);
    QJsonObject out = r.json;
    out.insert(QStringLiteral("ok"), r.ok);
    if (!r.ok) {
        out.insert(QStringLiteral("error"), r.error);
    }
    return out;
}

bool HdxClient::setDvi2Mode(const QString &hostOrUrl, const QString &passwordOrToken, const QString &mode,
                            QString *errorOut, int timeoutMs)
{
    const QString base = normalizeBaseUrl(hostOrUrl);
    if (base.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Falta IP/URL HDX.");
        return false;
    }
    QNetworkAccessManager nam;
    nam.setCookieJar(new QNetworkCookieJar(&nam));
    const QString bearer = authenticate(nam, base, passwordOrToken, timeoutMs);
    QJsonObject body;
    body.insert(QStringLiteral("mode"), mode);
    const HttpRes r = runRequest(nam, QStringLiteral("PUT"), QUrl(base + QStringLiteral("/api/v1/screen/dvi2/mode")),
                                 body, bearer, timeoutMs);
    if (!r.ok && errorOut) {
        *errorOut = r.error;
    }
    return r.ok;
}

QList<HdxDiscoveredDevice> HdxClient::discover(int timeoutMs)
{
    QList<HdxDiscoveredDevice> out;
    QMap<QString, HdxDiscoveredDevice> byHost;

    MdnsBrowser browser;
    QObject::connect(&browser, &MdnsBrowser::serviceFound, &browser, [&](const MdnsService &svc) {
        const QString ip = svc.address.toString();
        const QString host = !ip.isEmpty() ? ip : svc.host;
        if (host.isEmpty()) return;
        const quint16 port = svc.port ? svc.port : 8080;
        const QString key = host.toLower();
        if (byHost.contains(key)) return;

        HdxDiscoveredDevice d;
        d.host = host;
        d.port = port;
        d.name = svc.name.isEmpty() ? host : svc.name;
        d.serviceType = svc.type;
        d.baseUrl = (port == 80) ? QStringLiteral("http://%1").arg(host)
                                 : QStringLiteral("http://%1:%2").arg(host).arg(port);
        d.id = QStringLiteral("hdx_%1").arg(host).replace(QLatin1Char('.'), QLatin1Char('_'))
                   .replace(QLatin1Char(':'), QLatin1Char('_'));
        byHost.insert(key, d);
    });

    browser.start({QStringLiteral("_hdx._tcp.local"), QStringLiteral("_hdxtp._tcp.local")}, timeoutMs);
    QEventLoop loop;
    QObject::connect(&browser, &MdnsBrowser::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(timeoutMs + 400, &loop, &QEventLoop::quit);
    loop.exec();

    for (auto it = byHost.cbegin(); it != byHost.cend(); ++it) {
        out.append(it.value());
    }
    return out;
}

} // namespace netdev
