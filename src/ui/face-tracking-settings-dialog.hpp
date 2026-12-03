#pragma once

#include "facetrack/face-settings.hpp"

#include <QDialog>
#include <QString>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace netdev {

// Face tracking settings: models (bundled YuNet / SFace, or user-supplied InsightFace
// SCRFD / ArcFace with its license notice), ONNX Runtime, control behaviour and the video
// delay of the selected PTZ.
class FaceTrackingSettingsDialog : public QDialog {
    Q_OBJECT

public:
    FaceTrackingSettingsDialog(const FaceTrackingSettings &settings, const QString &ptzKey, const QString &ptzName,
                               const QString &engineStatus, QWidget *parent = nullptr);

    FaceTrackingSettings settings() const;

private:
    void updateLicenseNotice();
    QLineEdit *pathRow(QFormLayout *form, const QString &label, const QString &value, const QString &filter);

    FaceTrackingSettings m_s;
    QString m_ptzKey;
    QComboBox *m_detector = nullptr;
    QLineEdit *m_detectorPath = nullptr;
    QComboBox *m_recognizer = nullptr;
    QLineEdit *m_recognizerPath = nullptr;
    QLabel *m_license = nullptr;
    QLineEdit *m_runtime = nullptr;
    QCheckBox *m_gpu = nullptr;
    QSpinBox *m_threads = nullptr;
    QDoubleSpinBox *m_threshold = nullptr;
    QCheckBox *m_keepOnProgram = nullptr;
    QComboBox *m_control = nullptr;
    QDoubleSpinBox *m_maxSpeed = nullptr;
    QSpinBox *m_searchTimeout = nullptr;
    QSpinBox *m_refFps = nullptr;
    QSpinBox *m_ptzFps = nullptr;
    QSpinBox *m_latency = nullptr;
    QCheckBox *m_showPtzView = nullptr;
};

} // namespace netdev
