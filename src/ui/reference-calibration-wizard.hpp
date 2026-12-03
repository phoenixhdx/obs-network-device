#pragma once

#include "core/device-types.hpp"
#include "refcam/fov-model.hpp"
#include "refcam/image-ops.hpp"
#include "refcam/mapping-model.hpp"
#include "refcam/ptz-process.hpp"
#include "refcam/reference-store.hpp"
#include "ui/obs-source-helpers.hpp"

#include <QDialog>
#include <QImage>
#include <QPointer>
#include <QTimer>

#include <functional>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class QTableWidget;

namespace netdev {

class OnvifClient;
class PtzProcessRunner;
class ReferenceViewWidget;

// Calibration of one (reference camera, PTZ) pair:
//   1. PTZ field of view vs zoom (automatic, phase correlation on the PTZ video)
//   2. N target points: a bright target (IR LED, phone flashlight...) is detected in the
//      reference image, the PTZ centers it by visual servoing (or the technician jogs and
//      confirms), the pair (u,v) <-> (pan,tilt) is stored
//   3. robust fit with per-point errors, coverage, outlier marking; saved on every change
class ReferenceCalibrationWizard : public QDialog {
    Q_OBJECT

public:
    ReferenceCalibrationWizard(OnvifClient *client, ReferenceStore *store, const ReferenceCameraConfig &ref,
                               const ReferencePtzLink &link, const PtzCameraEntry &cam, QWidget *parent = nullptr);
    ~ReferenceCalibrationWizard() override;

signals:
    void calibrationChanged(const QString &referenceId, const QString &cameraKey);
    void fovChanged(const QString &cameraKey);

protected:
    void closeEvent(QCloseEvent *event) override;
    void reject() override;

private:
    void setupUi();
    void pollReferenceFrame();
    void pollPtzFrame();
    void onReferenceFrame(const QImage &img);
    void onPtzFrame(const QImage &img);

    void onMeasureFov();
    void onAddPointAuto();
    void onAddPointManual();
    void onRemovePoint();
    void onTogglePoint();
    void onClearPoints();
    void onCaptureBackground();
    void onRefClicked(double u, double v, Qt::KeyboardModifiers mods);
    void onPtzClicked(double u, double v, Qt::KeyboardModifiers mods);
    void jog(double dx, double dy);
    void zoomBy(double dz);
    void onIrToggled(bool on);
    void restoreIrCut();

    void startProcess(std::unique_ptr<refcam::PtzProcess> proc, std::function<void(bool, const QString &)> done);
    void queryPose(std::function<void(bool, const refcam::PtzPose &)> cb);
    void moveTo(const refcam::PtzPose &pose);
    void addPoint(const refcam::Vec2 &uv, const refcam::PtzPose &pose, bool automatic);

    bool currentRefTarget(refcam::Vec2 &out) const;
    refcam::BlobParams blobParams() const;
    int currentLayer() const;
    void refit();
    void saveCalibration();
    void refreshTable();
    void refreshOverlays();
    void setBusy(bool busy, const QString &message = QString());
    void setStatus(const QString &text, bool warning = false);

    OnvifClient *m_client = nullptr;
    ReferenceStore *m_store = nullptr;
    ReferenceCameraConfig m_ref;
    ReferencePtzLink m_link;
    PtzCameraEntry m_cam;
    QString m_refUuid;
    ObsSourceShowingRef m_refShowing;

    refcam::PairCalibration m_cal;
    refcam::RefPtzMapping m_map;
    refcam::FovModel m_fov;

    refcam::BlobStabilizer m_refStab{4, 0.004};
    refcam::BlobResult m_refBlob;
    refcam::BlobResult m_ptzBlob;
    refcam::GrayFrame m_refBackground;
    bool m_hasManualTarget = false;
    refcam::Vec2 m_manualTarget;
    QSize m_refSize;

    std::unique_ptr<PtzProcessRunner> m_runner;
    bool m_busy = false;
    bool m_refFrameInFlight = false;
    bool m_ptzFrameInFlight = false;
    QTimer m_refTimer;
    QTimer m_ptzTimer;

    IrCutInfo m_ir;
    QString m_irOriginalMode;
    bool m_irChanged = false;

    // UI
    ReferenceViewWidget *m_refView = nullptr;
    ReferenceViewWidget *m_ptzView = nullptr;
    QLabel *m_refDetectLabel = nullptr;
    QLabel *m_ptzDetectLabel = nullptr;
    QSlider *m_thresholdSlider = nullptr;
    QLabel *m_thresholdLabel = nullptr;
    QComboBox *m_layerCombo = nullptr;
    QComboBox *m_modelCombo = nullptr;
    QComboBox *m_servoZoomCombo = nullptr;
    QCheckBox *m_refineCheck = nullptr;
    QSpinBox *m_latencySpin = nullptr;
    QCheckBox *m_irCheck = nullptr;
    QLabel *m_irLabel = nullptr;
    QLabel *m_fovLabel = nullptr;
    QPushButton *m_fovBtn = nullptr;
    QPushButton *m_addAutoBtn = nullptr;
    QPushButton *m_addManualBtn = nullptr;
    QPushButton *m_cancelOpBtn = nullptr;
    QTableWidget *m_table = nullptr;
    QLabel *m_summaryLabel = nullptr;
    QLabel *m_statusLabel = nullptr;
    QProgressBar *m_progress = nullptr;
};

} // namespace netdev
