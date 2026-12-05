#pragma once

#include <QDialog>

class QCheckBox;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace netdev {

// Tools > "obs-network-device: MCP server": enable it, its port, and how to add it to Claude Code.
class McpSettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit McpSettingsDialog(QWidget *parent = nullptr);

private:
    void refresh();
    void onApply();

    QCheckBox *m_enabled;
    QSpinBox *m_port;
    QLabel *m_status;
    QLineEdit *m_command;
};

} // namespace netdev
