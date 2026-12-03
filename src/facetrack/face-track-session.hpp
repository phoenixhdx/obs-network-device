#pragma once

#include "facetrack/face-framing.hpp"
#include "facetrack/face-tracker.hpp"
#include "facetrack/ptz-face-controller.hpp"
#include "refcam/fov-model.hpp"
#include "refcam/mapping-model.hpp"
#include "refcam/ptz-process.hpp"

#include <deque>
#include <string>
#include <vector>

namespace netdev::facetrack {

enum class TrackState {
    Idle,      // not tracking
    Aiming,    // PTZ moving to where the reference camera sees the face
    Acquiring, // looking for the same person in the PTZ image
    Tracking,  // closed loop on the PTZ image (primary)
    Searching, // face lost in the PTZ image: holding, looking for it in the reference image
    Lost,      // gave up (search timeout)
    Paused,    // camera on Program and tracking not allowed to move it
};

const char *trackStateName(TrackState s);

struct SessionParams {
    FramingMode framing = FramingMode::CloseUp;
    FramingParams framingParams;
    ControllerParams control;
    DriveParams drive;
    TrackerParams tracker;
    // Embedding similarity (cosine): >= accept = same person; < reject = someone else.
    double acceptSimilarity = 0.363;
    double rejectSimilarity = 0.20;
    // After aiming from the reference, a face whose similarity is only "plausible"
    // (>= plausibleSimilarity) is accepted when it is the only face where the calibration
    // says the person is: reference faces are small, their embeddings are weaker.
    double plausibleSimilarity = 0.25;
    double plausibleRadius = 0.22; // fraction of the PTZ view around the expected position
    double ptzVideoLatency = 0.3;  // s between "shot" and "frame captured" for the PTZ source
    double aimTimeout = 5.0;       // s to reach the aimed pose
    double acquireTimeout = 4.0;   // s looking for the face in the PTZ image after aiming
    double lostGrace = 0.7;        // s without the target in the PTZ image before searching
    double searchTimeout = 15.0;   // s looking in the reference image before giving up
    double verifyInterval = 0.6;   // s between identity checks while tracking
    double aimMargin = 1.6;        // aim from the reference with a looser framing (x this size)
    int maxGallery = 8;            // PTZ embeddings kept as extra references of the person
    refcam::PtzLimitsBox limits;
};

struct SessionStats {
    int identitySwitchesCorrected = 0; // target moved back to the right person
    int reacquisitions = 0;            // re-aimed from the reference after losing the face
    int searches = 0;
};

class FaceTrackSession {
public:
    FaceTrackSession(SessionParams p, const refcam::RefPtzMapping *mapping, double depthBlend, refcam::FovModel fov);

    SessionParams &params() { return m_p; }
    void setMapping(const refcam::RefPtzMapping *mapping, double depthBlend);
    void setFov(const refcam::FovModel &fov) { m_fov = fov; }

    // Starts on a face selected in the reference image (normalized to it; `refFace` should
    // carry its embedding). `ptzAspect` = PTZ image width / height (16:9 if unknown).
    bool start(double t, const FaceObservation &refFace, double refAspect, double ptzAspect, std::string *error);
    void stop(double t);
    bool active() const { return m_state != TrackState::Idle; }
    TrackState state() const { return m_state; }
    const std::string &message() const { return m_message; }
    const SessionStats &stats() const { return m_stats; }

    void setFraming(double t, FramingMode m);
    FramingMode framing() const { return m_p.framing; }
    // Group framing: the marked faces (from the reference); empty = every detected face.
    void addGroupMember(const FaceObservation &refFace);
    void clearGroupMembers() { m_groupMembers.clear(); }
    int groupMemberCount() const { return static_cast<int>(m_groupMembers.size()); }
    // On Program and not allowed to move: hold (the state comes back when unpaused).
    void setPaused(double t, bool paused);

    // Inputs ---------------------------------------------------------------------------
    void onPose(double t, const refcam::PtzPose &pose);
    // Faces in a PTZ frame captured at `tCapture` (the shot is tCapture - ptzVideoLatency).
    void onPtzFaces(double tCapture, double ptzAspect, const std::vector<FaceObservation> &faces);
    void onReferenceFaces(double t, double refAspect, const std::vector<FaceObservation> &faces);

    // Output: what to send to the camera now (at most one command).
    DriveCommand tick(double t);

    // Scheduling hints for the analysis worker -------------------------------------------
    bool wantsPtzEmbeddings(double t) const;
    bool wantsReferenceDetections() const;
    bool wantsReferenceEmbeddings() const;
    bool ptzRoi(Box &roi) const; // where to look first in the next PTZ frame

    // Overlay data (plugin views only) ---------------------------------------------------
    bool targetPtzFace(FaceDetection &det) const;  // target face in the last PTZ frame
    std::vector<FaceDetection> otherPtzFaces() const;
    bool targetReferenceFace(FaceDetection &det) const; // target (or search candidate) in the reference
    bool framingBoxPtz(Box &box) const;          // desired view, in the last PTZ frame
    int targetTrackId() const { return m_targetId; }
    const FaceTracker &ptzTracker() const { return m_tracker; }
    const PtzVelocityDriver &driver() const { return m_drive; }
    const PtzFaceController &controller() const { return m_ctrl; }
    double debugLastPanTarget() const { return m_dbgPanT; }
    double debugLastSceneTime() const { return m_lastPtzScene; }
    double gallerySimilarity(const Embedding &e) const;
    double lastIdentitySimilarity() const { return m_lastSim; }
    bool currentPose(double t, refcam::PtzPose &pose) const;

private:
    void setState(double t, TrackState s, const std::string &msg);
    bool poseAt(double t, refcam::PtzPose &pose) const;
    bool aimFromReference(double t, const Box &refFace, const std::vector<Box> &extraFaces);
    void lockTarget(double t, int trackId, double sim);
    std::vector<Box> framingFaces(const Track &target) const;

    SessionParams m_p;
    const refcam::RefPtzMapping *m_map = nullptr;
    double m_depth = 0.0;
    refcam::FovModel m_fov;
    PtzFaceController m_ctrl;
    PtzVelocityDriver m_drive;
    FaceTracker m_tracker;

    TrackState m_state = TrackState::Idle;
    TrackState m_beforePause = TrackState::Idle;
    std::string m_message;
    SessionStats m_stats;
    double m_tState = 0.0;

    std::vector<Embedding> m_gallery; // [0] = reference selection, then confirmed PTZ views
    double m_tGalleryAdd = -1e9;
    std::vector<Embedding> m_groupMembers;
    double m_refAspect = 16.0 / 9.0;
    double m_ptzAspect = 16.0 / 9.0;

    std::deque<std::pair<double, refcam::PtzPose>> m_poses;
    bool m_pendingAim = false;
    refcam::PtzPose m_aimPose;
    double m_acquireAfter = 0.0; // scene time after which PTZ frames show the aimed view

    int m_targetId = -1;
    double m_lastSeen = -1e9; // scene time the target was last detected in the PTZ image
    double m_lastVerify = -1e9;
    int m_badIdentity = 0;
    double m_lastSim = 0.0;
    bool m_hasPrevFramePose = false;
    refcam::PtzPose m_prevFramePose;
    double m_lastPtzScene = -1e9;
    FrameTarget m_lastFraming;
    double m_dbgPanT = 0.0;

    std::vector<FaceObservation> m_refFaces;
    int m_refTargetIdx = -1;
    Vec2 m_refCandidate;
    int m_refCandidateHits = 0;
    bool m_stopSent = true;
};

} // namespace netdev::facetrack
