#include "core/mdns-browser.hpp"

#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QUdpSocket>
#include <QVariant>

namespace netdev {

namespace {

const QHostAddress kGroup(QStringLiteral("224.0.0.251"));
constexpr quint16 kPort = 5353;
constexpr quint16 kClassIn = 1;

quint16 be16(const QByteArray &p, int at)
{
    return static_cast<quint16>((static_cast<quint8>(p[at]) << 8) | static_cast<quint8>(p[at + 1]));
}

quint32 be32(const QByteArray &p, int at)
{
    return (static_cast<quint32>(be16(p, at)) << 16) | be16(p, at + 2);
}

void put16(QByteArray &p, quint16 v)
{
    p.append(static_cast<char>(v >> 8));
    p.append(static_cast<char>(v & 0xff));
}

// Reads a (possibly compressed) name at `pos`; on success `pos` is past it.
bool readName(const QByteArray &p, int &pos, QStringList &labels)
{
    labels.clear();
    int at = pos;
    bool jumped = false;
    int hops = 0;
    while (true) {
        if (at >= p.size()) {
            return false;
        }
        const quint8 len = static_cast<quint8>(p[at]);
        if ((len & 0xC0) == 0xC0) {
            if (at + 1 >= p.size() || ++hops > 32) {
                return false;
            }
            const int off = ((len & 0x3F) << 8) | static_cast<quint8>(p[at + 1]);
            if (!jumped) {
                pos = at + 2;
            }
            jumped = true;
            at = off;
            continue;
        }
        if (len & 0xC0) {
            return false; // reserved label types
        }
        if (len == 0) {
            if (!jumped) {
                pos = at + 1;
            }
            return true;
        }
        if (at + 1 + len > p.size() || labels.size() >= 128) {
            return false;
        }
        labels << QString::fromUtf8(p.constData() + at + 1, len);
        at += 1 + len;
    }
}

QList<QNetworkInterface> multicastInterfaces()
{
    QList<QNetworkInterface> out;
    for (const QNetworkInterface &i : QNetworkInterface::allInterfaces()) {
        const auto f = i.flags();
        if (!f.testFlag(QNetworkInterface::IsUp) || !f.testFlag(QNetworkInterface::IsRunning) ||
            !f.testFlag(QNetworkInterface::CanMulticast) || f.testFlag(QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &e : i.addressEntries()) {
            if (e.ip().protocol() == QAbstractSocket::IPv4Protocol) {
                out << i;
                break;
            }
        }
    }
    return out;
}

} // namespace

QStringList MdnsBrowser::splitName(const QString &dotted)
{
    QStringList labels = dotted.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    if (labels.isEmpty() || labels.last().compare(QLatin1String("local"), Qt::CaseInsensitive) != 0) {
        labels << QStringLiteral("local");
    }
    return labels;
}

QString MdnsBrowser::nameKey(const QStringList &labels)
{
    return labels.join(QChar(0x1f)).toLower(); // a label may contain dots
}

QByteArray MdnsBrowser::buildQuery(const QVector<QPair<QStringList, quint16>> &questions)
{
    QByteArray p;
    put16(p, 0); // id: 0 in mDNS
    put16(p, 0); // flags: standard query
    put16(p, static_cast<quint16>(questions.size()));
    put16(p, 0);
    put16(p, 0);
    put16(p, 0);
    for (const auto &q : questions) {
        for (const QString &l : q.first) {
            const QByteArray b = l.toUtf8().left(63);
            p.append(static_cast<char>(b.size()));
            p.append(b);
        }
        p.append('\0');
        put16(p, q.second);
        put16(p, kClassIn); // QU bit clear: answers go to the group (or to us, legacy unicast)
    }
    return p;
}

bool MdnsBrowser::parsePacket(const QByteArray &p, QVector<MdnsRecord> &records)
{
    records.clear();
    if (p.size() < 12) {
        return false;
    }
    if (!(static_cast<quint8>(p[2]) & 0x80)) {
        return false; // a query (ours looped back, or someone else's)
    }
    const int qd = be16(p, 4);
    const int rr = be16(p, 6) + be16(p, 8) + be16(p, 10);
    int pos = 12;
    QStringList labels;
    for (int i = 0; i < qd; ++i) {
        if (!readName(p, pos, labels) || pos + 4 > p.size()) {
            return false;
        }
        pos += 4;
    }
    for (int i = 0; i < rr; ++i) {
        MdnsRecord r;
        if (!readName(p, pos, r.name) || pos + 10 > p.size()) {
            return false;
        }
        r.type = be16(p, pos);
        r.ttl = be32(p, pos + 4);
        const int rdlen = be16(p, pos + 8);
        const int rdata = pos + 10;
        if (rdata + rdlen > p.size()) {
            return false;
        }
        pos = rdata + rdlen;
        int at = rdata;
        switch (r.type) {
        case MdnsRecord::PTR:
            if (!readName(p, at, r.target)) {
                continue;
            }
            break;
        case MdnsRecord::SRV:
            if (rdlen < 7) {
                continue;
            }
            r.port = be16(p, rdata + 4);
            at = rdata + 6;
            if (!readName(p, at, r.target)) {
                continue;
            }
            break;
        case MdnsRecord::TXT:
            while (at < rdata + rdlen) {
                const int len = static_cast<quint8>(p[at]);
                if (at + 1 + len > rdata + rdlen) {
                    break;
                }
                const QString s = QString::fromUtf8(p.constData() + at + 1, len);
                at += 1 + len;
                if (s.isEmpty()) {
                    continue;
                }
                const qsizetype eq = s.indexOf(QLatin1Char('='));
                r.txt.insert((eq < 0 ? s : s.left(eq)).toLower(), eq < 0 ? QString() : s.mid(eq + 1));
            }
            break;
        case MdnsRecord::A:
            if (rdlen != 4) {
                continue;
            }
            r.address = QHostAddress(be32(p, rdata));
            break;
        default:
            continue; // AAAA, NSEC, ...: not needed
        }
        records << r;
    }
    return true;
}

MdnsBrowser::MdnsBrowser(QObject *parent) : QObject(parent)
{
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this]() {
        // Whatever has its SRV is good enough now (the TXT may have been dropped).
        for (Instance &in : m_instances) {
            if (!in.emitted && in.hasSrv) {
                in.hasTxt = true;
            }
        }
        resolvePending();
        stop();
        emit finished();
    });
    // Repeat the PTR questions: mDNS is UDP, and responders delay their answers.
    connect(&m_resend, &QTimer::timeout, this, [this]() {
        QVector<QPair<QStringList, quint16>> qs;
        for (const QString &t : m_types) {
            qs.append({splitName(t), MdnsRecord::PTR});
        }
        sendQueries(qs);
        if (++m_resends >= 2) {
            m_resend.stop();
        }
    });
}

MdnsBrowser::~MdnsBrowser()
{
    stop();
}

bool MdnsBrowser::browse(const QStringList &serviceTypes, int timeoutMs)
{
    stop();
    m_types.clear();
    for (const QString &t : serviceTypes) {
        m_types << splitName(t).join(QLatin1Char('.'));
    }
    m_instances.clear();
    m_hosts.clear();
    m_hostQueried.clear();

    m_socket = new QUdpSocket(this);
    m_shared5353 = m_socket->bind(QHostAddress::AnyIPv4, kPort,
                                  QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
    if (m_shared5353) {
        for (const QNetworkInterface &i : multicastInterfaces()) {
            m_socket->joinMulticastGroup(kGroup, i);
        }
    } else {
        delete m_socket;
        m_socket = new QUdpSocket(this);
        if (!m_socket->bind(QHostAddress::AnyIPv4, 0)) {
            delete m_socket;
            m_socket = nullptr;
            return false;
        }
    }
    m_socket->setSocketOption(QAbstractSocket::MulticastTtlOption, QVariant(255));
    connect(m_socket, &QUdpSocket::readyRead, this, &MdnsBrowser::onReadyRead);

    m_running = true;
    m_resends = 0;
    QVector<QPair<QStringList, quint16>> qs;
    for (const QString &t : m_types) {
        qs.append({splitName(t), MdnsRecord::PTR});
    }
    sendQueries(qs);
    m_resend.start(1000);
    m_timeout.start(std::max(500, timeoutMs));
    return true;
}

void MdnsBrowser::stop()
{
    m_timeout.stop();
    m_resend.stop();
    m_running = false;
    if (m_socket) {
        m_socket->close();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
}

void MdnsBrowser::sendQueries(const QVector<QPair<QStringList, quint16>> &questions)
{
    if (!m_socket || questions.isEmpty()) {
        return;
    }
    const QByteArray q = buildQuery(questions);
    const QList<QNetworkInterface> ifs = multicastInterfaces();
    if (ifs.isEmpty()) {
        m_socket->writeDatagram(q, kGroup, kPort);
        return;
    }
    for (const QNetworkInterface &i : ifs) {
        m_socket->setMulticastInterface(i);
        m_socket->writeDatagram(q, kGroup, kPort);
    }
}

void MdnsBrowser::onReadyRead()
{
    while (m_socket && m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram d = m_socket->receiveDatagram();
        QVector<MdnsRecord> records;
        if (parsePacket(d.data(), records)) {
            QHostAddress from = d.senderAddress();
            if (from.protocol() != QAbstractSocket::IPv4Protocol) {
                bool ok = false;
                const quint32 v4 = from.toIPv4Address(&ok); // ::ffff:a.b.c.d
                from = ok ? QHostAddress(v4) : QHostAddress();
            }
            absorb(records, from);
        }
    }
    resolvePending();
}

void MdnsBrowser::absorb(const QVector<MdnsRecord> &records, const QHostAddress &from)
{
    // PTRs first: the SRV/TXT of an instance often come in the same packet.
    for (const MdnsRecord &r : records) {
        if (r.type != MdnsRecord::PTR || r.ttl == 0) {
            continue;
        }
        const QString type = r.name.join(QLatin1Char('.'));
        int idx = -1;
        for (int i = 0; i < m_types.size() && idx < 0; ++i) {
            if (m_types.at(i).compare(type, Qt::CaseInsensitive) == 0) {
                idx = i;
            }
        }
        if (idx < 0 || r.target.size() < 2) {
            continue;
        }
        const QString key = nameKey(r.target);
        if (!m_instances.contains(key)) {
            Instance in;
            in.name = r.target;
            in.type = m_types.at(idx);
            m_instances.insert(key, in);
        }
    }
    for (const MdnsRecord &r : records) {
        if (r.ttl == 0) {
            continue; // goodbye
        }
        if (r.type == MdnsRecord::A) {
            m_hosts.insert(nameKey(r.name), r.address);
            continue;
        }
        auto it = m_instances.find(nameKey(r.name));
        if (it == m_instances.end()) {
            continue;
        }
        if (r.type == MdnsRecord::SRV) {
            it->hasSrv = true;
            it->target = r.target;
            it->port = r.port;
            it->srvFrom = from;
        } else if (r.type == MdnsRecord::TXT) {
            it->hasTxt = true;
            it->txt = r.txt;
        }
    }
}

void MdnsBrowser::resolvePending()
{
    QVector<QPair<QStringList, quint16>> qs;
    for (Instance &in : m_instances) {
        if (in.emitted) {
            continue;
        }
        if (!in.hasSrv || !in.hasTxt) {
            if (!in.queried) {
                in.queried = true;
                qs.append({in.name, MdnsRecord::SRV});
                qs.append({in.name, MdnsRecord::TXT});
            }
            continue;
        }
        QHostAddress addr = m_hosts.value(nameKey(in.target));
        if (addr.isNull()) {
            const QString hk = nameKey(in.target);
            if (!m_hostQueried.contains(hk)) {
                m_hostQueried.insert(hk);
                qs.append({in.target, MdnsRecord::A});
            }
            addr = in.srvFrom; // in mDNS the responder is the device itself
        }
        if (addr.isNull()) {
            continue;
        }
        in.emitted = true;
        MdnsService s;
        s.serviceType = in.type.endsWith(QLatin1String(".local")) ? in.type.chopped(6) : in.type;
        s.instance = in.name.value(0);
        s.host = in.target.join(QLatin1Char('.'));
        s.address = addr.toString();
        s.port = in.port;
        s.txt = in.txt;
        emit serviceFound(s);
    }
    sendQueries(qs);
}

} // namespace netdev
