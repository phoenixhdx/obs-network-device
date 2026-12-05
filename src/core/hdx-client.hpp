#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

namespace netdev {

struct HdxDiscoveredDevice {
    QString id;
    QString name;
    QString host;
    quint16 port = 8080;
    QString baseUrl;
    QString serviceType;
};

struct HdxRxInfo {
    bool ok = false;
    QString baseUrl;
    bool enabled = false;
    bool receiverUp = false;
    QString key;
    QString keyMode;
    int srtLatencyMs = 80;
    int rtmpPort = 1935;
    int srtPort = 9000;
    QString dvi1SrtUrl;
    QString dvi1RtmpUrl;
    QString dvi2SrtUrl;
    QString dvi2RtmpUrl;
    bool dvi2Enabled = false;
    QString dvi2Why;
    QJsonObject raw;
    QString error;
};

/**
 * Synchronous HTTP/HTTPS client for the PhoenixHDX admin API (/api/v1/auth/login,
 * /api/v1/rx, /api/v1/rx/state, /api/v1/screen/dvi2/mode).
 *
 * Accepts self-signed HTTPS certificates on the local LAN HDX appliance.
 */
class HdxClient {
public:
    static QString normalizeBaseUrl(const QString &hostOrUrl);

    // Authenticates (optional admin password or Bearer token) and fetches GET /api/v1/rx.
    static HdxRxInfo fetchRxInfo(const QString &hostOrUrl, const QString &passwordOrToken = {}, int timeoutMs = 5000);

    // Fetches GET /api/v1/rx/state (live receiver telemetry).
    static QJsonObject fetchRxState(const QString &hostOrUrl, const QString &passwordOrToken = {}, int timeoutMs = 5000);

    // Switches DVI 2 mode: "espejo" or "secundaria" (PUT /api/v1/screen/dvi2/mode).
    static bool setDvi2Mode(const QString &hostOrUrl, const QString &passwordOrToken, const QString &mode,
                            QString *errorOut = nullptr, int timeoutMs = 5000);

    // Parses a GET /api/v1/rx JSON object into HdxRxInfo (unit-testable without network).
    static HdxRxInfo parseRxInfoJson(const QString &baseUrl, const QJsonObject &obj);

    // Discovers PhoenixHDX appliances via mDNS (_hdx._tcp.local & _hdxtp._tcp.local).
    static QList<HdxDiscoveredDevice> discover(int timeoutMs = 2000);
};

} // namespace netdev
