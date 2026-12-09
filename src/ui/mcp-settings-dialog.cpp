#include "ui/mcp-settings-dialog.hpp"

#include "core/obs-websocket-bridge.hpp"
#include "mcp/mcp-service.hpp"
#include "ui/refcam-text.hpp"
#include "ui/ui-icons.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

namespace netdev {

McpSettingsDialog::McpSettingsDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(L("Mcp.Title"));
    auto *layout = new QVBoxLayout(this);

    auto *intro = new QLabel(L("Mcp.Intro"), this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto *form = new QFormLayout();
    m_enabled = new QCheckBox(L("Mcp.Enabled"), this);
    m_enabled->setToolTip(L("Mcp.EnabledTip"));
    form->addRow(m_enabled);

    m_port = new QSpinBox(this);
    m_port->setRange(1024, 65535);
    m_port->setToolTip(L("Mcp.PortTip"));
    form->addRow(L("Mcp.Port"), m_port);

    m_clientCombo = new QComboBox(this);
    m_clientCombo->addItem(QStringLiteral("Claude Code (CLI)"), QStringLiteral("claude_code"));
    m_clientCombo->addItem(QStringLiteral("Antigravity CLI (~/.gemini/antigravity-cli/mcp_config.json)"),
                           QStringLiteral("antigravity"));
    m_clientCombo->addItem(QStringLiteral("OpenCode (opencode.json)"), QStringLiteral("opencode"));
    m_clientCombo->addItem(QStringLiteral("Streamable HTTP Endpoint URL"), QStringLiteral("url"));
    form->addRow(L("Mcp.ClientLabel"), m_clientCombo);
    layout->addLayout(form);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    layout->addWidget(new QLabel(L("Mcp.ClaudeCode"), this));
    m_snippet = new QPlainTextEdit(this);
    m_snippet->setReadOnly(true);
    m_snippet->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_snippet->setFixedHeight(110);
    layout->addWidget(m_snippet);

    auto *copyRow = new QHBoxLayout();
    copyRow->addStretch();
    m_copyBtn = new QPushButton(ui::makeIcon(ui::IconKind::Save), L("Mcp.Copy"), this);
    m_copyBtn->setToolTip(L("Mcp.CopyTip"));
    copyRow->addWidget(m_copyBtn);
    layout->addLayout(copyRow);

    connect(m_copyBtn, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(m_snippet->toPlainText());
        m_copyBtn->setText(L("Mcp.Copied"));
        QTimer::singleShot(1400, this, [this]() { m_copyBtn->setText(L("Mcp.Copy")); });
    });
    connect(m_clientCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { updateSnippet(); });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, this);
    if (QPushButton *ap = buttons->button(QDialogButtonBox::Apply)) {
        ap->setIcon(ui::makeIcon(ui::IconKind::Check));
        ap->setToolTip(QStringLiteral("Aplica el puerto y estado del servidor MCP."));
    }
    if (QPushButton *cl = buttons->button(QDialogButtonBox::Close)) {
        cl->setIcon(ui::makeIcon(ui::IconKind::Close));
        cl->setToolTip(QStringLiteral("Cierra la configuración MCP."));
    }
    layout->addWidget(buttons);
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, &McpSettingsDialog::onApply);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    const McpSettings s = McpService::instance().settings();
    m_enabled->setChecked(s.enabled);
    m_port->setValue(s.port);
    refresh();
    resize(620, sizeHint().height());
}

void McpSettingsDialog::refresh()
{
    McpService &svc = McpService::instance();
    const int toolCount = static_cast<int>(ObsWebSocketBridge::mcpTools().size());
    const QString toolsBadge = L("Mcp.ToolsCount").arg(toolCount);
    if (svc.isRunning()) {
        m_status->setText(QStringLiteral("%1 · %2").arg(L("Mcp.Running").arg(svc.endpointUrl()), toolsBadge));
    } else if (!svc.lastError().isEmpty()) {
        m_status->setText(L("Mcp.Failed").arg(svc.lastError()));
    } else {
        m_status->setText(QStringLiteral("%1 · %2").arg(L("Mcp.Stopped"), toolsBadge));
    }
    updateSnippet();
}

void McpSettingsDialog::updateSnippet()
{
    McpService &svc = McpService::instance();
    const QString url = svc.endpointUrl();
    const QString preset = m_clientCombo->currentData().toString();
    if (preset == QLatin1String("claude_code")) {
        m_snippet->setPlainText(svc.claudeCodeCommand());
    } else if (preset == QLatin1String("antigravity")) {
        m_snippet->setPlainText(QStringLiteral("{\n"
                                               "  \"mcpServers\": {\n"
                                               "    \"obs-network-device\": {\n"
                                               "      \"serverUrl\": \"%1\"\n"
                                               "    }\n"
                                               "  }\n"
                                               "}")
                                    .arg(url));
    } else if (preset == QLatin1String("opencode")) {
        m_snippet->setPlainText(QStringLiteral("{\n"
                                               "  \"mcp\": {\n"
                                               "    \"obs-network-device\": {\n"
                                               "      \"type\": \"remote\",\n"
                                               "      \"url\": \"%1\"\n"
                                               "    }\n"
                                               "  }\n"
                                               "}")
                                    .arg(url));
    } else {
        m_snippet->setPlainText(url);
    }
}

void McpSettingsDialog::onApply()
{
    McpSettings s;
    s.enabled = m_enabled->isChecked();
    s.port = m_port->value();
    McpService::instance().apply(s);
    refresh();
}

} // namespace netdev
