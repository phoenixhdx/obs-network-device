#pragma once

#include <QHostAddress>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

class QUdpSocket;

namespace netdev {

// One instance of a DNS-SD service ("Kandao-MultiStreamer" on _http._tcp).
struct MdnsService {
    QString serviceType;  // "_http._tcp" (without ".local")
    QString instance;     // first label: "Kandao-MultiStreamer"
    QString host;         // SRV target: "android-1234.local"
    QString address;      // IPv4 (from the A record, else from who answered)
    quint16 port = 0;     // from the SRV
    QMap<QString, QString> txt;
};

// A resource record of an mDNS answer (only what browsing needs).
struct MdnsRecord {
    enum Type : quint16 { A = 1, PTR = 12, TXT = 16, AAAA = 28, SRV = 33 };
    QStringList name; // labels
    quint16 type = 0;
    quint32 ttl = 0;
    QStringList target;           // PTR / SRV target
    quint16 port = 0;             // SRV
    QHostAddress address;         // A
    QMap<QString, QString> txt;   // TXT (key lowercase -> value; a bare key -> "")
};

/**
 * One-shot DNS-SD browser over mDNS (RFC 6762/6763) with Qt sockets, for the scan of the
 * device explorer and the Kandao settings: asks PTR for each service type on every IPv4
 * multicast interface, then SRV/TXT/A for whatever the answers left out.
 *
 * Listens on 5353 shared with the system responder (avahi, Bonjour) so multicast answers
 * arrive too: not every responder answers a "legacy unicast" query (Android's NsdManager);
 * if 5353 cannot be shared it falls back to an ephemeral port (legacy unicast, RFC 6762 §6.7).
 */
class MdnsBrowser : public QObject {
    Q_OBJECT
public:
    explicit MdnsBrowser(QObject *parent = nullptr);
    ~MdnsBrowser() override;

    // serviceTypes like "_http._tcp", "_hdx._tcp". Emits serviceFound once per instance,
    // then finished after timeoutMs.
    bool browse(const QStringList &serviceTypes, int timeoutMs = 3000);
    void stop();
    bool isRunning() const { return m_running; }

    // Wire format helpers (public for the tests).
    static QByteArray buildQuery(const QVector<QPair<QStringList, quint16>> &questions);
    static bool parsePacket(const QByteArray &packet, QVector<MdnsRecord> &records);
    static QStringList splitName(const QString &dotted); // "_http._tcp.local" -> labels
    static QString nameKey(const QStringList &labels);   // lowercase, for maps

signals:
    void serviceFound(const netdev::MdnsService &service);
    void finished();

private:
    void sendQueries(const QVector<QPair<QStringList, quint16>> &questions);
    void onReadyRead();
    void absorb(const QVector<MdnsRecord> &records, const QHostAddress &from);
    void resolvePending();

    QUdpSocket *m_socket = nullptr;
    bool m_running = false;
    bool m_shared5353 = false;
    QTimer m_timeout;
    QTimer m_resend;
    int m_resends = 0;
    QStringList m_types; // requested types, keys ("_http._tcp.local")

    struct Instance {
        QStringList name;
        QString type; // requested type key
        bool hasSrv = false;
        QStringList target;
        quint16 port = 0;
        QMap<QString, QString> txt;
        bool hasTxt = false;
        QHostAddress srvFrom; // who answered the SRV (fallback address)
        bool queried = false;
        bool emitted = false;
    };
    QMap<QString, Instance> m_instances; // by instance key
    QMap<QString, QHostAddress> m_hosts; // host key -> IPv4
    QSet<QString> m_hostQueried;
};

} // namespace netdev
