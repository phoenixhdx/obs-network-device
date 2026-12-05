#pragma once

#include <QDialog>
#include <QString>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;

namespace netdev {

class HdxOutputDialog : public QDialog {
    Q_OBJECT
public:
    explicit HdxOutputDialog(QWidget *parent = nullptr, const QString &selectDeviceId = {});

private:
    void reloadDeviceList(const QString &selectId = {});
    void loadDeviceIntoForm(const QString &deviceId);
    void saveCurrentForm();
    void refreshObsSourcesCombos();
    void refreshButtons();

    void onScanHdx();
    void onAddManualHdx();
    void onRemoveHdx();
    void onFetchFromHdx();
    void onSetDvi2Secondary();
    void onToggleDvi1();
    void onToggleDvi2();
    void onReadAudioMatrix();
    void onApplyAudioMatrix(bool usePatch);

    QString m_currentDeviceId;
    bool m_loadingForm = false;

    QListWidget *m_deviceList = nullptr;
    QLineEdit *m_nameEdit = nullptr;
    QLineEdit *m_hdxUrl = nullptr;
    QLineEdit *m_secret = nullptr;
    QLabel *m_statusLabel = nullptr;

    QLineEdit *m_dvi1Url = nullptr;
    QComboBox *m_dvi1Source = nullptr;
    QSpinBox *m_dvi1Bitrate = nullptr;
    QPushButton *m_dvi1Btn = nullptr;

    QLineEdit *m_dvi2Url = nullptr;
    QComboBox *m_dvi2Source = nullptr;
    QSpinBox *m_dvi2Bitrate = nullptr;
    QPushButton *m_dvi2Btn = nullptr;
    QPushButton *m_dvi2ModeBtn = nullptr;

    QSpinBox *m_latencyMs = nullptr;
    QCheckBox *m_enableAudio = nullptr;

    QPlainTextEdit *m_audioMatrixEdit = nullptr;
    QLabel *m_audioStatusLabel = nullptr;
};

} // namespace netdev
