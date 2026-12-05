#pragma once

#include <QDialog>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace netdev {

class HdxOutputDialog : public QDialog {
    Q_OBJECT
public:
    explicit HdxOutputDialog(QWidget *parent = nullptr);

private:
    void onFetchFromHdx();
    void onSetDvi2Secondary();
    void onToggleDvi1();
    void onToggleDvi2();
    void saveFields();
    void refreshButtons();

    QLineEdit *m_hdxUrl = nullptr;
    QLineEdit *m_secret = nullptr;
    QLabel *m_statusLabel = nullptr;

    QLineEdit *m_dvi1Url = nullptr;
    QSpinBox *m_dvi1Bitrate = nullptr;
    QPushButton *m_dvi1Btn = nullptr;

    QLineEdit *m_dvi2Url = nullptr;
    QSpinBox *m_dvi2Bitrate = nullptr;
    QPushButton *m_dvi2Btn = nullptr;
    QPushButton *m_dvi2ModeBtn = nullptr;

    QSpinBox *m_latencyMs = nullptr;
    QCheckBox *m_enableAudio = nullptr;
};

} // namespace netdev
