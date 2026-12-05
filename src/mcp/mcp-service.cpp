#include "mcp/mcp-service.hpp"

#include "core/obs-websocket-bridge.hpp"
#include "mcp/mcp-server.hpp"
#include "plugin-support.h"

#include <obs-module.h>

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QMetaObject>
#include <QThread>

#include <algorithm>

namespace netdev {

namespace {

class BridgeToolProvider : public McpToolProvider {
public:
    QString serverVersion() const override { return QString::fromUtf8(PLUGIN_VERSION); }
    QString instructions() const override { return ObsWebSocketBridge::agentInstructions(); }
    QJsonArray tools() const override { return ObsWebSocketBridge::mcpTools(); }
    QJsonObject callTool(const QString &name, const QJsonObject &args, bool &known) override
    {
        return ObsWebSocketBridge::callRequest(name, args, known);
    }
};

} // namespace

McpService &McpService::instance()
{
    static McpService inst;
    return inst;
}

void McpService::start(const QString &configDir)
{
    if (m_thread) {
        return;
    }
    QDir().mkpath(configDir);
    m_configPath = QDir(configDir).filePath(QStringLiteral("mcp.json"));
    load();

    m_provider = new BridgeToolProvider();
    m_thread = new QThread();
    m_thread->setObjectName(QStringLiteral("obs-network-device MCP"));
    m_server = new McpServer(m_provider);
    m_server->moveToThread(m_thread);
    QObject::connect(m_thread, &QThread::finished, m_server, &QObject::deleteLater);
    m_thread->start();

    if (m_settings.enabled) {
        listen();
    }
}

void McpService::stop()
{
    if (!m_thread) {
        return;
    }
    // No blocking call into the server thread here: a tool call there may be waiting for
    // this (UI) thread. The server closes its sockets when deleted, as the thread finishes.
    m_running = false;
    m_thread->quit();
    // A tool call waiting for the UI thread cannot finish now; do not hang OBS's exit on it.
    if (!m_thread->wait(3000)) {
        blog(LOG_WARNING, "[obs-network-device] MCP: el hilo del servidor no termino a tiempo.");
        return; // leak rather than delete objects still in use
    }
    delete m_thread;
    m_thread = nullptr;
    m_server = nullptr;
    delete m_provider;
    m_provider = nullptr;
}

bool McpService::listen()
{
    bool ok = false;
    QString err;
    const quint16 port = static_cast<quint16>(m_settings.port);
    QMetaObject::invokeMethod(
        m_server, [&]() { ok = m_server->listen(port, &err); }, Qt::BlockingQueuedConnection);
    m_running = ok;
    m_lastError = ok ? QString() : err;
    if (ok) {
        blog(LOG_INFO, "[obs-network-device] Servidor MCP en %s (%d herramientas).",
             endpointUrl().toUtf8().constData(), static_cast<int>(ObsWebSocketBridge::mcpTools().size()));
    } else {
        blog(LOG_WARNING, "[obs-network-device] Servidor MCP: no se pudo escuchar en 127.0.0.1:%d: %s", m_settings.port,
             err.toUtf8().constData());
    }
    return ok;
}

void McpService::closeListener()
{
    if (m_server && m_running) {
        QMetaObject::invokeMethod(m_server, [this]() { m_server->close(); }, Qt::BlockingQueuedConnection);
    }
    m_running = false;
}

bool McpService::apply(const McpSettings &s, QString *error)
{
    m_settings.enabled = s.enabled;
    m_settings.port = std::clamp(s.port, 1024, 65535);
    save();
    if (!m_thread) {
        return true;
    }
    closeListener();
    m_lastError.clear();
    if (m_settings.enabled && !listen()) {
        if (error) {
            *error = m_lastError;
        }
        return false;
    }
    return true;
}

QString McpService::endpointUrl() const
{
    return QStringLiteral("http://127.0.0.1:%1/mcp").arg(m_settings.port);
}

QString McpService::claudeCodeCommand() const
{
    return QStringLiteral("claude mcp add --transport http obs-network-device %1").arg(endpointUrl());
}

void McpService::load()
{
    QFile f(m_configPath);
    if (!f.open(QIODevice::ReadOnly)) {
        return;
    }
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    m_settings.enabled = o.value(QStringLiteral("enabled")).toBool(m_settings.enabled);
    m_settings.port = std::clamp(o.value(QStringLiteral("port")).toInt(m_settings.port), 1024, 65535);
}

void McpService::save() const
{
    if (m_configPath.isEmpty()) {
        return;
    }
    QJsonObject o;
    o.insert(QStringLiteral("enabled"), m_settings.enabled);
    o.insert(QStringLiteral("port"), m_settings.port);
    QFile f(m_configPath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(o).toJson());
    }
}

} // namespace netdev
