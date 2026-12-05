// Reference camera dock: the obs-websocket vendor requests (refcam_* and face_track_*).
// They reuse the same paths as the mouse (choosePtz, aimPointAt/aimBoxAt, the press-and-hold
// start) so an agent and the operator get the same behavior, including "Don't move the camera
// on Program". Everything here runs on the UI thread (ObsWebSocketBridge blocks until done).

#include "reference-dock.hpp"

#include "facetrack/face-framing.hpp"
#include "ui/refcam-text.hpp"

#include <QButtonGroup>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QTextDocumentFragment>

#include <algorithm>

namespace netdev {

namespace {

QJsonObject fail(const QString &error)
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), false);
    o.insert(QStringLiteral("error"), error);
    return o;
}

// The dock's status line may carry rich text (colored warnings): plain text for the agent.
QString plain(const QString &richOrPlain)
{
    return QTextDocumentFragment::fromHtml(richOrPlain).toPlainText();
}

bool validFraming(const QString &name, facetrack::FramingMode &mode)
{
    const QString n = name.trimmed().toLower();
    if (n != QLatin1String("closeup") && n != QLatin1String("medium") && n != QLatin1String("group")) {
        return false;
    }
    mode = facetrack::framingModeFromName(n.toUtf8().constData());
    return true;
}

} // namespace

int ReferenceDockWidget::ptzIndexForExternal(const QString &ptz) const
{
    const QString want = ptz.trimmed();
    if (want.isEmpty()) {
        return selectedPtzIndex();
    }
    for (int i = 0; i < m_ptzs.size(); ++i) {
        const PtzRuntime &r = m_ptzs.at(i);
        if ((!r.cam.sourceUuid.isEmpty() && r.cam.sourceUuid == want) || r.link.cameraKey == want ||
            r.link.extraSourceUuids.contains(want)) {
            return i;
        }
    }
    for (int i = 0; i < m_ptzs.size(); ++i) {
        const PtzRuntime &r = m_ptzs.at(i);
        if (r.cam.sourceName.compare(want, Qt::CaseInsensitive) == 0 ||
            r.link.displayName.compare(want, Qt::CaseInsensitive) == 0) {
            return i;
        }
    }
    return -1;
}

// Selects the requested PTZ (as the buttons of the dock do) and lets choosePtz apply the
// Program rule. On failure the answer is the error; on success it is empty.
QJsonObject ReferenceDockWidget::choosePtzForExternal(const QString &ptz, bool force, int &idx, bool &switched)
{
    idx = -1;
    switched = false;
    if (!currentRef()) {
        return fail(QStringLiteral("No hay camara de referencia configurada (dock 'Camara de referencia')."));
    }
    const int want = ptzIndexForExternal(ptz);
    if (want < 0) {
        return fail(ptz.trimmed().isEmpty()
                        ? QStringLiteral("La camara de referencia no tiene PTZ asociadas.")
                        : QStringLiteral("No hay una PTZ '%1' asociada a esta camara de referencia.").arg(ptz));
    }
    if (want != selectedPtzIndex()) {
        selectPtzIndex(want);
    }
    const PtzRuntime &w = m_ptzs.at(want);
    if (!w.online) {
        return fail(QStringLiteral("La PTZ '%1' no esta disponible (sin fuente ONVIF activa en OBS).").arg(w.link.displayName));
    }
    if (!w.hasCal || !w.map.isValid()) {
        return fail(QStringLiteral("La PTZ '%1' no esta calibrada con esta camara de referencia.").arg(w.link.displayName));
    }
    idx = choosePtz(force ? Qt::ShiftModifier : Qt::NoModifier, switched);
    if (idx < 0) {
        return fail(QStringLiteral("Todas las PTZ disponibles estan al aire y 'No mover la camara al aire' esta activo "
                                   "(usa force=true para moverla igual). %1")
                        .arg(plain(m_status->text())));
    }
    return QJsonObject();
}

QJsonObject ReferenceDockWidget::statusJsonForExternal() const
{
    QJsonObject out;
    out.insert(QStringLiteral("ok"), true);

    const ReferenceCameraConfig *ref = (m_refIndex >= 0 && m_refIndex < m_refs.size()) ? &m_refs[m_refIndex] : nullptr;
    if (ref) {
        QJsonObject r;
        r.insert(QStringLiteral("name"), ref->name);
        r.insert(QStringLiteral("sourceName"), ref->sourceName);
        r.insert(QStringLiteral("sourceUuid"), m_refUuid);
        r.insert(QStringLiteral("avoidProgram"), ref->avoidProgram);
        r.insert(QStringLiteral("depthBlend"), m_depthSlider ? m_depthSlider->value() / 100.0 : ref->depthBlend);
        r.insert(QStringLiteral("aspect"), m_refAspect);
        out.insert(QStringLiteral("reference"), r);
    } else {
        out.insert(QStringLiteral("reference"), QJsonValue());
    }

    const int sel = selectedPtzIndex();
    QJsonArray ptzs;
    for (int i = 0; i < m_ptzs.size(); ++i) {
        const PtzRuntime &r = m_ptzs.at(i);
        QJsonObject o;
        o.insert(QStringLiteral("index"), i);
        o.insert(QStringLiteral("name"), r.link.displayName);
        o.insert(QStringLiteral("cameraKey"), r.link.cameraKey);
        o.insert(QStringLiteral("sourceName"), r.cam.sourceName);
        o.insert(QStringLiteral("sourceUuid"), r.cam.sourceUuid);
        o.insert(QStringLiteral("selected"), i == sel);
        o.insert(QStringLiteral("online"), r.online);
        o.insert(QStringLiteral("calibrated"), r.hasCal && r.map.isValid());
        o.insert(QStringLiteral("hasFovModel"), r.fov.isValid());
        o.insert(QStringLiteral("onProgram"), r.onProgram);
        o.insert(QStringLiteral("onPreview"), r.onPreview);
        if (r.hasPose) {
            QJsonObject pose;
            pose.insert(QStringLiteral("pan"), r.pose.pan);
            pose.insert(QStringLiteral("tilt"), r.pose.tilt);
            pose.insert(QStringLiteral("zoom"), r.pose.zoom);
            o.insert(QStringLiteral("pose"), pose);
        }
        ptzs.append(o);
    }
    out.insert(QStringLiteral("ptzs"), ptzs);

    QJsonArray faces;
    for (int i = 0; i < static_cast<int>(m_refFaces.size()); ++i) {
        const facetrack::FaceDetection &d = m_refFaces[static_cast<size_t>(i)].det;
        QJsonObject f;
        f.insert(QStringLiteral("index"), i);
        f.insert(QStringLiteral("u"), d.box.cx());
        f.insert(QStringLiteral("v"), d.box.cy());
        f.insert(QStringLiteral("x"), d.box.x);
        f.insert(QStringLiteral("y"), d.box.y);
        f.insert(QStringLiteral("w"), d.box.w);
        f.insert(QStringLiteral("h"), d.box.h);
        f.insert(QStringLiteral("score"), d.score);
        faces.append(f);
    }
    out.insert(QStringLiteral("faces"), faces);
    out.insert(QStringLiteral("facesAgeMs"),
               m_refFacesTime > -1e8 ? static_cast<qint64>((now() - m_refFacesTime) * 1000.0) : qint64(-1));
    out.insert(QStringLiteral("detectionCount"), m_refDetections);

    QJsonObject ft;
    ft.insert(QStringLiteral("engineReady"), m_faceWorker && m_faceWorker->engineReady());
    if (m_faceWorker && !m_faceWorker->engineError().empty()) {
        ft.insert(QStringLiteral("engineError"), QString::fromStdString(m_faceWorker->engineError()));
    }
    ft.insert(QStringLiteral("defaultFraming"), QString::fromLatin1(facetrack::framingModeName(m_faceSettings.framing)));
    ft.insert(QStringLiteral("startPending"), m_startPending);
    QJsonArray sessions;
    for (const auto &kv : m_faceSessions) {
        const FaceSessionRt &fs = kv.second;
        const facetrack::FaceTrackSession &s = *fs.session;
        QJsonObject o;
        o.insert(QStringLiteral("cameraKey"), fs.key);
        o.insert(QStringLiteral("name"), fs.name);
        for (const PtzRuntime &r : m_ptzs) {
            if (r.link.cameraKey == fs.key) {
                o.insert(QStringLiteral("sourceName"), r.cam.sourceName);
                o.insert(QStringLiteral("sourceUuid"), r.cam.sourceUuid);
            }
        }
        o.insert(QStringLiteral("state"), QString::fromLatin1(facetrack::trackStateName(s.state())));
        o.insert(QStringLiteral("message"), QString::fromStdString(s.message()));
        o.insert(QStringLiteral("framing"), QString::fromLatin1(facetrack::framingModeName(s.framing())));
        o.insert(QStringLiteral("groupMembers"), s.groupMemberCount());
        QJsonObject st;
        st.insert(QStringLiteral("identitySwitchesCorrected"), s.stats().identitySwitchesCorrected);
        st.insert(QStringLiteral("reacquisitions"), s.stats().reacquisitions);
        st.insert(QStringLiteral("searches"), s.stats().searches);
        o.insert(QStringLiteral("stats"), st);
        sessions.append(o);
    }
    ft.insert(QStringLiteral("sessions"), sessions);
    ft.insert(QStringLiteral("followSpeaker"), followSpeakerJson());
    out.insert(QStringLiteral("faceTracking"), ft);
    return out;
}

int ReferenceDockWidget::requestReferenceFacesFromExternal()
{
    if (!m_faceWorker || m_refUuid.isEmpty()) {
        return -1;
    }
    const int base = m_refDetections;
    if (isVisible() && !m_refJobInFlight && !m_lastRefImage.isNull()) {
        submitReferenceJob(m_lastRefImage, false, -1.0, -1.0); // visible: the last frame is < 100 ms old
    } else {
        m_externalDetectWanted = true; // on the next frame (asked for now when the dock is hidden)
        pollFrame();
    }
    return base;
}

QJsonObject ReferenceDockWidget::aimPointFromExternal(const QString &ptz, double u, double v, bool force)
{
    int idx = -1;
    bool switched = false;
    QJsonObject err = choosePtzForExternal(ptz, force, idx, switched);
    if (!err.isEmpty()) {
        return err;
    }
    // An explicit aim replaces the tracking of the PTZ that moves (as a click does).
    stopFaceTracking(m_ptzs.at(idx).link.cameraKey);
    double pan = 0.0, tilt = 0.0;
    if (!aimPointAt(idx, u, v, switched, pan, tilt)) {
        return fail(QStringLiteral("La calibracion no cubre ese punto de la referencia (u=%1, v=%2).").arg(u).arg(v));
    }
    QJsonObject out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("ptz"), m_ptzs.at(idx).link.displayName);
    out.insert(QStringLiteral("sourceName"), m_ptzs.at(idx).cam.sourceName);
    out.insert(QStringLiteral("switchedFromProgram"), switched);
    out.insert(QStringLiteral("pan"), pan);
    out.insert(QStringLiteral("tilt"), tilt);
    return out;
}

QJsonObject ReferenceDockWidget::aimBoxFromExternal(const QString &ptz, double u0, double v0, double u1, double v1,
                                                    bool force)
{
    int idx = -1;
    bool switched = false;
    QJsonObject err = choosePtzForExternal(ptz, force, idx, switched);
    if (!err.isEmpty()) {
        return err;
    }
    stopFaceTracking(m_ptzs.at(idx).link.cameraKey);
    refcam::PtzPose pose;
    bool zoomValid = false;
    if (!aimBoxAt(idx, u0, v0, u1, v1, switched, pose, zoomValid)) {
        return fail(QStringLiteral("La calibracion no cubre ese recuadro de la referencia."));
    }
    QJsonObject out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("ptz"), m_ptzs.at(idx).link.displayName);
    out.insert(QStringLiteral("sourceName"), m_ptzs.at(idx).cam.sourceName);
    out.insert(QStringLiteral("switchedFromProgram"), switched);
    out.insert(QStringLiteral("pan"), pose.pan);
    out.insert(QStringLiteral("tilt"), pose.tilt);
    out.insert(QStringLiteral("zoom"), pose.zoom);
    out.insert(QStringLiteral("zoomApplied"), zoomValid);
    if (!zoomValid) {
        out.insert(QStringLiteral("warning"),
                   QStringLiteral("La PTZ no tiene modelo de campo visual medido: se centro el recuadro sin cambiar el zoom."));
    }
    return out;
}

QJsonObject ReferenceDockWidget::faceTrackStartFromExternal(const QString &ptz, double u, double v,
                                                            const QString &framing, bool force)
{
    facetrack::FramingMode mode = m_faceSettings.framing;
    if (!framing.trimmed().isEmpty() && !validFraming(framing, mode)) {
        return fail(QStringLiteral("Encuadre invalido. Usa 'closeup', 'medium' o 'group'."));
    }
    if (mode != m_faceSettings.framing) {
        if (m_framingGroup) {
            if (auto *b = m_framingGroup->button(static_cast<int>(mode))) {
                b->setChecked(true);
            }
        }
        m_faceSettings.framing = mode;
        saveFaceSettings();
    }
    return startFaceTrackingAt(ptz, u, v, force);
}

// The press-and-hold start without the mouse (obs-websocket, follow the speaker): the face
// nearest to (u, v) of the reference, with the dock's framing.
QJsonObject ReferenceDockWidget::startFaceTrackingAt(const QString &ptz, double u, double v, bool force)
{
    if (!m_faceWorker || (!m_faceWorker->engineReady() && !m_faceWorker->engineError().empty())) {
        return fail(QStringLiteral("El motor de deteccion de rostros no esta disponible: %1")
                        .arg(m_faceWorker ? QString::fromStdString(m_faceWorker->engineError()) : QString()));
    }
    if (m_refUuid.isEmpty()) {
        return fail(QStringLiteral("La camara de referencia no tiene fuente de video en OBS."));
    }
    const facetrack::FramingMode mode = m_faceSettings.framing;
    // Same checks as a click, on the PTZ that would be used; the start itself redoes them.
    int idx = -1;
    bool switched = false;
    QJsonObject err = choosePtzForExternal(ptz, force, idx, switched);
    if (!err.isEmpty()) {
        return err;
    }
    if (!m_ptzs.at(idx).fov.isValid()) {
        return fail(QStringLiteral("La PTZ '%1' no tiene modelo de campo visual medido (hace falta para seguir rostros).")
                        .arg(m_ptzs.at(idx).link.displayName));
    }
    // The press-and-hold path, without the mouse: the face nearest to (u, v) is the target.
    m_holdActive = false;
    m_holdU = u;
    m_holdV = v;
    m_holdFaceIdx = faceUnder(u, v);
    const Qt::KeyboardModifiers mods = force ? Qt::ShiftModifier : Qt::NoModifier;
    const QString key = m_ptzs.at(idx).link.cameraKey;

    QJsonObject out;
    out.insert(QStringLiteral("ptz"), m_ptzs.at(idx).link.displayName);
    out.insert(QStringLiteral("sourceName"), m_ptzs.at(idx).cam.sourceName);
    out.insert(QStringLiteral("framing"), QString::fromLatin1(facetrack::framingModeName(mode)));

    const bool fresh = now() - m_refFacesTime < 1.0;
    const bool ready = fresh && m_holdFaceIdx >= 0 && (m_refFaces[static_cast<size_t>(m_holdFaceIdx)].hasEmbedding() ||
                                              !m_faceWorker->hasEmbedder());
    if (ready) {
        startTrackingFromHold(mods);
        if (m_faceSessions.find(key) == m_faceSessions.end()) {
            return fail(plain(m_status->text()));
        }
        out.insert(QStringLiteral("ok"), true);
        out.insert(QStringLiteral("pending"), false);
        out.insert(QStringLiteral("state"),
                   QString::fromLatin1(facetrack::trackStateName(m_faceSessions.at(key).session->state())));
        return out;
    }

    // The face (or its embedding) is not there yet: detect first, then start (as a hold does).
    m_startPending = true;
    m_pendingMods = mods;
    m_pendingSince = now();
    if (!m_refJobInFlight && !m_lastRefImage.isNull()) {
        submitReferenceJob(m_lastRefImage, false, u, v);
    } else {
        pollFrame();
    }
    if (!m_faceTimer.isActive()) {
        m_faceTimer.start(50); // for the timeout of the pending start
    }
    m_status->setText(L("FaceTrack.Detecting"));
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("pending"), true);
    out.insert(QStringLiteral("message"),
               QStringLiteral("Detectando el rostro; consulta 'face_track_status'. Si no hay un rostro cerca del punto, "
                              "la PTZ se centra en el punto sin seguimiento."));
    return out;
}

QJsonObject ReferenceDockWidget::faceTrackStopFromExternal(const QString &ptz, bool all)
{
    QJsonObject out;
    if (all) {
        const int n = static_cast<int>(m_faceSessions.size());
        stopAllFaceTracking();
        out.insert(QStringLiteral("ok"), true);
        out.insert(QStringLiteral("stopped"), n);
        return out;
    }
    const int idx = ptzIndexForExternal(ptz);
    if (idx < 0) {
        return fail(QStringLiteral("No hay una PTZ '%1' asociada a esta camara de referencia.").arg(ptz));
    }
    const QString name = m_ptzs.at(idx).link.displayName;
    if (!stopFaceTracking(m_ptzs.at(idx).link.cameraKey)) {
        return fail(QStringLiteral("La PTZ '%1' no estaba siguiendo un rostro.").arg(name));
    }
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("stopped"), 1);
    out.insert(QStringLiteral("ptz"), name);
    return out;
}

QJsonObject ReferenceDockWidget::faceTrackSetFramingFromExternal(const QString &ptz, const QString &framing)
{
    facetrack::FramingMode mode;
    if (!validFraming(framing, mode)) {
        return fail(QStringLiteral("Encuadre invalido. Usa 'closeup', 'medium' o 'group'."));
    }
    const int idx = ptzIndexForExternal(ptz);
    QJsonObject out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("framing"), QString::fromLatin1(facetrack::framingModeName(mode)));
    if (idx >= 0) {
        auto it = m_faceSessions.find(m_ptzs.at(idx).link.cameraKey);
        if (it != m_faceSessions.end()) {
            it->second.session->setFraming(now(), mode);
            out.insert(QStringLiteral("ptz"), it->second.name);
            out.insert(QStringLiteral("appliedToActiveSession"), true);
        } else {
            out.insert(QStringLiteral("appliedToActiveSession"), false);
        }
    } else if (!ptz.trimmed().isEmpty()) {
        return fail(QStringLiteral("No hay una PTZ '%1' asociada a esta camara de referencia.").arg(ptz));
    }
    // Also the default for the next start (the buttons of the dock).
    if (m_framingGroup) {
        if (auto *b = m_framingGroup->button(static_cast<int>(mode))) {
            b->setChecked(true);
        }
    }
    m_faceSettings.framing = mode;
    saveFaceSettings();
    return out;
}

} // namespace netdev
