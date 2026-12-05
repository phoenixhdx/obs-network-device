#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;

namespace netdev {

// Tools > "obs-network-device: MCP server": enable it, its port, and ready-to-copy client configs.
class McpSettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit McpSettingsDialog(QWidget *parent = nullptr);

private:
    void refresh();
    void updateSnippet();
    void onApply();

    QCheckBox *m_enabled = nullptr;
    QSpinBox *m_port = nullptr;
    QLabel *m_status = nullptr;
    QComboBox *m_clientCombo = nullptr;
    QPlainTextEdit *m_snippet = nullptr;
    QPushButton *m_copyBtn = nullptr;
};

} // namespace netdev
