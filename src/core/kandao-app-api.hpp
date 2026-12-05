#pragma once

#include "core/kandao-discovery.hpp"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMutex>
#include <QString>
#include <QStringList>

namespace netdev {

// One answer of the Kandao MultiStreamer app's HTTP API.
struct KandaoHttpResult {
    bool ok = false;     // transport ok and HTTP 2xx
    int status = 0;      // HTTP status (0: no answer)
    QByteArray body;
    QJsonObject json;    // the body when it is a JSON object
    QHash<QByteArray, QByteArray> headers; // lower-case names
    QString error;
};

/**
 * Synchronous client for the HTTP API of the PhoenixHDX "Kandao MultiStreamer" app
 * (kandao-multistreamer/WebServer.java). Meant for request handlers that run off the UI
 * thread (obs-websocket's, the MCP server's): it runs its own short event loop.
 */
class KandaoAppApi {
public:
    static constexpr int kDefaultPort = 8088;

    // "192.168.1.50" / "192.168.1.50:8088" / "http://.../" -> "http://192.168.1.50:8088"
    static QString normalizeBaseUrl(const QString &device);

    static KandaoHttpResult get(const QString &baseUrl, const QString &pathAndQuery, int timeoutMs = 5000);
    static KandaoHttpResult post(const QString &baseUrl, const QString &path, const QJsonObject &body,
                                 int timeoutMs = 10000);

    // The hardware controls POST /api/kandao/param accepts, and the streaming settings
    // POST /api/config accepts (StreamerConfig.applyJson).
    static const QStringList &controlKeys();
    static const QStringList &configKeys();
    // Only the given keys of `args` (in that order).
    static QJsonObject pick(const QJsonObject &args, const QStringList &keys);

    // Runs a network scan (mDNS + /api/status) on the calling thread; blocks up to timeoutMs.
    static QList<KandaoDevice> discover(int timeoutMs = 2500);
};

/**
 * The Kandaos the plugin knows (found by a scan, or used by URL), so a request can name one
 * by its mDNS name, host or URL. Thread-safe.
 */
class KandaoDirectory {
public:
    static KandaoDirectory &instance();

    void remember(const KandaoDevice &d);
    QList<KandaoDevice> devices() const;
    void clear();

    // `device` empty -> `fallbackBaseUrl` (the PTZ console's Kandao) or the only known one.
    // Otherwise a known name (case-insensitive), a host or a URL. Empty with `error` if none.
    QString resolve(const QString &device, const QString &fallbackBaseUrl, QString *error = nullptr) const;

private:
    KandaoDirectory() = default;
    mutable QMutex m_mutex;
    QList<KandaoDevice> m_devices;
};

} // namespace netdev
