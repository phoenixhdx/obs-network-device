#include "ui/mcp-settings-dialog.hpp"

#include "mcp/mcp-service.hpp"
#include "ui/refcam-text.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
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
    form->addRow(m_enabled);
    m_port = new QSpinBox(this);
    m_port->setRange(1024, 65535);
    form->addRow(L("Mcp.Port"), m_port);
    layout->addLayout(form);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    layout->addWidget(new QLabel(L("Mcp.ClaudeCode"), this));
    auto *row = new QHBoxLayout();
    m_command = new QLineEdit(this);
    m_command->setReadOnly(true);
    row->addWidget(m_command, 1);
    auto *copy = new QPushButton(L("Mcp.Copy"), this);
    row->addWidget(copy);
    layout->addLayout(row);
    connect(copy, &QPushButton::clicked, this, [this]() { QApplication::clipboard()->setText(m_command->text()); });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, this);
    layout->addWidget(buttons);
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, &McpSettingsDialog::onApply);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    const McpSettings s = McpService::instance().settings();
    m_enabled->setChecked(s.enabled);
    m_port->setValue(s.port);
    refresh();
    resize(560, sizeHint().height());
}

void McpSettingsDialog::refresh()
{
    McpService &svc = McpService::instance();
    if (svc.isRunning()) {
        m_status->setText(L("Mcp.Running").arg(svc.endpointUrl()));
    } else if (!svc.lastError().isEmpty()) {
        m_status->setText(L("Mcp.Failed").arg(svc.lastError()));
    } else {
        m_status->setText(L("Mcp.Stopped"));
    }
    m_command->setText(svc.claudeCodeCommand());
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
