#include "core/kandao-client.hpp"
#include "core/kandao-panorama-hub.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkRequest>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace netdev {

namespace {

double wrap360(double deg)
{
    double r = std::fmod(deg, 360.0);
    if (r < 0.0) r += 360.0;
    return r;
}

bool extractNumber(const QJsonObject &obj, const char *key, double &out)
{
    const QJsonValue v = obj.value(QLatin1String(key));
    if (v.isDouble()) {
        out = v.toDouble();
        return true;
    }
    return false;
}

} // namespace

bool KandaoAudioZone::containsAngle(double angleDeg) const
{
    const double a = wrap360(angleDeg);
    const double s = wrap360(startAngleDeg);
    const double e = wrap360(endAngleDeg);
    if (s <= e) {
        return a >= s && a <= e;
    }
    // Zona que cruza el limite 360 -> 0 (ej. 340..20)
    return a >= s || a <= e;
}

QJsonObject KandaoAudioZone::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("id"), id);
    o.insert(QStringLiteral("name"), name);
    o.insert(QStringLiteral("startAngleDeg"), startAngleDeg);
    o.insert(QStringLiteral("endAngleDeg"), endAngleDeg);
    o.insert(QStringLiteral("targetCameraUuid"), targetCameraUuid);
    o.insert(QStringLiteral("targetPresetId"), targetPresetId);
    return o;
}

KandaoAudioZone KandaoAudioZone::fromJson(const QJsonObject &obj)
{
    KandaoAudioZone z;
    z.id = obj.value(QStringLiteral("id")).toString();
    z.name = obj.value(QStringLiteral("name")).toString();
    z.startAngleDeg = wrap360(obj.value(QStringLiteral("startAngleDeg")).toDouble(0.0));
    z.endAngleDeg = wrap360(obj.value(QStringLiteral("endAngleDeg")).toDouble(60.0));
    z.targetCameraUuid = obj.value(QStringLiteral("targetCameraUuid")).toString();
    z.targetPresetId = obj.value(QStringLiteral("targetPresetId")).toString();
    return z;
}

QJsonObject KandaoSettings::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("baseUrl"), baseUrl);
    o.insert(QStringLiteral("camLeftId"), camLeftId);
    o.insert(QStringLiteral("camRightId"), camRightId);
    o.insert(QStringLiteral("previewFps"), previewFps);
    o.insert(QStringLiteral("assistMode"), static_cast<int>(assistMode));
    o.insert(QStringLiteral("holdMs"), holdMs);
    o.insert(QStringLiteral("cooldownMs"), cooldownMs);
    o.insert(QStringLiteral("calibration"), calibration.toJson());
    QJsonArray zArr;
    for (const auto &z : zones) {
        zArr.append(z.toJson());
    }
    o.insert(QStringLiteral("zones"), zArr);
    return o;
}

KandaoSettings KandaoSettings::fromJson(const QJsonObject &obj)
{
    KandaoSettings s;
    s.baseUrl = obj.value(QStringLiteral("baseUrl")).toString(s.baseUrl);
    s.camLeftId = obj.value(QStringLiteral("camLeftId")).toString(s.camLeftId);
    s.camRightId = obj.value(QStringLiteral("camRightId")).toString(s.camRightId);
    s.previewFps = std::max(1, std::min(15, obj.value(QStringLiteral("previewFps")).toInt(s.previewFps)));
    const int modeInt = obj.value(QStringLiteral("assistMode")).toInt(static_cast<int>(KandaoAssistMode::Assisted));
    s.assistMode = static_cast<KandaoAssistMode>(std::max(0, std::min(2, modeInt)));
    s.holdMs = std::max(100, std::min(5000, obj.value(QStringLiteral("holdMs")).toInt(s.holdMs)));
    s.cooldownMs = std::max(500, std::min(15000, obj.value(QStringLiteral("cooldownMs")).toInt(s.cooldownMs)));
    if (obj.value(QStringLiteral("calibration")).isObject()) {
        s.calibration = FisheyeCalibration::fromJson(obj.value(QStringLiteral("calibration")).toObject());
    }
    const QJsonArray zArr = obj.value(QStringLiteral("zones")).toArray();
    for (const QJsonValue v : zArr) {
        if (v.isObject()) {
            s.zones.append(KandaoAudioZone::fromJson(v.toObject()));
        }
    }
    return s;
}

KandaoSettings KandaoSettings::defaultWithSampleZones()
{
    KandaoSettings s;
    s.zones.append({QStringLiteral("z1"), QStringLiteral("Zona 1 (0°-90°)"), 0.0, 90.0, {}, {}});
    s.zones.append({QStringLiteral("z2"), QStringLiteral("Zona 2 (90°-180°)"), 90.0, 180.0, {}, {}});
    s.zones.append({QStringLiteral("z3"), QStringLiteral("Zona 3 (180°-270°)"), 180.0, 270.0, {}, {}});
    s.zones.append({QStringLiteral("z4"), QStringLiteral("Zona 4 (270°-360°)"), 270.0, 359.9, {}, {}});
    return s;
}

KandaoClient::KandaoClient(QObject *parent)
    : QObject(parent)
{
    m_settings = KandaoSettings::defaultWithSampleZones();
    m_stitcher.setCalibration(m_settings.calibration);

    connect(&m_snapshotTimer, &QTimer::timeout, this, &KandaoClient::onSnapshotTimerTick);

    m_reconnectTimer.setSingleShot(true);
    m_reconnectTimer.setInterval(3000);
    connect(&m_reconnectTimer, &QTimer::timeout, this, [this]() {
        if (m_liveRunning) {
            connectEventStream();
        }
    });
}

KandaoClient::~KandaoClient()
{
    stopLive();
}

void KandaoClient::setSettings(const KandaoSettings &settings)
{
    m_settings = settings;
    m_stitcher.setCalibration(m_settings.calibration);
    const QUrl base(m_settings.baseUrl.trimmed());
    const QString host = base.host();
    QString rtspLeft;
    QString rtspRight;
    if (!host.isEmpty()) {
        const QString leftId = m_settings.camLeftId.trimmed().isEmpty() ? QStringLiteral("2") : m_settings.camLeftId.trimmed();
        const QString rightId = m_settings.camRightId.trimmed().isEmpty() ? QStringLiteral("3") : m_settings.camRightId.trimmed();
        rtspLeft = QStringLiteral("rtsp://%1:8554/cam%2").arg(host, leftId);
        rtspRight = QStringLiteral("rtsp://%1:8554/cam%2").arg(host, rightId);
    }
    KandaoPanoramaHub::instance().setStreamConfig(m_settings.baseUrl.trimmed(), rtspLeft, rtspRight,
                                                  m_settings.calibration);
    if (m_liveRunning) {
        m_snapshotTimer.setInterval(1000 / std::max(1, m_settings.previewFps));
    }
}

bool KandaoClient::loadSettingsFromFile(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        return false;
    }
    setSettings(KandaoSettings::fromJson(doc.object()));
    return true;
}

bool KandaoClient::saveSettingsToFile(const QString &filePath) const
{
    QFileInfo fi(filePath);
    QDir().mkpath(fi.absolutePath());
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const QJsonDocument doc(m_settings.toJson());
    return f.write(doc.toJson(QJsonDocument::Indented)) > 0;
}

void KandaoClient::startLive()
{
    m_liveRunning = true;
    connectEventStream();
    m_snapshotTimer.start(1000 / std::max(1, m_settings.previewFps));
    fetchDualSnapshots();
}

void KandaoClient::stopLive()
{
    m_liveRunning = false;
    m_snapshotTimer.stop();
    m_reconnectTimer.stop();
    disconnectEventStream();
}

void KandaoClient::connectEventStream()
{
    disconnectEventStream();
    const QString base = m_settings.baseUrl.trimmed();
    if (base.isEmpty()) return;

    QString urlStr = base;
    if (urlStr.endsWith(QLatin1Char('/'))) urlStr.chop(1);
    urlStr += QStringLiteral("/api/kandao/events/stream");

    QNetworkRequest req{QUrl(urlStr)};
    req.setRawHeader("Accept", "text/event-stream");
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);

    m_sseBuffer.clear();
    m_sseReply = m_nam.get(req);
    connect(m_sseReply, &QNetworkReply::readyRead, this, &KandaoClient::onSseReadyRead);
    connect(m_sseReply, &QNetworkReply::finished, this, &KandaoClient::onSseFinished);
    emit connectionStatusChanged(QStringLiteral("Kandao SSE conectando a %1...").arg(base));
}

void KandaoClient::disconnectEventStream()
{
    if (m_sseReply) {
        m_sseReply->disconnect(this);
        m_sseReply->abort();
        m_sseReply->deleteLater();
        m_sseReply = nullptr;
    }
    m_sseBuffer.clear();
}

void KandaoClient::onSseReadyRead()
{
    if (!m_sseReply) return;
    m_sseBuffer.append(m_sseReply->readAll());
    qsizetype nlIdx = -1;
    while ((nlIdx = m_sseBuffer.indexOf('\n')) >= 0) {
        QByteArray line = m_sseBuffer.left(nlIdx).trimmed();
        m_sseBuffer.remove(0, nlIdx + 1);
        if (!line.isEmpty()) {
            processSseLine(line);
        }
    }
}

void KandaoClient::onSseFinished()
{
    if (m_sseReply) {
        const QString err = m_sseReply->error() == QNetworkReply::NoError
                                ? QStringLiteral("Kandao SSE cerrado")
                                : QStringLiteral("Kandao SSE desconectado: %1").arg(m_sseReply->errorString());
        emit connectionStatusChanged(err);
        m_sseReply->deleteLater();
        m_sseReply = nullptr;
    }
    if (m_liveRunning) {
        m_reconnectTimer.start();
    }
}

void KandaoClient::processSseLine(const QByteArray &line)
{
    if (!line.startsWith("data:")) return;
    const QByteArray payload = line.mid(5).trimmed();
    if (payload.isEmpty()) return;

    const QJsonDocument doc = QJsonDocument::fromJson(payload);
    if (!doc.isObject()) return;
    emit appEvent(doc.object());

    double angle = 0.0;
    bool speaking = true;
    double level = 1.0;
    if (parseDoaFromSseJson(doc.object(), angle, speaking, level)) {
        evaluateAudioAngle(angle, speaking, level, QDateTime::currentMSecsSinceEpoch());
    }
}

bool KandaoClient::parseDoaFromSseJson(const QJsonObject &obj, double &angleOut, bool &speakingOut, double &levelOut)
{
    QJsonObject src = obj;
    if (obj.value(QStringLiteral("data")).isObject()) {
        src = obj.value(QStringLiteral("data")).toObject();
    }

    double angle = 0.0;
    bool found = extractNumber(src, "angle", angle) ||
                 extractNumber(src, "angleDeg", angle) ||
                 extractNumber(src, "doa", angle) ||
                 extractNumber(src, "azimuth", angle) ||
                 extractNumber(src, "direction", angle);
    if (!found) {
        return false;
    }

    angleOut = wrap360(angle);
    if (src.contains(QStringLiteral("speaking"))) {
        speakingOut = src.value(QStringLiteral("speaking")).toBool(true);
    } else if (src.contains(QStringLiteral("vad"))) {
        speakingOut = src.value(QStringLiteral("vad")).toInt(1) != 0;
    } else {
        speakingOut = true;
    }

    levelOut = 1.0;
    extractNumber(src, "level", levelOut) || extractNumber(src, "confidence", levelOut);
    return true;
}

int KandaoClient::findZoneIndexForAngle(double angleDeg) const
{
    for (int i = 0; i < m_settings.zones.size(); ++i) {
        if (m_settings.zones[i].containsAngle(angleDeg)) {
            return i;
        }
    }
    return -1;
}

KandaoAudioEvent KandaoClient::evaluateAudioAngle(double angleDeg, bool speaking, double level, qint64 nowMs)
{
    KandaoAudioEvent ev;
    ev.angleDeg = wrap360(angleDeg);
    ev.speaking = speaking;
    ev.level = level;
    ev.timestampMs = nowMs;

    const int zoneIdx = findZoneIndexForAngle(ev.angleDeg);
    if (zoneIdx >= 0) {
        ev.matchedZoneId = m_settings.zones[zoneIdx].id;
    }
    emit audioAngleUpdated(ev);

    if (!speaking || zoneIdx < 0 || m_settings.assistMode == KandaoAssistMode::Manual) {
        m_pendingZoneId.clear();
        m_pendingZoneSinceMs = 0;
        return ev;
    }

    const KandaoAudioZone &zone = m_settings.zones[zoneIdx];
    if (m_pendingZoneId != zone.id) {
        m_pendingZoneId = zone.id;
        m_pendingZoneSinceMs = nowMs;
        return ev;
    }

    if ((nowMs - m_pendingZoneSinceMs) < m_settings.holdMs) {
        return ev;
    }

    if (m_settings.assistMode == KandaoAssistMode::Assisted) {
        emit zoneSuggested(zone);
    } else if (m_settings.assistMode == KandaoAssistMode::Auto) {
        const bool cooldownPassed = (m_lastTriggerMs == 0) || ((nowMs - m_lastTriggerMs) >= m_settings.cooldownMs);
        if (cooldownPassed && zone.id != m_lastTriggeredZoneId) {
            m_lastTriggeredZoneId = zone.id;
            m_lastTriggerMs = nowMs;
            emit zoneTriggered(zone);
        }
    }
    return ev;
}

void KandaoClient::onSnapshotTimerTick()
{
    if (!m_liveRunning) {
        return;
    }
    // When OBS is already stitching live RTSP on GPU, skip redundant HTTP JPEG snapshot polling
    // so the Kandao does not waste CPU/bandwidth decoding keyframes every second.
    if (KandaoPanoramaHub::instance().isRtspActive()) {
        return;
    }
    fetchDualSnapshots();
}

void KandaoClient::fetchDualSnapshots()
{
    QString base = m_settings.baseUrl.trimmed();
    if (base.isEmpty()) return;
    if (base.endsWith(QLatin1Char('/'))) base.chop(1);

    const qint64 ts = QDateTime::currentMSecsSinceEpoch();
    if (!m_leftPending) {
        m_leftPending = true;
        QNetworkRequest req{QUrl(QStringLiteral("%1/snapshot/%2.jpg?t=%3").arg(base, m_settings.camLeftId).arg(ts))};
        req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
        req.setTransferTimeout(3500);
        QNetworkReply *rep = m_snapNam.get(req);
        connect(rep, &QNetworkReply::finished, this, [this, rep]() {
            m_leftPending = false;
            if (rep->error() == QNetworkReply::NoError) {
                QImage img;
                if (img.loadFromData(rep->readAll(), "JPEG")) {
                    m_lastLeft = img;
                    tryEmitStitchedFrame();
                }
            }
            rep->deleteLater();
        });
    }

    if (!m_rightPending) {
        m_rightPending = true;
        QNetworkRequest req{QUrl(QStringLiteral("%1/snapshot/%2.jpg?t=%3").arg(base, m_settings.camRightId).arg(ts))};
        req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
        req.setTransferTimeout(3500);
        QNetworkReply *rep = m_snapNam.get(req);
        connect(rep, &QNetworkReply::finished, this, [this, rep]() {
            m_rightPending = false;
            if (rep->error() == QNetworkReply::NoError) {
                QImage img;
                if (img.loadFromData(rep->readAll(), "JPEG")) {
                    m_lastRight = img;
                    tryEmitStitchedFrame();
                }
            }
            rep->deleteLater();
        });
    }
}

void KandaoClient::tryEmitStitchedFrame()
{
    if (m_lastLeft.isNull() || m_lastRight.isNull()) return;
    const QImage pano = m_stitcher.stitch(m_lastLeft, m_lastRight);
    if (!pano.isNull()) {
        emit livePanoramaReady(pano);
    }
}

} // namespace netdev
