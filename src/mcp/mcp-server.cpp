#include "mcp/mcp-server.hpp"

#include <QHostAddress>
#include <QJsonDocument>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QUuid>

namespace netdev {

namespace {

constexpr int kMaxHeader = 64 * 1024;
constexpr int kMaxBody = 8 * 1024 * 1024;

const char *const kProtocols[] = {"2025-06-18", "2025-03-26", "2024-11-05"};

QJsonObject rpcError(const QJsonValue &id, int code, const QString &message)
{
    QJsonObject e;
    e.insert(QStringLiteral("code"), code);
    e.insert(QStringLiteral("message"), message);
    QJsonObject r;
    r.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    r.insert(QStringLiteral("id"), id);
    r.insert(QStringLiteral("error"), e);
    return r;
}

QJsonObject rpcResult(const QJsonValue &id, const QJsonObject &result)
{
    QJsonObject r;
    r.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    r.insert(QStringLiteral("id"), id);
    r.insert(QStringLiteral("result"), result);
    return r;
}

// Takes every {imageBase64, mimeType} out of the answer (recursively) into `images`.
QJsonValue extractImages(const QJsonValue &v, QJsonArray &images)
{
    if (v.isArray()) {
        QJsonArray out;
        for (const QJsonValue x : v.toArray()) {
            out.append(extractImages(x, images));
        }
        return out;
    }
    if (!v.isObject()) {
        return v;
    }
    QJsonObject o = v.toObject();
    const QString b64 = o.value(QStringLiteral("imageBase64")).toString();
    if (!b64.isEmpty()) {
        QJsonObject img;
        img.insert(QStringLiteral("type"), QStringLiteral("image"));
        img.insert(QStringLiteral("data"), b64);
        img.insert(QStringLiteral("mimeType"), o.value(QStringLiteral("mimeType")).toString(QStringLiteral("image/jpeg")));
        images.append(img);
        o.remove(QStringLiteral("imageBase64"));
        o.remove(QStringLiteral("dataUri"));
        o.insert(QStringLiteral("image"), QStringLiteral("attached as image content #%1").arg(images.size()));
    }
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (it.value().isObject() || it.value().isArray()) {
            it.value() = extractImages(it.value(), images);
        }
    }
    return o;
}

} // namespace

QJsonObject mcpToolResultFromJson(const QJsonObject &answer)
{
    QJsonArray images;
    const QJsonObject clean = extractImages(answer, images).toObject();
    QJsonArray content;
    QJsonObject text;
    text.insert(QStringLiteral("type"), QStringLiteral("text"));
    text.insert(QStringLiteral("text"), QString::fromUtf8(QJsonDocument(clean).toJson(QJsonDocument::Indented)));
    content.append(text);
    for (const QJsonValue img : images) {
        content.append(img);
    }
    QJsonObject r;
    r.insert(QStringLiteral("content"), content);
    r.insert(QStringLiteral("structuredContent"), clean);
    r.insert(QStringLiteral("isError"), clean.contains(QStringLiteral("ok")) && !clean.value(QStringLiteral("ok")).toBool());
    return r;
}

McpServer::McpServer(McpToolProvider *provider, QObject *parent)
    : QObject(parent), m_provider(provider), m_server(new QTcpServer(this))
{
    connect(m_server, &QTcpServer::newConnection, this, &McpServer::onNewConnection);
}

McpServer::~McpServer()
{
    close();
}

bool McpServer::listen(quint16 port, QString *error)
{
    close();
    if (!m_server->listen(QHostAddress::LocalHost, port)) {
        if (error) {
            *error = m_server->errorString();
        }
        return false;
    }
    return true;
}

void McpServer::close()
{
    m_server->close();
    const auto sockets = m_conns.keys();
    m_conns.clear();
    for (QTcpSocket *s : sockets) {
        s->disconnect(this);
        s->abort();
        s->deleteLater();
    }
}

bool McpServer::isListening() const
{
    return m_server->isListening();
}

quint16 McpServer::port() const
{
    return m_server->serverPort();
}

bool McpServer::originAllowed(const QByteArray &origin)
{
    if (origin.isEmpty()) {
        return true; // not a browser: MCP clients (Claude Code, the CLI tools) send no Origin
    }
    const QString host = QUrl(QString::fromLatin1(origin)).host().toLower();
    return host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1") || host == QLatin1String("::1");
}

QString McpServer::negotiateProtocol(const QString &requested)
{
    for (const char *p : kProtocols) {
        if (requested == QLatin1String(p)) {
            return requested;
        }
    }
    return QString::fromLatin1(kProtocols[0]);
}

QJsonObject McpServer::handleMessage(const QJsonObject &msg)
{
    const QString method = msg.value(QStringLiteral("method")).toString();
    if (!msg.contains(QStringLiteral("id")) || method.isEmpty()) {
        return QJsonObject(); // a notification (notifications/initialized...) or a response
    }
    const QJsonValue id = msg.value(QStringLiteral("id"));
    const QJsonObject params = msg.value(QStringLiteral("params")).toObject();

    if (method == QLatin1String("initialize")) {
        QJsonObject caps;
        QJsonObject tools;
        tools.insert(QStringLiteral("listChanged"), false);
        caps.insert(QStringLiteral("tools"), tools);
        QJsonObject info;
        info.insert(QStringLiteral("name"), QStringLiteral("obs-network-device"));
        info.insert(QStringLiteral("title"), QStringLiteral("OBS Network Device (PTZ, reference camera, Kandao, face tracking)"));
        info.insert(QStringLiteral("version"), m_provider->serverVersion());
        QJsonObject r;
        r.insert(QStringLiteral("protocolVersion"),
                 negotiateProtocol(params.value(QStringLiteral("protocolVersion")).toString()));
        r.insert(QStringLiteral("capabilities"), caps);
        r.insert(QStringLiteral("serverInfo"), info);
        r.insert(QStringLiteral("instructions"), m_provider->instructions());
        return rpcResult(id, r);
    }
    if (method == QLatin1String("ping")) {
        return rpcResult(id, QJsonObject());
    }
    if (method == QLatin1String("tools/list")) {
        QJsonObject r;
        r.insert(QStringLiteral("tools"), m_provider->tools());
        return rpcResult(id, r);
    }
    if (method == QLatin1String("tools/call")) {
        const QString name = params.value(QStringLiteral("name")).toString();
        bool known = false;
        const QJsonObject answer = m_provider->callTool(name, params.value(QStringLiteral("arguments")).toObject(), known);
        if (!known) {
            return rpcError(id, -32602, QStringLiteral("Unknown tool: %1").arg(name));
        }
        return rpcResult(id, mcpToolResultFromJson(answer));
    }
    return rpcError(id, -32601, QStringLiteral("Method not found: %1").arg(method));
}

void McpServer::onNewConnection()
{
    while (QTcpSocket *s = m_server->nextPendingConnection()) {
        m_conns.insert(s, Conn());
        connect(s, &QTcpSocket::readyRead, this, [this, s]() { onReadyRead(s); });
        connect(s, &QTcpSocket::disconnected, this, [this, s]() {
            m_conns.remove(s);
            s->deleteLater();
        });
    }
}

void McpServer::onReadyRead(QTcpSocket *s)
{
    auto it = m_conns.find(s);
    if (it == m_conns.end()) {
        return;
    }
    it->buffer.append(s->readAll());
    // Several requests may come on one keep-alive connection.
    while (true) {
        it = m_conns.find(s);
        if (it == m_conns.end()) {
            return;
        }
        QByteArray &buf = it->buffer;
        const qsizetype headerEnd = buf.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            if (buf.size() > kMaxHeader) {
                writeResponse(s, 431, "Request Header Fields Too Large", QByteArray(), "text/plain", false);
            }
            return;
        }
        const QList<QByteArray> lines = buf.left(headerEnd).split('\n');
        const QList<QByteArray> requestLine = lines.value(0).trimmed().split(' ');
        if (requestLine.size() < 3) {
            writeResponse(s, 400, "Bad Request", QByteArray(), "text/plain", false);
            return;
        }
        QHash<QByteArray, QByteArray> headers;
        for (int i = 1; i < lines.size(); ++i) {
            const qsizetype colon = lines[i].indexOf(':');
            if (colon > 0) {
                headers.insert(lines[i].left(colon).trimmed().toLower(), lines[i].mid(colon + 1).trimmed());
            }
        }
        if (headers.value("transfer-encoding").toLower().contains("chunked")) {
            writeResponse(s, 411, "Length Required", QByteArray(), "text/plain", false);
            return;
        }
        bool okLen = true;
        const int len = headers.contains("content-length") ? headers.value("content-length").toInt(&okLen) : 0;
        if (!okLen || len < 0 || len > kMaxBody) {
            writeResponse(s, 413, "Payload Too Large", QByteArray(), "text/plain", false);
            return;
        }
        if (buf.size() < headerEnd + 4 + len) {
            return; // the body is still coming
        }
        const QByteArray body = buf.mid(headerEnd + 4, len);
        buf.remove(0, headerEnd + 4 + len);
        const bool keepAlive = headers.value("connection").toLower() != "close" &&
                               requestLine[2].trimmed().toUpper() != "HTTP/1.0";
        handleHttp(s, requestLine[0].toUpper(), requestLine[1], headers, body, keepAlive);
        if (!keepAlive) {
            return;
        }
    }
}

void McpServer::handleHttp(QTcpSocket *s, const QByteArray &method, const QByteArray &rawPath,
                           const QHash<QByteArray, QByteArray> &headers, const QByteArray &body, bool keepAlive)
{
    const QByteArray path = rawPath.left(rawPath.indexOf('?') < 0 ? rawPath.size() : rawPath.indexOf('?'));
    if (!originAllowed(headers.value("origin"))) {
        writeResponse(s, 403, "Forbidden", "Origin not allowed", "text/plain", keepAlive);
        return;
    }
    if (path != "/mcp" && path != "/") {
        writeResponse(s, 404, "Not Found", "MCP endpoint: /mcp", "text/plain", keepAlive);
        return;
    }
    if (method == "GET") {
        // No server-initiated stream: the client polls with POST only.
        writeResponse(s, 405, "Method Not Allowed", QByteArray(), "text/plain", keepAlive, {{"Allow", "POST, DELETE"}});
        return;
    }
    if (method == "DELETE") {
        writeResponse(s, 200, "OK", QByteArray(), "text/plain", keepAlive);
        return;
    }
    if (method != "POST") {
        writeResponse(s, 405, "Method Not Allowed", QByteArray(), "text/plain", keepAlive, {{"Allow", "POST, DELETE"}});
        return;
    }

    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
    if (perr.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
        const QByteArray out =
            QJsonDocument(rpcError(QJsonValue(), -32700, QStringLiteral("Parse error"))).toJson(QJsonDocument::Compact);
        writeResponse(s, 400, "Bad Request", out, "application/json", keepAlive);
        return;
    }

    QList<QPair<QByteArray, QByteArray>> extra;
    bool initialize = false;
    QJsonDocument reply;
    if (doc.isArray()) { // JSON-RPC batch (2025-03-26)
        QJsonArray out;
        for (const QJsonValue m : doc.array()) {
            initialize = initialize || m.toObject().value(QStringLiteral("method")).toString() == QLatin1String("initialize");
            const QJsonObject r = handleMessage(m.toObject());
            if (!r.isEmpty()) {
                out.append(r);
            }
        }
        if (!out.isEmpty()) {
            reply = QJsonDocument(out);
        }
    } else {
        initialize = doc.object().value(QStringLiteral("method")).toString() == QLatin1String("initialize");
        const QJsonObject r = handleMessage(doc.object());
        if (!r.isEmpty()) {
            reply = QJsonDocument(r);
        }
    }
    if (reply.isNull()) {
        writeResponse(s, 202, "Accepted", QByteArray(), "text/plain", keepAlive);
        return;
    }
    if (initialize) {
        m_sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        extra.append({"Mcp-Session-Id", m_sessionId.toLatin1()});
    }
    writeResponse(s, 200, "OK", reply.toJson(QJsonDocument::Compact), "application/json", keepAlive, extra);
}

void McpServer::writeResponse(QTcpSocket *s, int status, const QByteArray &reason, const QByteArray &body,
                              const QByteArray &contentType, bool keepAlive,
                              const QList<QPair<QByteArray, QByteArray>> &extra)
{
    QByteArray head = "HTTP/1.1 " + QByteArray::number(status) + ' ' + reason + "\r\n";
    head += "Content-Type: " + contentType + "\r\n";
    head += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    head += "Cache-Control: no-store\r\n";
    for (const auto &h : extra) {
        head += h.first + ": " + h.second + "\r\n";
    }
    head += keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
    s->write(head + body);
    if (!keepAlive) {
        s->disconnectFromHost();
    }
}

} // namespace netdev
