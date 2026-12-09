#include "core/hdx-client.hpp"

#include "core/mdns-browser.hpp"

#include <QEventLoop>
#include <QJsonArray>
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

struct AuthSession {
    QString bearer;
    QString csrf;
};

HttpRes runRequest(QNetworkAccessManager &nam, const QString &method, const QUrl &url, const QJsonObject &body,
                   const AuthSession &auth, int timeoutMs)
{
    HttpRes out;
    QNetworkRequest req{url};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!auth.bearer.isEmpty()) {
        req.setRawHeader("Authorization", ("Bearer " + auth.bearer).toUtf8());
    }
    if (!auth.csrf.isEmpty() && method != QLatin1String("GET")) {
        req.setRawHeader("X-CSRF-Token", auth.csrf.toUtf8());
    }

    QNetworkReply *reply = nullptr;
    const QByteArray payload = body.isEmpty() ? QByteArray() : QJsonDocument(body).toJson(QJsonDocument::Compact);
    if (method == QLatin1String("POST")) {
        reply = nam.post(req, payload);
    } else if (method == QLatin1String("PUT")) {
        reply = nam.put(req, payload);
    } else if (method == QLatin1String("PATCH")) {
        reply = nam.sendCustomRequest(req, "PATCH", payload);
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
            const QJsonValue errVal = out.json.value(QStringLiteral("error"));
            const QString apiErr = errVal.isObject()
                                       ? errVal.toObject().value(QStringLiteral("message")).toString()
                                       : errVal.toString();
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

AuthSession authenticate(QNetworkAccessManager &nam, const QString &baseUrl, const QString &passwordOrToken,
                         int timeoutMs)
{
    AuthSession sess;
    const QString secret = passwordOrToken.trimmed();
    if (secret.isEmpty()) {
        return sess;
    }

    // PhoenixHDX admin login: POST /api/v1/auth/login with {"user":"admin","pass":"..."}
    // Sets session cookie (hdx_s) in nam's cookieJar and returns {"csrf":"..."}.
    QJsonObject loginBody;
    loginBody.insert(QStringLiteral("user"), QStringLiteral("admin"));
    loginBody.insert(QStringLiteral("pass"), secret);
    const HttpRes loginRes =
        runRequest(nam, QStringLiteral("POST"), QUrl(baseUrl + QStringLiteral("/api/v1/auth/login")), loginBody, {},
                   timeoutMs);
    if (loginRes.ok) {
        sess.bearer = loginRes.json.value(QStringLiteral("token")).toString();
        sess.csrf = loginRes.json.value(QStringLiteral("csrf")).toString();
        return sess;
    }

    // Fallback: treat secret as a direct API Bearer token.
    sess.bearer = secret;
    return sess;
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
    const AuthSession auth = authenticate(nam, base, passwordOrToken, timeoutMs);
    const HttpRes r = runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/rx")), {}, auth,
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
    const AuthSession auth = authenticate(nam, base, passwordOrToken, timeoutMs);
    const HttpRes r = runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/rx/state")), {},
                                 auth, timeoutMs);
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
    const AuthSession auth = authenticate(nam, base, passwordOrToken, timeoutMs);
    QJsonObject body;
    body.insert(QStringLiteral("mode"), mode);
    const HttpRes r = runRequest(nam, QStringLiteral("PUT"), QUrl(base + QStringLiteral("/api/v1/screen/dvi2/mode")),
                                 body, auth, timeoutMs);
    if (!r.ok && errorOut) {
        *errorOut = r.error;
    }
    return r.ok;
}

HdxFullProfile HdxClient::fetchFullProfile(const QString &hostOrUrl, const QString &passwordOrToken, int timeoutMs)
{
    HdxFullProfile prof;
    const QString base = normalizeBaseUrl(hostOrUrl);
    if (base.isEmpty()) {
        prof.error = QStringLiteral("Falta la IP o URL del equipo PhoenixHDX.");
        return prof;
    }
    prof.baseUrl = base;
    prof.host = QUrl(base).host();

    QNetworkAccessManager nam;
    nam.setCookieJar(new QNetworkCookieJar(&nam));
    const AuthSession auth = authenticate(nam, base, passwordOrToken, timeoutMs);

    const HttpRes rxRes =
        runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/rx")), {}, auth, timeoutMs);
    if (rxRes.ok) {
        prof.rx = parseRxInfoJson(base, rxRes.json);
    } else {
        prof.rx.baseUrl = base;
        prof.rx.error = rxRes.error;
    }

    // 1) Camera EagleEye RTSP route (/api/v1/av/camera)
    const HttpRes camRes =
        runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/av/camera")), {}, auth, timeoutMs);
    if (camRes.ok) {
        const QJsonArray routes = camRes.json.value(QStringLiteral("routes")).toArray();
        for (const QJsonValue v : routes) {
            const QString path = v.toObject().value(QStringLiteral("path")).toString().trimmed();
            if (!path.isEmpty()) {
                prof.cameraRtspUrl = QStringLiteral("rtsp://%1:554/%2").arg(prof.host, path);
                break;
            }
        }
    }
    if (prof.cameraRtspUrl.isEmpty() && !prof.host.isEmpty()) {
        prof.cameraRtspUrl = QStringLiteral("rtsp://%1:554/cam/main").arg(prof.host);
    }
    if (!prof.host.isEmpty()) {
        prof.onvifServiceUrl = QStringLiteral("http://%1:8080/onvif/device_service").arg(prof.host);
    }

    // 2) Capturadora DVI-In (/api/v1/av/pc)
    const HttpRes pcRes =
        runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/av/pc")), {}, auth, timeoutMs);
    if (pcRes.ok) {
        prof.pcCaptureEnabled = pcRes.json.value(QStringLiteral("stream")).toBool(false);
        prof.pcCaptureEncoder = pcRes.json.value(QStringLiteral("encoder")).toString();
        QString pcPath = pcRes.json.value(QStringLiteral("path")).toString().trimmed();
        if (pcPath.startsWith(QLatin1Char('/'))) pcPath.remove(0, 1);
        if (pcPath.isEmpty()) pcPath = QStringLiteral("pc");
        if (prof.pcCaptureEnabled && !prof.host.isEmpty()) {
            prof.pcCaptureRtspUrl = QStringLiteral("rtsp://%1:554/%2").arg(prof.host, pcPath);
        }
    }

    // 3) Audio dedicado (/api/v1/av/audio)
    const HttpRes audRes =
        runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/av/audio")), {}, auth, timeoutMs);
    if (audRes.ok) {
        const int port = audRes.json.value(QStringLiteral("rtspAudioPort")).toInt(8554);
        QString aPath = audRes.json.value(QStringLiteral("rtspAudioPath")).toString().trimmed();
        if (aPath.startsWith(QLatin1Char('/'))) aPath.remove(0, 1);
        if (!aPath.isEmpty() && !prof.host.isEmpty()) {
            prof.audioRtspUrl = QStringLiteral("rtsp://%1:%2/%3").arg(prof.host).arg(port).arg(aPath);
        }
        const QJsonObject mediad = audRes.json.value(QStringLiteral("mediad")).toObject();
        prof.netAudioPort = mediad.value(QStringLiteral("netAudioPort")).toInt(0);
    }

    // 4) Hardware Audio Matrix Mixer (/api/v1/audio/matrix)
    const HttpRes matRes = runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/audio/matrix")),
                                      {}, auth, timeoutMs);
    if (matRes.ok) {
        prof.audioMatrix = matRes.json;
    }

    prof.ok = rxRes.ok || camRes.ok || pcRes.ok || audRes.ok || matRes.ok;
    if (!prof.ok) {
        prof.error = !rxRes.error.isEmpty() ? rxRes.error : QStringLiteral("No se pudo conectar a %1").arg(base);
    }
    return prof;
}

QJsonObject HdxClient::getAudioMatrix(const QString &hostOrUrl, const QString &passwordOrToken, int timeoutMs)
{
    const QString base = normalizeBaseUrl(hostOrUrl);
    if (base.isEmpty()) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Falta IP/URL HDX.")}};
    }
    QNetworkAccessManager nam;
    nam.setCookieJar(new QNetworkCookieJar(&nam));
    const AuthSession auth = authenticate(nam, base, passwordOrToken, timeoutMs);
    const HttpRes r = runRequest(nam, QStringLiteral("GET"), QUrl(base + QStringLiteral("/api/v1/audio/matrix")), {},
                                 auth, timeoutMs);
    QJsonObject out = r.json;
    out.insert(QStringLiteral("ok"), r.ok);
    if (!r.ok) out.insert(QStringLiteral("error"), r.error);
    return out;
}

QJsonObject HdxClient::setAudioMatrix(const QString &hostOrUrl, const QString &passwordOrToken,
                                      const QJsonObject &body, bool usePatch, int timeoutMs)
{
    const QString base = normalizeBaseUrl(hostOrUrl);
    if (base.isEmpty()) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Falta IP/URL HDX.")}};
    }
    QNetworkAccessManager nam;
    nam.setCookieJar(new QNetworkCookieJar(&nam));
    const AuthSession auth = authenticate(nam, base, passwordOrToken, timeoutMs);
    const QString path = usePatch ? QStringLiteral("/api/v1/audio") : QStringLiteral("/api/v1/audio/matrix");
    const HttpRes r = runRequest(nam, usePatch ? QStringLiteral("PATCH") : QStringLiteral("PUT"), QUrl(base + path),
                                 body, auth, timeoutMs);
    QJsonObject out = r.json;
    out.insert(QStringLiteral("ok"), r.ok);
    if (!r.ok) out.insert(QStringLiteral("error"), r.error);
    return out;
}

QList<HdxDiscoveredDevice> HdxClient::discover(int timeoutMs)
{
    QList<HdxDiscoveredDevice> out;
    QMap<QString, HdxDiscoveredDevice> byHost;

    MdnsBrowser browser;
    QObject::connect(&browser, &MdnsBrowser::serviceFound, &browser, [&](const MdnsService &svc) {
        const QString host = !svc.address.isEmpty() ? svc.address : svc.host;
        if (host.isEmpty()) return;
        const quint16 port = svc.port ? svc.port : 8080;
        const QString key = host.toLower();
        if (byHost.contains(key)) return;

        HdxDiscoveredDevice d;
        d.host = host;
        d.port = port;
        d.name = svc.instance.isEmpty() ? host : svc.instance;
        d.serviceType = svc.serviceType;
        d.baseUrl = (port == 80) ? QStringLiteral("http://%1").arg(host)
                                 : QStringLiteral("http://%1:%2").arg(host).arg(port);
        d.id = QStringLiteral("hdx_%1").arg(host).replace(QLatin1Char('.'), QLatin1Char('_'))
                   .replace(QLatin1Char(':'), QLatin1Char('_'));
        byHost.insert(key, d);
    });

    browser.browse({QStringLiteral("_hdx._tcp"), QStringLiteral("_hdxtp._tcp")}, timeoutMs);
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
