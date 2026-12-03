#include "facetrack/face-track-session.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace netdev::facetrack {

const char *trackStateName(TrackState s)
{
    switch (s) {
    case TrackState::Idle:
        return "idle";
    case TrackState::Aiming:
        return "aiming";
    case TrackState::Acquiring:
        return "acquiring";
    case TrackState::Tracking:
        return "tracking";
    case TrackState::Searching:
        return "searching";
    case TrackState::Lost:
        return "lost";
    case TrackState::Paused:
        return "paused";
    }
    return "idle";
}

FaceTrackSession::FaceTrackSession(SessionParams p, const refcam::RefPtzMapping *mapping, double depthBlend,
                                   refcam::FovModel fov)
    : m_p(p), m_map(mapping), m_depth(depthBlend), m_fov(std::move(fov)), m_ctrl(p.control), m_drive(p.drive),
      m_tracker(p.tracker)
{
}

void FaceTrackSession::setMapping(const refcam::RefPtzMapping *mapping, double depthBlend)
{
    m_map = mapping;
    m_depth = depthBlend;
}

void FaceTrackSession::setState(double t, TrackState s, const std::string &msg)
{
    m_state = s;
    m_tState = t;
    m_message = msg;
}

double FaceTrackSession::gallerySimilarity(const Embedding &e) const
{
    double best = -1.0;
    for (const Embedding &g : m_gallery) {
        best = std::max(best, cosineSimilarity(g, e));
    }
    return best;
}

bool FaceTrackSession::poseAt(double t, refcam::PtzPose &pose) const
{
    if (m_poses.empty()) {
        return false;
    }
    if (t <= m_poses.front().first) {
        pose = m_poses.front().second;
        return true;
    }
    if (t >= m_poses.back().first) {
        pose = m_poses.back().second;
        // Between status polls the camera keeps moving as commanded since the last poll.
        double dp, dtl, dz;
        m_drive.expectedDisplacement(m_poses.back().first, std::min(t, m_poses.back().first + 1.0), dp, dtl, dz);
        pose.pan += dp;
        pose.tilt += dtl;
        pose.zoom = std::clamp(pose.zoom + dz, m_p.limits.zoomMin, m_p.limits.zoomMax);
        return true;
    }
    for (size_t i = 1; i < m_poses.size(); ++i) {
        if (m_poses[i].first >= t) {
            const auto &a = m_poses[i - 1];
            const auto &b = m_poses[i];
            // Between two status polls: follow the commanded speed profile (commands change
            // faster than the polls), and spread the residual so both polls are matched.
            const double span = b.first - a.first;
            const double k = span > 1e-9 ? (t - a.first) / span : 1.0;
            double dp0, dt0, dz0, dp1, dt1, dz1;
            m_drive.expectedDisplacement(a.first, t, dp0, dt0, dz0);
            m_drive.expectedDisplacement(a.first, b.first, dp1, dt1, dz1);
            pose = a.second;
            pose.pan += dp0 + k * (b.second.pan - a.second.pan - dp1);
            pose.tilt += dt0 + k * (b.second.tilt - a.second.tilt - dt1);
            pose.zoom += dz0 + k * (b.second.zoom - a.second.zoom - dz1);
            return true;
        }
    }
    pose = m_poses.back().second;
    return true;
}

bool FaceTrackSession::currentPose(double t, refcam::PtzPose &pose) const
{
    return poseAt(t, pose);
}

bool FaceTrackSession::aimFromReference(double t, const Box &refFace, const std::vector<Box> &extraFaces)
{
    if (!m_map || !m_map->isValid()) {
        return false;
    }
    std::vector<Box> faces{refFace};
    faces.insert(faces.end(), extraFaces.begin(), extraFaces.end());
    const FrameTarget ft = computeFraming(m_p.framing, faces, m_refAspect, m_ptzAspect, m_p.framingParams);
    Box box = frameTargetBox(ft, m_ptzAspect, m_refAspect);
    const double margin = m_p.framing == FramingMode::Group ? std::min(1.25, m_p.aimMargin) : m_p.aimMargin;
    box = Box::fromCenter(box.cx(), box.cy(), box.w * margin, box.h * margin);
    refcam::PtzPose cur;
    const double curZoom = poseAt(t, cur) ? cur.zoom : 0.0;
    refcam::PtzPose out;
    bool zoomValid = false;
    if (!m_map->boxToPtz(refcam::Vec2{box.x, box.y}, refcam::Vec2{box.right(), box.bottom()},
                         m_fov.isValid() ? &m_fov : nullptr, m_depth, curZoom, m_p.limits.zoomMin, m_p.limits.zoomMax,
                         out, zoomValid)) {
        return false;
    }
    out.pan = std::clamp(out.pan, m_p.limits.panMin, m_p.limits.panMax);
    out.tilt = std::clamp(out.tilt, m_p.limits.tiltMin, m_p.limits.tiltMax);
    out.hasZoom = zoomValid;
    if (!zoomValid) {
        out.zoom = curZoom;
    }
    m_aimPose = out;
    m_pendingAim = true;
    m_acquireAfter = std::numeric_limits<double>::infinity();
    m_tracker.reset();
    m_hasPrevFramePose = false;
    m_ctrl.reset();
    m_drive.reset();
    m_targetId = -1;
    setState(t, TrackState::Aiming, "Aiming the PTZ at the selected face");
    return true;
}

bool FaceTrackSession::start(double t, const FaceObservation &refFace, double refAspect, double ptzAspect,
                             std::string *error)
{
    m_refAspect = refAspect > 0.0 ? refAspect : 16.0 / 9.0;
    m_ptzAspect = ptzAspect > 0.0 ? ptzAspect : 16.0 / 9.0;
    m_gallery.clear();
    if (refFace.hasEmbedding()) {
        m_gallery.push_back(refFace.embedding);
    }
    m_tGalleryAdd = -1e9;
    m_stats = SessionStats();
    m_badIdentity = 0;
    m_lastSim = 0.0;
    m_refCandidateHits = 0;
    m_refTargetIdx = -1;
    m_lastSeen = -1e9;
    m_lastVerify = -1e9;
    m_lastFraming = FrameTarget();
    if (!aimFromReference(t, refFace.det.box, {})) {
        if (error) {
            *error = "This PTZ is not calibrated with the reference camera";
        }
        setState(t, TrackState::Idle, "");
        return false;
    }
    if (m_gallery.empty()) {
        m_message += " (no face recognizer: identity is not verified)";
    }
    return true;
}

void FaceTrackSession::stop(double)
{
    m_state = TrackState::Idle;
    m_message.clear();
    m_targetId = -1;
    m_pendingAim = false;
    m_ctrl.reset();
    m_tracker.reset();
}

void FaceTrackSession::setFraming(double t, FramingMode m)
{
    if (m_p.framing == m) {
        return;
    }
    m_p.framing = m;
    // Group framing needs the faces that are outside the PTZ view: re-aim from the reference.
    if (m == FramingMode::Group && (m_state == TrackState::Tracking || m_state == TrackState::Acquiring) &&
        m_refTargetIdx >= 0 && m_refTargetIdx < static_cast<int>(m_refFaces.size())) {
        std::vector<Box> others;
        for (int i = 0; i < static_cast<int>(m_refFaces.size()); ++i) {
            if (i == m_refTargetIdx) {
                continue;
            }
            const FaceObservation &f = m_refFaces[static_cast<size_t>(i)];
            bool member = m_groupMembers.empty();
            for (const Embedding &g : m_groupMembers) {
                member = member || (f.hasEmbedding() && cosineSimilarity(g, f.embedding) >= m_p.acceptSimilarity);
            }
            if (member) {
                others.push_back(f.det.box);
            }
        }
        const Box target = m_refFaces[static_cast<size_t>(m_refTargetIdx)].det.box;
        if (!others.empty() && aimFromReference(t, target, others)) {
            m_message = "Framing the group";
        }
    }
}

void FaceTrackSession::addGroupMember(const FaceObservation &refFace)
{
    if (refFace.hasEmbedding()) {
        m_groupMembers.push_back(refFace.embedding);
    }
}

void FaceTrackSession::setPaused(double t, bool paused)
{
    if (paused && m_state != TrackState::Paused && m_state != TrackState::Idle && m_state != TrackState::Lost) {
        m_beforePause = m_state;
        setState(t, TrackState::Paused, "Camera on Program: holding");
        m_ctrl.reset();
    } else if (!paused && m_state == TrackState::Paused) {
        // Resume by re-acquiring in the PTZ image where the camera is now.
        setState(t, m_beforePause == TrackState::Tracking ? TrackState::Tracking : TrackState::Searching, "Resumed");
        m_lastSeen = t - m_p.ptzVideoLatency;
        m_drive.reset();
    }
}

void FaceTrackSession::onPose(double t, const refcam::PtzPose &pose)
{
    m_poses.emplace_back(t, pose);
    while (m_poses.size() > 2 && m_poses.front().first < t - 10.0) {
        m_poses.pop_front();
    }
    m_drive.onPose(t, pose);
    if (m_state == TrackState::Aiming && !m_pendingAim) {
        const double hv = m_fov.isValid() ? m_fov.hfovUnits(pose.zoom) : 0.5;
        const double vv = m_fov.isValid() ? m_fov.vfovUnits(pose.zoom) : 0.5;
        const bool there = std::abs(pose.pan - m_aimPose.pan) < 0.03 * hv &&
                           std::abs(pose.tilt - m_aimPose.tilt) < 0.03 * vv &&
                           (!m_aimPose.hasZoom || std::abs(pose.zoom - m_aimPose.zoom) < 0.02);
        if (there) {
            m_acquireAfter = t;
            setState(t, TrackState::Acquiring, "Looking for the same person in the PTZ image");
        }
    }
}

std::vector<Box> FaceTrackSession::framingFaces(const Track &target) const
{
    // Raw detections, not the image-space Kalman boxes: the controller filters in pan/tilt
    // space, and image-space velocities mix the person's motion with the camera's own.
    std::vector<Box> faces{target.lastDet.box};
    if (m_p.framing != FramingMode::Group) {
        return faces;
    }
    for (const Track &tr : m_tracker.tracks()) {
        if (tr.id == target.id || !m_tracker.isConfirmed(tr) || m_lastPtzScene - tr.lastUpdate > 0.5) {
            continue;
        }
        bool member = m_groupMembers.empty();
        for (const Embedding &g : m_groupMembers) {
            member = member || (!tr.embedding.empty() && cosineSimilarity(g, tr.embedding) >= m_p.acceptSimilarity);
        }
        if (member) {
            faces.push_back(tr.lastDet.box);
        }
    }
    return faces;
}

void FaceTrackSession::lockTarget(double t, int trackId, double sim)
{
    m_targetId = trackId;
    m_lastSeen = t;
    m_badIdentity = 0;
    m_lastSim = sim;
    m_lastVerify = t;
    m_ctrl.reset();
    const Track *tr = m_tracker.find(trackId);
    if (tr && !tr->lastEmbedding.empty() && sim >= m_p.acceptSimilarity &&
        static_cast<int>(m_gallery.size()) < m_p.maxGallery) {
        m_gallery.push_back(tr->lastEmbedding);
        m_tGalleryAdd = t;
    }
    setState(t, TrackState::Tracking, "Tracking");
}

void FaceTrackSession::onPtzFaces(double tCapture, double ptzAspect, const std::vector<FaceObservation> &faces)
{
    if (m_state == TrackState::Idle || m_state == TrackState::Lost) {
        return;
    }
    if (ptzAspect > 0.0) {
        m_ptzAspect = ptzAspect;
    }
    const double ts = tCapture - m_p.ptzVideoLatency;
    refcam::PtzPose P;
    if (!poseAt(ts, P)) {
        return;
    }
    const bool fovOk = m_fov.isValid();
    if (m_hasPrevFramePose && fovOk) {
        const double dx = m_fov.panGain(P.zoom) * (P.pan - m_prevFramePose.pan);
        const double dy = m_fov.tiltGain(P.zoom) * (P.tilt - m_prevFramePose.tilt);
        const double g0 = std::abs(m_fov.tiltGain(m_prevFramePose.zoom));
        const double scale = g0 > 1e-9 ? std::abs(m_fov.tiltGain(P.zoom)) / g0 : 1.0;
        m_tracker.applyCameraMotion(dx, dy, scale);
    }
    m_prevFramePose = P;
    m_hasPrevFramePose = true;
    m_tracker.update(ts, faces);
    m_lastPtzScene = ts;

    const auto freshSim = [&](const Track &tr, bool &has) {
        has = tr.lastEmbeddingTime == ts && !tr.lastEmbedding.empty() && !m_gallery.empty();
        return has ? gallerySimilarity(tr.lastEmbedding) : -1.0;
    };

    if (m_state == TrackState::Acquiring) {
        if (ts < m_acquireAfter || !fovOk) {
            return;
        }
        // Where the calibration says the person is, in this frame.
        double ePan = m_aimPose.pan, eTilt = m_aimPose.tilt;
        if (m_map && !m_refFaces.empty() && m_refTargetIdx >= 0 && m_refTargetIdx < static_cast<int>(m_refFaces.size())) {
            const Box &rb = m_refFaces[static_cast<size_t>(m_refTargetIdx)].det.box;
            m_map->refToPtz(rb.cx(), rb.cy(), m_depth, ePan, eTilt);
        }
        const double ex = 0.5 + m_fov.panGain(P.zoom) * (ePan - P.pan);
        const double ey = 0.5 + m_fov.tiltGain(P.zoom) * (eTilt - P.tilt);
        int best = -1, nearCount = 0, nearest = -1;
        double bestSim = -2.0, nearestSim = -2.0, nearestDist = 1e9;
        for (const Track &tr : m_tracker.tracks()) {
            if (!tr.updatedThisFrame) {
                continue;
            }
            bool has = false;
            const double sim = freshSim(tr, has);
            if (has && sim > bestSim) {
                bestSim = sim;
                best = tr.id;
            }
            const double d = std::hypot(tr.kx.x - ex, tr.ky.x - ey);
            if (d < m_p.plausibleRadius) {
                ++nearCount;
                if (d < nearestDist) {
                    nearestDist = d;
                    nearest = tr.id;
                    nearestSim = has ? sim : -2.0;
                }
            }
        }
        if (best >= 0 && bestSim >= m_p.acceptSimilarity) {
            lockTarget(ts, best, bestSim);
        } else if (nearCount == 1 && nearest >= 0 &&
                   (m_gallery.empty() || nearestSim >= m_p.plausibleSimilarity)) {
            lockTarget(ts, nearest, nearestSim);
            m_message = m_gallery.empty() ? "Tracking (identity not verified)" : "Tracking";
        }
        return;
    }

    if (m_state == TrackState::Searching || m_state == TrackState::Paused) {
        if (m_state == TrackState::Searching) {
            int best = -1;
            double bestSim = -2.0;
            for (const Track &tr : m_tracker.tracks()) {
                bool has = false;
                const double sim = freshSim(tr, has);
                if (has && tr.updatedThisFrame && sim > bestSim) {
                    bestSim = sim;
                    best = tr.id;
                }
            }
            if (best >= 0 && bestSim >= m_p.acceptSimilarity) {
                lockTarget(ts, best, bestSim);
                m_message = "Found again in the PTZ image";
            }
        }
        return;
    }

    if (m_state != TrackState::Tracking) {
        return;
    }
    Track *target = m_tracker.find(m_targetId);
    if (!target || !target->updatedThisFrame) {
        return;
    }
    // Identity checks (embeddings arrive every verifyInterval or when faces get close).
    bool has = false;
    double sim = freshSim(*target, has);
    if (has) {
        m_lastSim = sim;
        m_lastVerify = ts;
        m_badIdentity = sim < m_p.rejectSimilarity ? m_badIdentity + 1 : 0;
        if (sim >= m_p.acceptSimilarity + 0.1 && ts - m_tGalleryAdd > 2.0 &&
            static_cast<int>(m_gallery.size()) < m_p.maxGallery) {
            m_gallery.push_back(target->lastEmbedding);
            m_tGalleryAdd = ts;
        }
    }
    if (has && sim < m_p.acceptSimilarity) {
        int other = -1;
        double otherSim = -2.0;
        for (const Track &tr : m_tracker.tracks()) {
            bool h2 = false;
            const double s2 = freshSim(tr, h2);
            if (tr.id != target->id && h2 && tr.updatedThisFrame && s2 > otherSim) {
                otherSim = s2;
                other = tr.id;
            }
        }
        if (other >= 0 && otherSim >= m_p.acceptSimilarity && otherSim > sim + 0.1) {
            m_targetId = other;
            m_badIdentity = 0;
            m_lastSim = otherSim;
            ++m_stats.identitySwitchesCorrected;
            m_message = "Tracking (corrected: the faces crossed)";
            target = m_tracker.find(m_targetId);
        }
    }
    if (m_badIdentity >= 2) {
        m_targetId = -1;
        m_ctrl.reset();
        ++m_stats.searches;
        m_refCandidateHits = 0;
        setState(ts + m_p.ptzVideoLatency, TrackState::Searching, "Another person is in the PTZ view: searching");
        return;
    }
    if (!target) {
        return;
    }
    const FrameTarget ft = computeFraming(m_p.framing, framingFaces(*target), m_ptzAspect, m_ptzAspect, m_p.framingParams);
    if (!ft.valid || !fovOk) {
        return;
    }
    m_lastFraming = ft;
    const double panT = P.pan + (0.5 - ft.cx) / m_fov.panGain(P.zoom);
    const double tiltT = P.tilt + (0.5 - ft.cy) / m_fov.tiltGain(P.zoom);
    const double zGoal = zoomForFraming(ft, P.zoom, m_fov, m_p.limits.zoomMin, m_p.limits.zoomMax);
    m_ctrl.observe(ts, panT, tiltT, zGoal, m_fov.hfovUnits(P.zoom), m_fov.vfovUnits(P.zoom));
    m_dbgPanT = panT;
    m_lastSeen = ts;
}

void FaceTrackSession::onReferenceFaces(double t, double refAspect, const std::vector<FaceObservation> &faces)
{
    if (refAspect > 0.0) {
        m_refAspect = refAspect;
    }
    m_refFaces = faces;
    m_refTargetIdx = -1;
    if (m_state == TrackState::Idle) {
        return;
    }
    // Where is the target in the reference image? (closed loop direction -> reference)
    double pan = 0.0, tilt = 0.0, u = 0.0, v = 0.0;
    bool hasDir = m_ctrl.predictedTarget(t, pan, tilt);
    if (!hasDir && (m_state == TrackState::Aiming || m_state == TrackState::Acquiring)) {
        pan = m_aimPose.pan;
        tilt = m_aimPose.tilt;
        hasDir = true;
    }
    if (hasDir && m_map && m_map->ptzToRef(pan, tilt, m_depth, u, v)) {
        double best = 1e9;
        for (int i = 0; i < static_cast<int>(faces.size()); ++i) {
            const Box &b = faces[static_cast<size_t>(i)].det.box;
            const double d = std::hypot(b.cx() - u, b.cy() - v) / std::max(1e-3, b.h);
            if (d < 2.5 && d < best) {
                best = d;
                m_refTargetIdx = i;
            }
        }
    }
    if (m_state != TrackState::Searching || m_gallery.empty()) {
        return;
    }
    int best = -1;
    double bestSim = -2.0;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i) {
        const FaceObservation &f = faces[static_cast<size_t>(i)];
        if (!f.hasEmbedding()) {
            continue;
        }
        const double s = gallerySimilarity(f.embedding);
        if (s > bestSim) {
            bestSim = s;
            best = i;
        }
    }
    if (best < 0 || bestSim < m_p.acceptSimilarity) {
        m_refCandidateHits = 0;
        return;
    }
    const Box &b = faces[static_cast<size_t>(best)].det.box;
    const Vec2 c{b.cx(), b.cy()};
    if (m_refCandidateHits > 0 && std::hypot(c.x - m_refCandidate.x, c.y - m_refCandidate.y) < 2.0 * b.h) {
        ++m_refCandidateHits;
    } else {
        m_refCandidateHits = 1;
    }
    m_refCandidate = c;
    m_refTargetIdx = best;
    if (m_refCandidateHits >= 2) {
        m_refCandidateHits = 0;
        const int keep = m_refTargetIdx;
        if (aimFromReference(t, b, {})) {
            ++m_stats.reacquisitions;
            m_refTargetIdx = keep;
            m_message = "Found in the reference image: aiming the PTZ again";
        }
    }
}

DriveCommand FaceTrackSession::tick(double t)
{
    DriveCommand none;
    switch (m_state) {
    case TrackState::Idle:
    case TrackState::Lost:
        return none;
    case TrackState::Paused:
        return m_drive.stop(t);
    case TrackState::Aiming:
        if (m_pendingAim) {
            m_pendingAim = false;
            DriveCommand c;
            c.kind = DriveCommand::Kind::Absolute;
            c.target = m_aimPose;
            m_tState = t;
            return c;
        }
        if (t - m_tState > m_p.aimTimeout) {
            m_acquireAfter = t - m_p.ptzVideoLatency;
            setState(t, TrackState::Acquiring, "Looking for the same person in the PTZ image");
        }
        return none;
    case TrackState::Acquiring:
        if (t - m_tState > m_p.acquireTimeout) {
            ++m_stats.searches;
            m_refCandidateHits = 0;
            setState(t, TrackState::Searching, "Not found in the PTZ image: searching in the reference image");
            return m_drive.stop(t);
        }
        return none;
    case TrackState::Tracking: {
        if ((t - m_p.ptzVideoLatency) - m_lastSeen > m_p.lostGrace) {
            ++m_stats.searches;
            m_ctrl.reset();
            m_refCandidateHits = 0;
            setState(t, TrackState::Searching, "Face lost in the PTZ image: holding, searching in the reference image");
            return m_drive.stop(t);
        }
        refcam::PtzPose P;
        if (!poseAt(t, P)) {
            return none;
        }
        const ControlOutput out = m_ctrl.update(t, P, m_fov, m_p.limits.zoomMin, m_p.limits.zoomMax);
        return m_drive.drive(t, out, P, &m_p.limits);
    }
    case TrackState::Searching:
        if (t - m_tState > m_p.searchTimeout) {
            setState(t, TrackState::Lost, "Lost: the face was not found again");
            return m_drive.stop(t);
        }
        return m_drive.stop(t);
    }
    return none;
}

bool FaceTrackSession::wantsPtzEmbeddings(double t) const
{
    if (m_state == TrackState::Acquiring || m_state == TrackState::Searching) {
        return true;
    }
    if (m_state != TrackState::Tracking) {
        return false;
    }
    if ((t - m_p.ptzVideoLatency) - m_lastVerify >= m_p.verifyInterval || m_badIdentity > 0) {
        return true;
    }
    const Track *target = m_tracker.find(m_targetId);
    if (!target) {
        return true;
    }
    for (const Track &tr : m_tracker.tracks()) {
        if (tr.id != target->id &&
            std::hypot(tr.kx.x - target->kx.x, tr.ky.x - target->ky.x) < 2.0 * std::max(target->w, tr.w)) {
            return true; // another face close by: verify every frame until they separate
        }
    }
    return false;
}

bool FaceTrackSession::wantsReferenceDetections() const
{
    return m_state == TrackState::Searching || m_state == TrackState::Acquiring || m_state == TrackState::Aiming;
}

bool FaceTrackSession::wantsReferenceEmbeddings() const
{
    return m_state == TrackState::Searching;
}

bool FaceTrackSession::ptzRoi(Box &roi) const
{
    if (m_state != TrackState::Tracking) {
        return false;
    }
    const Track *t = m_tracker.find(m_targetId);
    if (!t) {
        return false;
    }
    double side = std::max(0.35, 3.5 * std::max(t->w, t->h));
    if (m_p.framing == FramingMode::Group) {
        return false; // the other faces matter too
    }
    side = std::min(side, 1.0);
    roi = Box::fromCenter(t->kx.x, t->ky.x, side, side);
    return true;
}

bool FaceTrackSession::targetPtzFace(FaceDetection &det) const
{
    const Track *t = m_tracker.find(m_targetId);
    if (!t || m_state == TrackState::Idle) {
        return false;
    }
    det = t->lastDet;
    return true;
}

std::vector<FaceDetection> FaceTrackSession::otherPtzFaces() const
{
    std::vector<FaceDetection> out;
    for (const Track &t : m_tracker.tracks()) {
        if (t.id != m_targetId && t.updatedThisFrame) {
            out.push_back(t.lastDet);
        }
    }
    return out;
}

bool FaceTrackSession::targetReferenceFace(FaceDetection &det) const
{
    if (m_state == TrackState::Idle || m_refTargetIdx < 0 || m_refTargetIdx >= static_cast<int>(m_refFaces.size())) {
        return false;
    }
    det = m_refFaces[static_cast<size_t>(m_refTargetIdx)].det;
    return true;
}

bool FaceTrackSession::framingBoxPtz(Box &box) const
{
    if (m_state != TrackState::Tracking || !m_lastFraming.valid) {
        return false;
    }
    box = frameTargetBox(m_lastFraming, m_ptzAspect, m_ptzAspect);
    return true;
}

} // namespace netdev::facetrack
