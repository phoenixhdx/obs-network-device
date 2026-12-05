#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

class QTcpServer;
class QTcpSocket;

namespace netdev {

// What the MCP server serves: the plugin's control requests (the same ones obs-websocket
// gets through the "obs-network-device" vendor).
class McpToolProvider {
public:
    virtual ~McpToolProvider() = default;
    virtual QString serverVersion() const = 0;
    virtual QString instructions() const = 0;
    // MCP tool definitions: [{name, description, inputSchema}]
    virtual QJsonArray tools() const = 0;
    // Runs a tool; answers like the vendor requests ({ok: true, ...} / {ok: false, error}).
    // `known` = false when there is no such tool. Called on the server's thread.
    virtual QJsonObject callTool(const QString &name, const QJsonObject &arguments, bool &known) = 0;
};

// A vendor-style answer as an MCP tool result: the JSON as text (and structuredContent),
// every {imageBase64, mimeType} in it as an image content item (and out of the text), and
// isError when ok is false.
QJsonObject mcpToolResultFromJson(const QJsonObject &answer);

/**
 * Minimal MCP server, "Streamable HTTP" transport (MCP 2025-03-26 / 2025-06-18), JSON
 * responses only (no SSE stream): POST /mcp with JSON-RPC 2.0 -> application/json; GET ->
 * 405. Methods: initialize, ping, tools/list, tools/call; notifications are accepted (202).
 *
 * Listens on 127.0.0.1 only. No authentication (a local, trusted machine), but requests
 * from web pages (an Origin other than localhost) are refused, as the MCP spec asks, so a
 * browser tab cannot drive the cameras through DNS rebinding.
 *
 * Lives on its own thread in the plugin: tool calls may block waiting for the UI thread.
 */
class McpServer : public QObject {
    Q_OBJECT
public:
    explicit McpServer(McpToolProvider *provider, QObject *parent = nullptr);
    ~McpServer() override;

    bool listen(quint16 port, QString *error = nullptr);
    void close();
    bool isListening() const;
    quint16 port() const;

    // One JSON-RPC message -> its response (empty for notifications and responses).
    QJsonObject handleMessage(const QJsonObject &message);
    static bool originAllowed(const QByteArray &origin);
    static QString negotiateProtocol(const QString &requested);

private:
    struct Conn {
        QByteArray buffer;
    };
    void onNewConnection();
    void onReadyRead(QTcpSocket *socket);
    void handleHttp(QTcpSocket *socket, const QByteArray &method, const QByteArray &path,
                    const QHash<QByteArray, QByteArray> &headers, const QByteArray &body, bool keepAlive);
    static void writeResponse(QTcpSocket *socket, int status, const QByteArray &reason, const QByteArray &body,
                              const QByteArray &contentType, bool keepAlive,
                              const QList<QPair<QByteArray, QByteArray>> &extra = {});

    McpToolProvider *m_provider;
    QTcpServer *m_server;
    QHash<QTcpSocket *, Conn> m_conns;
    QString m_sessionId;
};

} // namespace netdev
