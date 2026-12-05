#pragma once

#include <QJsonObject>
#include <QString>

class QThread;

namespace netdev {

class McpServer;
class McpToolProvider;

struct McpSettings {
    bool enabled = true;
    int port = 4456; // obs-websocket uses 4455
};

/**
 * The plugin's MCP server: the obs-network-device requests (the same ones as the
 * obs-websocket vendor) as MCP tools on http://127.0.0.1:<port>/mcp, on its own thread.
 * Settings in <module config>/mcp.json.
 */
class McpService {
public:
    static McpService &instance();

    void start(const QString &configDir);
    void stop();

    McpSettings settings() const { return m_settings; }
    // Saves and applies (restarts the listener). Returns false with `error` if it cannot listen.
    bool apply(const McpSettings &s, QString *error = nullptr);

    bool isRunning() const { return m_running; }
    QString lastError() const { return m_lastError; }
    QString endpointUrl() const;
    QString claudeCodeCommand() const;

private:
    McpService() = default;
    void load();
    void save() const;
    bool listen();
    void closeListener();

    QString m_configPath;
    McpSettings m_settings;
    QThread *m_thread = nullptr;
    McpServer *m_server = nullptr;
    McpToolProvider *m_provider = nullptr;
    bool m_running = false;
    QString m_lastError;
};

} // namespace netdev
