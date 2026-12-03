#pragma once

#include "core/device-types.hpp"
#include "onvif/onvif-client.hpp"
#include "refcam/fov-model.hpp"
#include "refcam/mapping-model.hpp"
#include "refcam/reference-store.hpp"
#include "ui/obs-source-helpers.hpp"

#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QVector>
#include <QWidget>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QSlider;

namespace netdev {

class ReferenceViewWidget;
class ReferenceCalibrationWizard;

// Dock "Reference camera (PTZ)": live view of any OBS source used as a fixed overview.
// Click = center the chosen PTZ there, drag a box = center + zoom so the box fills the PTZ
// view. Every associated PTZ's current view is drawn as a colored outline.
class ReferenceDockWidget : public QWidget {
    Q_OBJECT

public:
    ReferenceDockWidget(const QString &referenceDir, const QString &camerasDir, QWidget *parent = nullptr);
    ~ReferenceDockWidget() override;

    // Hotkeys "Reference camera: select PTZ n" (0-based index).
    void selectPtzIndex(int index);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    struct PtzRuntime {
        ReferencePtzLink link;
        bool online = false;
        PtzCameraEntry cam;
        bool hasCal = false;
        refcam::PairCalibration cal;
        refcam::RefPtzMapping map;
        refcam::FovModel fov;
        refcam::PtzPose pose;
        bool hasPose = false;
        bool poseInFlight = false;
        bool onProgram = false;
        bool onPreview = false;
    };

    void setupUi();
    void reloadReferences(const QString &keepId = QString());
    void onReferenceChanged();
    void rebuildPtzs();
    void rebuildButtons();
    void loadPtzData(PtzRuntime &r);
    void refreshOverlay();
    void updateButtonTexts();
    void updateDepthControls();
    void persist();
    void startTimers();
    void stopTimers();

    void pollFrame();
    void pollPoses();
    void updateLive();

    void onSetup();
    void onCalibrate();
    void onViewClicked(double u, double v, Qt::KeyboardModifiers mods);
    void onViewBox(double u0, double v0, double u1, double v1, Qt::KeyboardModifiers mods);
    int choosePtz(Qt::KeyboardModifiers mods, bool &switched);
    double depthBlend() const;
    ReferenceCameraConfig *currentRef();

    ReferenceStore m_store;
    OnvifClient m_client;
    QVector<ReferenceCameraConfig> m_refs;
    int m_refIndex = -1;
    QVector<PtzRuntime> m_ptzs;
    QString m_refUuid;
    ObsSourceShowingRef m_showing;
    QSet<QString> m_program;
    QSet<QString> m_preview;
    bool m_frameInFlight = false;
    QTimer m_frameTimer;
    QTimer m_poseTimer;
    QTimer m_liveTimer;
    QPointer<ReferenceCalibrationWizard> m_wizard;

    QComboBox *m_refCombo = nullptr;
    QPushButton *m_setupBtn = nullptr;
    QPushButton *m_calibrateBtn = nullptr;
    QWidget *m_ptzBar = nullptr;
    QHBoxLayout *m_ptzBarLayout = nullptr;
    QButtonGroup *m_ptzGroup = nullptr;
    QCheckBox *m_avoidProgramCheck = nullptr;
    QWidget *m_depthRow = nullptr;
    QSlider *m_depthSlider = nullptr;
    ReferenceViewWidget *m_view = nullptr;
    QLabel *m_status = nullptr;
};

} // namespace netdev
