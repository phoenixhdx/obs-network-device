#pragma once

#include "core/mdns-browser.hpp"

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QStringList>

namespace netdev {

// A Kandao Meeting Pro running the PhoenixHDX "Kandao MultiStreamer" Android app.
struct KandaoDevice {
    QString name;     // its mDNS name ("Kandao-MultiStreamer", set in its web panel)
    QString baseUrl;  // http://ip:webPort, what KandaoSettings::baseUrl wants
    QString address;
    quint16 port = 0;
    QStringList cameras; // ids it streams ("0", "2", "3")
    QString onvifUrl;    // its ONVIF device service (its cameras also show up in the ONVIF scan)
};

/**
 * Finds the Kandaos on the network. The app publishes _kandao._tcp, and a generic
 * _http._tcp (the only one in older builds; NsdManager, web port 8088, TXT
 * cameras/basePort/res/format). Every candidate is confirmed with GET /api/status: only
 * the app answers it with its channels. The same Kandao on both types is reported once.
 */
class KandaoDiscovery : public QObject {
    Q_OBJECT
public:
    explicit KandaoDiscovery(QObject *parent = nullptr);

    bool start(int timeoutMs = 3000);
    bool isRunning() const { return m_browsing || m_pending > 0; }

    // True for the /api/status answer of the app; fills what it can into `dev`.
    static bool parseStatus(const QJsonObject &status, KandaoDevice &dev);
    // A cheap pre-filter on the mDNS TXT (the app's keys), to skip printers and routers.
    static bool looksLikeMultiStreamer(const MdnsService &s);

signals:
    void kandaoFound(const netdev::KandaoDevice &device);
    void finished();

private:
    void onService(const MdnsService &s);
    void maybeFinish();

    MdnsBrowser m_browser;
    QNetworkAccessManager m_nam;
    QSet<QString> m_seen;
    bool m_browsing = false;
    int m_pending = 0;
};

} // namespace netdev
