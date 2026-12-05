#pragma once

#include "core/device-types.hpp"
#include "facetrack/face-settings.hpp"
#include "facetrack/face-track-session.hpp"
#include "facetrack/face-worker.hpp"
#include "facetrack/speaker-selector.hpp"
#include "onvif/onvif-client.hpp"
#include "refcam/fov-model.hpp"
#include "refcam/mapping-model.hpp"
#include "refcam/reference-store.hpp"
#include "ui/obs-source-helpers.hpp"

#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QVector>
#include <QWidget>

#include <map>
#include <memory>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QSlider;
class QVBoxLayout;
class QKeyEvent;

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
    // Hotkey / Esc: stop every face tracking of this dock.
    void stopAllFaceTracking();

    // obs-websocket vendor requests (ObsWebSocketBridge, reference-dock-external.cpp). Called on
    // the UI thread; each answers {ok: true, ...} or {ok: false, error}. `ptz` names the PTZ by
    // its OBS source UUID or name, its display name or its camera key; empty = the selected one.
    QJsonObject statusJsonForExternal() const;
    // Starts a reference face detection; returns the detection counter to wait on (-1 = cannot).
    int requestReferenceFacesFromExternal();
    QJsonObject aimPointFromExternal(const QString &ptz, double u, double v, bool force);
    QJsonObject aimBoxFromExternal(const QString &ptz, double u0, double v0, double u1, double v1, bool force);
    QJsonObject faceTrackStartFromExternal(const QString &ptz, double u, double v, const QString &framing, bool force);
    QJsonObject faceTrackStopFromExternal(const QString &ptz, bool all);
    QJsonObject faceTrackSetFramingFromExternal(const QString &ptz, const QString &framing);
    QJsonObject followSpeakerFromExternal(bool enabled, const QJsonObject &params);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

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
    // Moves PTZ `idx` to the reference point / box (shared by the view and the external requests).
    bool aimPointAt(int idx, double u, double v, bool switched, double &pan, double &tilt);
    bool aimBoxAt(int idx, double u0, double v0, double u1, double v1, bool switched, refcam::PtzPose &out,
                  bool &zoomValid);
    int ptzIndexForExternal(const QString &ptz) const;
    QJsonObject choosePtzForExternal(const QString &ptz, bool force, int &idx, bool &switched);
    QJsonObject startFaceTrackingAt(const QString &ptz, double u, double v, bool force);

    // Follow the speaker (reference-dock-speaker.cpp): Kandao DOA -> face on the 360 reference.
    bool isKandaoReference() const;
    void updateFollowSpeaker();
    void onSpeaker(double u, double angleDeg, bool speaking, double level);
    QJsonObject followSpeakerJson() const;
    double depthBlend() const;
    ReferenceCameraConfig *currentRef();

    // Face selection + tracking (reference-dock-face.cpp) -----------------------------------
    struct FaceSessionRt {
        std::unique_ptr<facetrack::FaceTrackSession> session;
        QString key;
        QString name;
        QString color;
        int channel = 1;
        bool frameInFlight = false;
        bool poseInFlight = false;
        double lastFrameReq = -1e9;
        double lastPoseReq = -1e9;
        uint64_t seq = 0;
        double ptzAspect = 16.0 / 9.0;
        bool wasOnProgram = false;
    };
    void setupFaceUi(QVBoxLayout *root);
    void loadFaceSettings();
    void saveFaceSettings();
    void createFaceWorker();
    facetrack::FaceEngineConfig faceEngineConfig() const;
    double now() const;
    PtzRuntime *ptzByKey(const QString &key);
    int selectedPtzIndex() const;
    void onFaceTimer();
    void onFaceResult(const facetrack::FaceJobResult &r);
    void onReferenceImageForFaces(const QImage &img);
    void submitReferenceJob(const QImage &img, bool embeddings, double probeU, double probeV);
    void grabPtzFrame(FaceSessionRt &fs);
    void pollPtzPose(FaceSessionRt &fs);
    void sendDrive(FaceSessionRt &fs, const facetrack::DriveCommand &c);
    void onHoldStarted(double u, double v);
    void onHoldMoved(double u, double v);
    void onHoldReleased(double u, double v, Qt::KeyboardModifiers mods);
    void onHoldCancelled();
    int faceUnder(double u, double v) const;
    void startTrackingFromHold(Qt::KeyboardModifiers mods);
    bool stopFaceTracking(const QString &key, bool sendStop = true);
    void onFramingChosen(facetrack::FramingMode mode);
    void onFaceSettings();
    void refreshFaceSessionsAfterRebuild();
    void applyProgramToFaceSessions();
    void refreshFaceOverlay();
    QString faceStateText(const facetrack::FaceTrackSession &s) const;
    FaceSessionRt *displayedFaceSession();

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

    // Face tracking state
    FaceTrackingSettings m_faceSettings;
    QString m_faceSettingsPath;
    QString m_bundledDetector;
    QString m_bundledRecognizer;
    std::unique_ptr<facetrack::FaceWorker> m_faceWorker;
    QElapsedTimer m_clock;
    QTimer m_faceTimer;
    std::map<QString, FaceSessionRt> m_faceSessions; // by PTZ camera key
    int m_nextFaceChannel = 1;
    std::vector<facetrack::FaceObservation> m_refFaces;
    double m_refFacesTime = -1e9;
    double m_refAspect = 16.0 / 9.0;
    bool m_refJobInFlight = false;
    double m_lastRefJob = -1e9;
    uint64_t m_refSeq = 0;
    QImage m_lastRefImage;
    bool m_holdActive = false;
    double m_holdU = 0.0, m_holdV = 0.0;
    int m_holdFaceIdx = -1;
    bool m_startPending = false;
    Qt::KeyboardModifiers m_pendingMods;
    double m_pendingSince = 0.0;
    QString m_displayedPtzKey;
    QCheckBox *m_followSpeakerCheck = nullptr;
    bool m_followActive = false; // setting on and the reference is a Kandao panorama
    facetrack::SpeakerSelector m_speaker;
    ObsSourceShowingRef m_followShowing; // keeps the panorama (and the Kandao live) on while hidden
    double m_lastSpeakerAngle = -1.0;
    double m_lastHiddenPoll = -1e9;
    bool m_lastSpeaking = false;
    bool m_externalDetectWanted = false; // refcam_get_status asked for fresh faces
    int m_refDetections = 0;             // reference detections finished (for the external wait)
    QWidget *m_faceBar = nullptr;
    QButtonGroup *m_framingGroup = nullptr;
    QPushButton *m_stopTrackBtn = nullptr;
    QPushButton *m_faceSettingsBtn = nullptr;
    ReferenceViewWidget *m_ptzView = nullptr;
};

} // namespace netdev
