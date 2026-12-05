// Reference camera dock: "follow the speaker". With the Kandao 360° panorama as the reference,
// the Kandao's voice direction (DOA, from the PTZ console through KandaoPanoramaHub) picks the
// face the voice comes from and starts tracking it, by the same path as a press-and-hold: the
// "Don't move the camera on Program" rule applies, so with the selected PTZ on air another free
// PTZ takes the new speaker while the one on air stays with the previous one.

#include "reference-dock.hpp"

#include "core/kandao-panorama-hub.hpp"
#include "ui/refcam-text.hpp"

#include <obs.h>

#include <QCheckBox>
#include <QJsonArray>
#include <QJsonValue>
#include <QLabel>

#include <algorithm>
#include <cstring>

namespace netdev {

namespace {

constexpr const char *kKandaoPanoramaSourceId = "kandao_panorama_source";

facetrack::SpeakerParams speakerParams(const FaceTrackingSettings &s)
{
    facetrack::SpeakerParams p;
    p.holdSec = s.speakerHoldMs / 1000.0;
    p.cooldownSec = s.speakerCooldownMs / 1000.0;
    p.toleranceDeg = s.speakerToleranceDeg;
    p.autoBias = s.speakerAutoBias;
    return p;
}

} // namespace

bool ReferenceDockWidget::isKandaoReference() const
{
    if (m_refUuid.isEmpty()) {
        return false;
    }
    obs_source_t *src = obs_get_source_by_uuid(m_refUuid.toUtf8().constData());
    if (!src) {
        return false;
    }
    const char *id = obs_source_get_id(src);
    const bool kandao = id && std::strcmp(id, kKandaoPanoramaSourceId) == 0;
    obs_source_release(src);
    return kandao;
}

// Called when the setting or the reference changes.
void ReferenceDockWidget::updateFollowSpeaker()
{
    const bool kandao = isKandaoReference();
    const bool active = m_faceSettings.followSpeaker && kandao;
    if (m_followSpeakerCheck) {
        m_followSpeakerCheck->blockSignals(true);
        m_followSpeakerCheck->setChecked(m_faceSettings.followSpeaker);
        m_followSpeakerCheck->blockSignals(false);
        m_followSpeakerCheck->setEnabled(kandao);
        m_followSpeakerCheck->setToolTip(kandao ? L("FaceTrack.FollowSpeakerTip") : L("FaceTrack.FollowSpeakerNeedsKandao"));
    }
    if (active != m_followActive) {
        m_followActive = active;
        m_speaker.reset();
        if (active) {
            // The DOA only flows while the Kandao is live: the panorama source asks for it
            // while it is showing, so keep it showing even with the dock hidden.
            m_followShowing.set(m_refUuid);
            if (!m_faceTimer.isActive()) {
                m_faceTimer.start(50); // reference detections while hidden
            }
        } else {
            m_followShowing.clear();
        }
    } else if (active && m_followShowing.uuid() != m_refUuid) {
        m_followShowing.set(m_refUuid);
    }
    KandaoPanoramaHub::instance().setFollowSpeakerActive(active);
}

void ReferenceDockWidget::onSpeaker(double u, double angleDeg, bool speaking, double)
{
    m_lastSpeakerAngle = angleDeg;
    m_lastSpeaking = speaking;
    if (!m_followActive) {
        return;
    }
    const double t = now();
    // Old faces would aim at where someone was: the hold keeps counting, the pick waits.
    std::vector<facetrack::Box> faces;
    if (t - m_refFacesTime < 2.0) {
        for (const facetrack::FaceObservation &f : m_refFaces) {
            faces.push_back(f.det.box);
        }
    }
    std::vector<double> tracked;
    for (const auto &kv : m_faceSessions) {
        facetrack::FaceDetection d;
        if (kv.second.session->active() && kv.second.session->targetReferenceFace(d)) {
            tracked.push_back(d.box.cx());
        }
    }
    m_speaker.params() = speakerParams(m_faceSettings);
    const int idx = m_speaker.update(t, speaking, u, faces, tracked);
    if (idx < 0) {
        return;
    }
    const facetrack::Box &b = faces[static_cast<size_t>(idx)];
    const QJsonObject r = startFaceTrackingAt(QString(), b.cx(), b.cy(), false);
    if (r.value(QStringLiteral("ok")).toBool()) {
        m_status->setText(L("FaceTrack.SpeakerStarted")
                              .arg(angleDeg, 0, 'f', 0)
                              .arg(r.value(QStringLiteral("ptz")).toString()));
    } else {
        m_status->setText(L("FaceTrack.SpeakerFailed").arg(r.value(QStringLiteral("error")).toString()));
    }
}

QJsonObject ReferenceDockWidget::followSpeakerJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("enabled"), m_faceSettings.followSpeaker);
    o.insert(QStringLiteral("available"), isKandaoReference());
    o.insert(QStringLiteral("active"), m_followActive);
    o.insert(QStringLiteral("holdMs"), m_faceSettings.speakerHoldMs);
    o.insert(QStringLiteral("cooldownMs"), m_faceSettings.speakerCooldownMs);
    o.insert(QStringLiteral("toleranceDeg"), m_faceSettings.speakerToleranceDeg);
    o.insert(QStringLiteral("speaking"), m_lastSpeaking);
    o.insert(QStringLiteral("lastAngleDeg"), m_lastSpeakerAngle >= 0.0 ? QJsonValue(m_lastSpeakerAngle) : QJsonValue());
    // What the faces taught the DOA: its offset (added to the raw angle) and the seats.
    QJsonObject bias;
    bias.insert(QStringLiteral("auto"), m_faceSettings.speakerAutoBias);
    bias.insert(QStringLiteral("applied"), m_speaker.biasApplied());
    bias.insert(QStringLiteral("offsetDeg"), m_speaker.biasDeg());
    bias.insert(QStringLiteral("spreadDeg"), m_speaker.biasSpreadDeg());
    bias.insert(QStringLiteral("samples"), m_speaker.biasSamples());
    o.insert(QStringLiteral("doaBias"), bias);
    QJsonArray seats;
    for (const facetrack::SpeakerSelector::Seat &s : m_speaker.seats()) {
        QJsonObject so;
        so.insert(QStringLiteral("id"), s.id);
        so.insert(QStringLiteral("u"), s.u);
        so.insert(QStringLiteral("v"), s.v);
        so.insert(QStringLiteral("score"), s.score);
        so.insert(QStringLiteral("visible"), s.faceIndex >= 0);
        so.insert(QStringLiteral("leading"), s.id == m_speaker.leadingSeat());
        seats.append(so);
    }
    o.insert(QStringLiteral("seats"), seats);
    return o;
}

QJsonObject ReferenceDockWidget::followSpeakerFromExternal(bool enabled, const QJsonObject &params)
{
    if (enabled && !isKandaoReference()) {
        QJsonObject e;
        e.insert(QStringLiteral("ok"), false);
        e.insert(QStringLiteral("error"),
                 QStringLiteral("Seguir a quien habla necesita la fuente 'Kandao 360 (panoramica)' como camara de "
                                "referencia (el angulo de la voz se ubica sobre esa imagen)."));
        return e;
    }
    if (params.contains(QStringLiteral("holdMs"))) {
        m_faceSettings.speakerHoldMs = std::clamp(params.value(QStringLiteral("holdMs")).toInt(), 200, 5000);
    }
    if (params.contains(QStringLiteral("cooldownMs"))) {
        m_faceSettings.speakerCooldownMs = std::clamp(params.value(QStringLiteral("cooldownMs")).toInt(), 0, 60000);
    }
    if (params.contains(QStringLiteral("autoBias"))) {
        m_faceSettings.speakerAutoBias = params.value(QStringLiteral("autoBias")).toBool();
    }
    if (params.value(QStringLiteral("resetBias")).toBool()) {
        m_speaker.resetBias();
    }
    if (params.contains(QStringLiteral("toleranceDeg"))) {
        m_faceSettings.speakerToleranceDeg =
            std::clamp(params.value(QStringLiteral("toleranceDeg")).toDouble(), 3.0, 60.0);
    }
    m_faceSettings.followSpeaker = enabled;
    saveFaceSettings();
    updateFollowSpeaker();
    QJsonObject out = followSpeakerJson();
    out.insert(QStringLiteral("ok"), true);
    return out;
}

} // namespace netdev
