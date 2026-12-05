#include "core/obs-websocket-bridge.hpp"

#include "core/device-registry.hpp"
#include "core/kandao-client.hpp"
#include "core/obs-frame-capture.hpp"
#include "core/obs-websocket-api.h"
#include "core/panorama-store.hpp"
#include "onvif/onvif-client.hpp"
#include "ui/ptz-dock.hpp"
#include "ui/reference-dock.hpp"
#include "plugin-support.h"

#include <obs.h>

#include <QBuffer>
#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <vector>
#include <memory>
#include <thread>

namespace netdev {

namespace {

constexpr const char *kVendorName = "obs-network-device";

QString getStringField(obs_data_t *data, const char *key)
{
    if (!data) return {};
    const char *v = obs_data_get_string(data, key);
    return v ? QString::fromUtf8(v) : QString();
}

void writeJsonToObsData(const QJsonObject &obj, obs_data_t *out)
{
    if (!out) return;
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    obs_data_t *parsed = obs_data_create_from_json(bytes.constData());
    if (parsed) {
        obs_data_apply(out, parsed);
        obs_data_release(parsed);
    }
}

QByteArray encodeImageToJpeg(const QImage &src, int maxWidth, int quality, int &outW, int &outH)
{
    if (src.isNull()) return {};
    QImage img = src;
    if (maxWidth > 0 && img.width() > maxWidth) {
        img = img.scaledToWidth(maxWidth, Qt::SmoothTransformation);
    }
    outW = img.width();
    outH = img.height();

    QByteArray ba;
    QBuffer buf(&ba);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "JPEG", std::clamp(quality, 30, 95));
    return ba;
}

bool resolveCamera(obs_data_t *req, PtzCameraEntry &outCam)
{
    const QString reqUuid = getStringField(req, "sourceUuid").trimmed();
    const QString reqName = getStringField(req, "sourceName").trimmed();
    const QVector<PtzCameraEntry> cams = DeviceRegistry::instance().cameras();
    if (cams.isEmpty()) return false;

    if (!reqUuid.isEmpty()) {
        for (const auto &c : cams) {
            if (c.sourceUuid == reqUuid) {
                outCam = c;
                return true;
            }
        }
    }
    if (!reqName.isEmpty()) {
        for (const auto &c : cams) {
            if (c.sourceName.compare(reqName, Qt::CaseInsensitive) == 0) {
                outCam = c;
                return true;
            }
        }
    }
    outCam = cams.first();
    return true;
}

QString resolveAnySourceUuid(obs_data_t *req, QString &outName)
{
    const QString reqUuid = getStringField(req, "sourceUuid").trimmed();
    const QString reqName = getStringField(req, "sourceName").trimmed();

    if (!reqUuid.isEmpty()) {
        if (obs_source_t *s = obs_get_source_by_uuid(reqUuid.toUtf8().constData())) {
            outName = QString::fromUtf8(obs_source_get_name(s));
            obs_source_release(s);
            return reqUuid;
        }
    }
    if (!reqName.isEmpty()) {
        if (obs_source_t *s = obs_get_source_by_name(reqName.toUtf8().constData())) {
            const char *uuid = obs_source_get_uuid(s);
            outName = QString::fromUtf8(obs_source_get_name(s));
            QString res = uuid ? QString::fromUtf8(uuid) : QString();
            obs_source_release(s);
            if (!res.isEmpty()) return res;
        }
    }
    PtzCameraEntry cam;
    if (resolveCamera(req, cam)) {
        outName = cam.sourceName;
        return cam.sourceUuid;
    }
    return {};
}

struct BridgeContext {
    QString storageBaseDir;
    QPointer<PtzDockWidget> dock;
    QPointer<ReferenceDockWidget> refDock;
};

BridgeContext g_ctx;

QJsonObject errorJson(const QString &message)
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), false);
    o.insert(QStringLiteral("error"), message);
    return o;
}

// Runs `fn` on the reference camera dock (UI thread) and waits for its answer, so the agent
// gets the real result (not calibrated, on Program, no face...) instead of a blind "ok".
QJsonObject callReferenceDock(const std::function<QJsonObject(ReferenceDockWidget &)> &fn)
{
    if (!g_ctx.refDock) {
        return errorJson(QStringLiteral("Dock de camara de referencia no inicializado."));
    }
    QJsonObject out;
    QMetaObject::invokeMethod(
        g_ctx.refDock,
        [&]() {
            if (g_ctx.refDock) {
                out = fn(*g_ctx.refDock);
            }
        },
        Qt::BlockingQueuedConnection);
    return out.isEmpty() ? errorJson(QStringLiteral("Dock de camara de referencia no disponible.")) : out;
}

// The PTZ of a refcam_* / face_track_* request: sourceUuid, else sourceName (empty = selected).
QString ptzSelector(obs_data_t *req)
{
    const QString uuid = getStringField(req, "sourceUuid").trimmed();
    return uuid.isEmpty() ? getStringField(req, "sourceName").trimmed() : uuid;
}

// A normalized image coordinate (0..1) that the request must carry.
bool requiredUnit(obs_data_t *req, const char *key, double &value, QString &error)
{
    if (!req || !obs_data_has_user_value(req, key)) {
        error = QStringLiteral("Falta el parametro '%1' (0.0 a 1.0).").arg(QString::fromLatin1(key));
        return false;
    }
    value = obs_data_get_double(req, key);
    if (value < 0.0 || value > 1.0) {
        error = QStringLiteral("'%1' fuera de rango: %2 (debe ir de 0.0 a 1.0).").arg(QString::fromLatin1(key)).arg(value);
        return false;
    }
    return true;
}

bool optionalBool(obs_data_t *req, const char *key)
{
    return req && obs_data_has_user_value(req, key) && obs_data_get_bool(req, key);
}

// ---------------------------------------------------------------------------
// The requests are described once (requestSpecs(), at the end, next to the handlers):
// the obs-websocket registration, describe_capabilities and the MCP tools come from there.
// ---------------------------------------------------------------------------
struct ParamSpec {
    const char *name;
    const char *type; // "string", "number", "integer", "boolean"
    bool required;
    const char *description;
    double minimum = std::numeric_limits<double>::quiet_NaN();
    double maximum = std::numeric_limits<double>::quiet_NaN();
    std::vector<const char *> choices = {};
};

struct RequestSpec {
    const char *name;
    const char *description;
    std::vector<ParamSpec> params;
    const char *returns;
    obs_websocket_request_callback_function handler;
    bool readOnly; // only looks (MCP readOnlyHint): the agent may call it freely
};

const std::vector<RequestSpec> &requestSpecs();

const char *const kOverview =
    "obs-network-device es un plugin de OBS Studio que gestiona camaras IP ONVIF "
    "con control PTZ (Pan, Tilt, Zoom), mapas panoramicos, presets visuales y "
    "asistencia de apuntado por audio 360 grados (Kandao Meeting Pro Dual-Fisheye + DOA), "
    "una camara de referencia fija calibrada contra las PTZ (apuntar a un punto o recuadro "
    "de su imagen) y seguimiento automatico de rostros con la PTZ. "
    "Sus pedidos (por obs-websocket, vendor 'obs-network-device', o por su servidor MCP) permiten "
    "a un LLM o agente inspeccionar las camaras disponibles, tomar capturas JPEG para ver la escena "
    "en vivo y el panorama completo de la sala, mover camaras PTZ, activar presets guardados, "
    "consultar o configurar el asistente de audio de la Kandao, apuntar las PTZ desde la "
    "camara de referencia y seguir a una persona por su rostro.";

const char *const kWorkflow[] = {
    "1) Llama a 'list_cameras' para conocer las camaras ONVIF/PTZ activas y sus sourceUuid/sourceName.",
    "2) Llama a 'capture_snapshot' (o 'capture_panorama') para recibir una imagen JPEG y ver la escena.",
    "3) Usa 'ptz_list_presets' + 'ptz_goto_preset' para ir a encuadres guardados, o 'ptz_move_absolute' con pan [-1..1], tilt [-1..1], zoom [0..1].",
    "4) Llama de nuevo a 'capture_snapshot' despues de mover la camara para confirmar visualmente el encuadre.",
    "5) Consulta 'kandao_get_status' para leer el angulo DOA de voz (0..360) y las zonas configuradas.",
    "6) Camara de referencia: 'refcam_get_status' con detectFaces=true devuelve las PTZ calibradas y los rostros detectados (u,v normalizados 0..1 sobre la imagen de referencia); 'capture_snapshot' con su reference.sourceName muestra esa imagen.",
    "7) Para encuadrar algo visto en la referencia usa 'refcam_aim_point' (centrar) o 'refcam_aim_box' (centrar y ajustar el zoom al recuadro).",
    "8) Para seguir a una persona usa 'face_track_start' con el u,v de su rostro; consulta 'face_track_status' (aiming -> acquiring -> tracking) y termina con 'face_track_stop'.",
    "9) En una reunion con la Kandao como referencia, 'face_track_follow_speaker' con enabled=true hace que la PTZ siga sola a quien habla.",
};

// "double (requerido, 0..1) - ..." as describe_capabilities has always shown the parameters.
QString paramText(const ParamSpec &p)
{
    const QString t = QString::fromLatin1(p.type);
    const QString type = t == QLatin1String("number") ? QStringLiteral("double")
                         : t == QLatin1String("integer") ? QStringLiteral("int")
                         : t == QLatin1String("boolean") ? QStringLiteral("bool")
                                                         : t;
    QString range;
    if (!std::isnan(p.minimum) && !std::isnan(p.maximum)) {
        range = QStringLiteral(", %1 a %2").arg(p.minimum).arg(p.maximum);
    }
    QString choices;
    for (const char *c : p.choices) {
        choices += (choices.isEmpty() ? QStringLiteral(": ") : QStringLiteral(", ")) + QStringLiteral("'%1'").arg(QLatin1String(c));
    }
    return QStringLiteral("%1 (%2%3)%4 - %5")
        .arg(type, p.required ? QStringLiteral("requerido") : QStringLiteral("opcional"), range, choices,
             QString::fromUtf8(p.description));
}

QJsonObject inputSchema(const RequestSpec &r)
{
    QJsonObject props;
    QJsonArray required;
    for (const ParamSpec &p : r.params) {
        QJsonObject o;
        o.insert(QStringLiteral("type"), QString::fromLatin1(p.type));
        o.insert(QStringLiteral("description"), QString::fromUtf8(p.description));
        if (!std::isnan(p.minimum)) {
            o.insert(QStringLiteral("minimum"), p.minimum);
        }
        if (!std::isnan(p.maximum)) {
            o.insert(QStringLiteral("maximum"), p.maximum);
        }
        if (!p.choices.empty()) {
            QJsonArray e;
            for (const char *c : p.choices) {
                e.append(QString::fromLatin1(c));
            }
            o.insert(QStringLiteral("enum"), e);
        }
        props.insert(QString::fromLatin1(p.name), o);
        if (p.required) {
            required.append(QString::fromLatin1(p.name));
        }
    }
    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("object"));
    schema.insert(QStringLiteral("properties"), props);
    if (!required.isEmpty()) {
        schema.insert(QStringLiteral("required"), required);
    }
    return schema;
}

// ---------------------------------------------------------------------------
// 1. describe_capabilities: manual autodescriptivo pensado para LLMs/agentes
// ---------------------------------------------------------------------------
void handleDescribeCapabilities(obs_data_t *, obs_data_t *resp, void *)
{
    QJsonObject root;
    root.insert(QStringLiteral("ok"), true);
    root.insert(QStringLiteral("vendor"), QString::fromLatin1(kVendorName));
    root.insert(QStringLiteral("version"), QString::fromUtf8(PLUGIN_VERSION));
    root.insert(QStringLiteral("objectOverview"), QString::fromUtf8(kOverview));
    QJsonArray workflow;
    for (const char *w : kWorkflow) {
        workflow.append(QString::fromUtf8(w));
    }
    root.insert(QStringLiteral("recommendedWorkflowForLLM"), workflow);
    QJsonArray reqs;
    for (const RequestSpec &r : requestSpecs()) {
        QJsonObject params;
        for (const ParamSpec &p : r.params) {
            params.insert(QString::fromLatin1(p.name), paramText(p));
        }
        QJsonObject o;
        o.insert(QStringLiteral("requestType"), QString::fromLatin1(r.name));
        o.insert(QStringLiteral("description"), QString::fromUtf8(r.description));
        o.insert(QStringLiteral("parameters"), params);
        o.insert(QStringLiteral("returns"), QString::fromLatin1(r.returns));
        reqs.append(o);
    }
    root.insert(QStringLiteral("requests"), reqs);
    writeJsonToObsData(root, resp);
}

// ---------------------------------------------------------------------------
// 2. list_cameras
// ---------------------------------------------------------------------------
void handleListCameras(obs_data_t *, obs_data_t *resp, void *)
{
    PanoramaStore store(g_ctx.storageBaseDir);
    const QVector<PtzCameraEntry> cams = DeviceRegistry::instance().cameras();
    QJsonArray arr;
    for (const auto &c : cams) {
        QJsonObject o;
        o.insert(QStringLiteral("sourceUuid"), c.sourceUuid);
        o.insert(QStringLiteral("sourceName"), c.sourceName);
        const QUrl devUrl(!c.deviceServiceUrl.isEmpty() ? c.deviceServiceUrl : c.ptzServiceUrl);
        o.insert(QStringLiteral("host"), devUrl.host());
        o.insert(QStringLiteral("ptzUrl"), c.ptzServiceUrl);
        o.insert(QStringLiteral("profileToken"), c.profileToken);
        o.insert(QStringLiteral("hasPtz"), !c.ptzServiceUrl.isEmpty());

        QJsonArray pArr;
        CameraPtzProfile prof;
        QImage unusedPano;
        if (!c.cameraKey.isEmpty() && store.loadProfile(c.cameraKey, c.fallbackHostKey, prof, unusedPano)) {
            for (const auto &pr : prof.savedPresets) {
                QJsonObject po;
                po.insert(QStringLiteral("id"), pr.id);
                po.insert(QStringLiteral("name"), pr.name);
                po.insert(QStringLiteral("pan"), pr.pan);
                po.insert(QStringLiteral("tilt"), pr.tilt);
                po.insert(QStringLiteral("zoom"), pr.zoom);
                pArr.append(po);
            }
        }
        o.insert(QStringLiteral("presets"), pArr);
        arr.append(o);
    }

    QJsonObject out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("count"), arr.size());
    out.insert(QStringLiteral("cameras"), arr);
    writeJsonToObsData(out, resp);
}

// ---------------------------------------------------------------------------
// 3. capture_snapshot (JPEG Base64 + dataUri para vision de LLM)
// ---------------------------------------------------------------------------
void handleCaptureSnapshot(obs_data_t *req, obs_data_t *resp, void *)
{
    QJsonObject out;
    QString sourceName;
    const QString sourceUuid = resolveAnySourceUuid(req, sourceName);
    if (sourceUuid.isEmpty()) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("No se encontro ninguna fuente/camara activa. Especifica sourceName o sourceUuid."));
        writeJsonToObsData(out, resp);
        return;
    }

    const int maxWidth = req && obs_data_has_user_value(req, "maxWidth")
                             ? static_cast<int>(obs_data_get_int(req, "maxWidth"))
                             : 1024;
    const int quality = req && obs_data_has_user_value(req, "quality")
                            ? static_cast<int>(obs_data_get_int(req, "quality"))
                            : 82;

    auto promise = std::make_shared<std::promise<QImage>>();
    std::future<QImage> fut = promise->get_future();

    captureObsSourceFrameAsync(sourceUuid, nullptr, [promise](const QImage &img) {
        try {
            promise->set_value(img);
        } catch (...) {}
    });

    if (fut.wait_for(std::chrono::milliseconds(2500)) != std::future_status::ready) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("Timeout esperando frame de OBS para '%1'.").arg(sourceName));
        writeJsonToObsData(out, resp);
        return;
    }

    const QImage frame = fut.get();
    if (frame.isNull()) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("La fuente '%1' no devolvio un frame valido (puede estar inactiva o sin video).").arg(sourceName));
        writeJsonToObsData(out, resp);
        return;
    }

    int outW = 0, outH = 0;
    const QByteArray jpg = encodeImageToJpeg(frame, std::clamp(maxWidth, 160, 1920), quality, outW, outH);
    const QString b64 = QString::fromLatin1(jpg.toBase64());

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("sourceName"), sourceName);
    out.insert(QStringLiteral("sourceUuid"), sourceUuid);
    out.insert(QStringLiteral("width"), outW);
    out.insert(QStringLiteral("height"), outH);
    out.insert(QStringLiteral("mimeType"), QStringLiteral("image/jpeg"));
    out.insert(QStringLiteral("imageBase64"), b64);
    out.insert(QStringLiteral("dataUri"), QStringLiteral("data:image/jpeg;base64,") + b64);
    writeJsonToObsData(out, resp);
}

// ---------------------------------------------------------------------------
// 4. capture_panorama (panorama actual o Kandao 360 Live en JPEG Base64)
// ---------------------------------------------------------------------------
void handleCapturePanorama(obs_data_t *req, obs_data_t *resp, void *)
{
    QJsonObject out;
    const int maxWidth = req && obs_data_has_user_value(req, "maxWidth")
                             ? static_cast<int>(obs_data_get_int(req, "maxWidth"))
                             : 1280;
    const int quality = req && obs_data_has_user_value(req, "quality")
                            ? static_cast<int>(obs_data_get_int(req, "quality"))
                            : 82;

    QImage panoImg;
    PanoramaMeta meta;
    bool isKandaoLive = false;

    if (g_ctx.dock) {
        QMetaObject::invokeMethod(
            g_ctx.dock,
            [&]() {
                if (g_ctx.dock) {
                    panoImg = g_ctx.dock->currentDisplayedPanorama(meta, isKandaoLive);
                }
            },
            Qt::BlockingQueuedConnection);
    }

    if (panoImg.isNull()) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("No hay panorama disponible todavia (captura uno o activa Kandao 360 Live)."));
        writeJsonToObsData(out, resp);
        return;
    }

    int outW = 0, outH = 0;
    const QByteArray jpg = encodeImageToJpeg(panoImg, std::clamp(maxWidth, 320, 2560), quality, outW, outH);
    const QString b64 = QString::fromLatin1(jpg.toBase64());

    QJsonObject metaObj;
    metaObj.insert(QStringLiteral("panMin"), meta.panMin);
    metaObj.insert(QStringLiteral("panMax"), meta.panMax);
    metaObj.insert(QStringLiteral("tiltMin"), meta.tiltMin);
    metaObj.insert(QStringLiteral("tiltMax"), meta.tiltMax);

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("isKandaoLive"), isKandaoLive);
    out.insert(QStringLiteral("width"), outW);
    out.insert(QStringLiteral("height"), outH);
    out.insert(QStringLiteral("mimeType"), QStringLiteral("image/jpeg"));
    out.insert(QStringLiteral("meta"), metaObj);
    out.insert(QStringLiteral("imageBase64"), b64);
    out.insert(QStringLiteral("dataUri"), QStringLiteral("data:image/jpeg;base64,") + b64);
    writeJsonToObsData(out, resp);
}

// ---------------------------------------------------------------------------
// 5. PTZ control requests (ptz_move_absolute, ptz_home, ptz_stop, presets)
// ---------------------------------------------------------------------------
void handlePtzMoveAbsolute(obs_data_t *req, obs_data_t *resp, void *)
{
    QJsonObject out;
    PtzCameraEntry cam;
    if (!resolveCamera(req, cam) || cam.ptzServiceUrl.isEmpty()) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("No hay camara PTZ ONVIF disponible."));
        writeJsonToObsData(out, resp);
        return;
    }

    const double pan = std::clamp(obs_data_get_double(req, "pan"), -1.0, 1.0);
    const double tilt = std::clamp(obs_data_get_double(req, "tilt"), -1.0, 1.0);
    const bool hasZoom = req && obs_data_has_user_value(req, "zoom");
    const double zoom = hasZoom ? std::clamp(obs_data_get_double(req, "zoom"), 0.0, 1.0) : -1.0;

    if (g_ctx.dock) {
        QMetaObject::invokeMethod(
            g_ctx.dock,
            [cam, pan, tilt, zoom]() {
                if (g_ctx.dock) {
                    g_ctx.dock->selectCameraBySourceUuid(cam.sourceUuid);
                    g_ctx.dock->moveAbsoluteFromExternal(pan, tilt, zoom);
                }
            },
            Qt::QueuedConnection);
    }

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("sourceName"), cam.sourceName);
    out.insert(QStringLiteral("pan"), pan);
    out.insert(QStringLiteral("tilt"), tilt);
    if (hasZoom) out.insert(QStringLiteral("zoom"), zoom);
    writeJsonToObsData(out, resp);
}

void handlePtzHome(obs_data_t *req, obs_data_t *resp, void *)
{
    QJsonObject out;
    PtzCameraEntry cam;
    if (!resolveCamera(req, cam)) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("No hay camara PTZ disponible."));
        writeJsonToObsData(out, resp);
        return;
    }
    if (g_ctx.dock) {
        QMetaObject::invokeMethod(
            g_ctx.dock,
            [cam]() {
                if (g_ctx.dock) {
                    g_ctx.dock->selectCameraBySourceUuid(cam.sourceUuid);
                    g_ctx.dock->triggerHomeFromExternal();
                }
            },
            Qt::QueuedConnection);
    }
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("sourceName"), cam.sourceName);
    writeJsonToObsData(out, resp);
}

void handlePtzStop(obs_data_t *req, obs_data_t *resp, void *)
{
    QJsonObject out;
    PtzCameraEntry cam;
    if (!resolveCamera(req, cam)) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("No hay camara PTZ disponible."));
        writeJsonToObsData(out, resp);
        return;
    }
    if (g_ctx.dock) {
        QMetaObject::invokeMethod(
            g_ctx.dock,
            [cam]() {
                if (g_ctx.dock) {
                    g_ctx.dock->selectCameraBySourceUuid(cam.sourceUuid);
                    g_ctx.dock->triggerStopFromExternal();
                }
            },
            Qt::QueuedConnection);
    }
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("sourceName"), cam.sourceName);
    writeJsonToObsData(out, resp);
}

void handlePtzListPresets(obs_data_t *req, obs_data_t *resp, void *)
{
    QJsonObject out;
    PtzCameraEntry cam;
    if (!resolveCamera(req, cam)) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("No hay camara PTZ disponible."));
        writeJsonToObsData(out, resp);
        return;
    }

    PanoramaStore store(g_ctx.storageBaseDir);
    CameraPtzProfile prof;
    QImage unusedPano;
    QJsonArray arr;
    if (!cam.cameraKey.isEmpty() && store.loadProfile(cam.cameraKey, cam.fallbackHostKey, prof, unusedPano)) {
        for (const auto &pr : prof.savedPresets) {
            QJsonObject po;
            po.insert(QStringLiteral("id"), pr.id);
            po.insert(QStringLiteral("name"), pr.name);
            po.insert(QStringLiteral("pan"), pr.pan);
            po.insert(QStringLiteral("tilt"), pr.tilt);
            po.insert(QStringLiteral("zoom"), pr.zoom);
            arr.append(po);
        }
    }

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("sourceName"), cam.sourceName);
    out.insert(QStringLiteral("presets"), arr);
    writeJsonToObsData(out, resp);
}

void handlePtzGotoPreset(obs_data_t *req, obs_data_t *resp, void *)
{
    QJsonObject out;
    PtzCameraEntry cam;
    if (!resolveCamera(req, cam)) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("No hay camara PTZ disponible."));
        writeJsonToObsData(out, resp);
        return;
    }

    const QString presetId = getStringField(req, "presetId").trimmed();
    const QString presetName = getStringField(req, "presetName").trimmed();
    PanoramaStore store(g_ctx.storageBaseDir);
    CameraPtzProfile prof;
    SavedPtzPreset found;
    bool okFound = false;
    QImage unusedPano;

    if (!cam.cameraKey.isEmpty() && store.loadProfile(cam.cameraKey, cam.fallbackHostKey, prof, unusedPano)) {
        for (const auto &pr : prof.savedPresets) {
            if ((!presetId.isEmpty() && pr.id == presetId) ||
                (!presetName.isEmpty() && pr.name.compare(presetName, Qt::CaseInsensitive) == 0)) {
                found = pr;
                okFound = true;
                break;
            }
        }
    }

    if (!okFound) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("Preset no encontrado en '%1'.").arg(cam.sourceName));
        writeJsonToObsData(out, resp);
        return;
    }

    if (g_ctx.dock) {
        QMetaObject::invokeMethod(
            g_ctx.dock,
            [cam, found]() {
                if (g_ctx.dock) {
                    g_ctx.dock->selectCameraBySourceUuid(cam.sourceUuid);
                    g_ctx.dock->gotoPresetByIdFromExternal(found.id);
                }
            },
            Qt::QueuedConnection);
    }

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("sourceName"), cam.sourceName);
    out.insert(QStringLiteral("presetId"), found.id);
    out.insert(QStringLiteral("presetName"), found.name);
    out.insert(QStringLiteral("pan"), found.pan);
    out.insert(QStringLiteral("tilt"), found.tilt);
    out.insert(QStringLiteral("zoom"), found.zoom);
    writeJsonToObsData(out, resp);
}

// ---------------------------------------------------------------------------
// 6. Kandao 360 & Audio DOA requests
// ---------------------------------------------------------------------------
void handleKandaoGetStatus(obs_data_t *, obs_data_t *resp, void *)
{
    QJsonObject out;
    if (!g_ctx.dock) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("Consola PTZ/Kandao no inicializada."));
        writeJsonToObsData(out, resp);
        return;
    }

    QJsonObject statusObj;
    QMetaObject::invokeMethod(
        g_ctx.dock,
        [&]() {
            if (g_ctx.dock) {
                statusObj = g_ctx.dock->kandaoStatusJson();
            }
        },
        Qt::BlockingQueuedConnection);

    statusObj.insert(QStringLiteral("ok"), true);
    writeJsonToObsData(statusObj, resp);
}

void handleKandaoSetAssistMode(obs_data_t *req, obs_data_t *resp, void *)
{
    QJsonObject out;
    const QString mode = getStringField(req, "mode").trimmed().toLower();
    int idx = -1;
    if (mode == QStringLiteral("manual")) idx = 0;
    else if (mode == QStringLiteral("assisted") || mode == QStringLiteral("asistido")) idx = 1;
    else if (mode == QStringLiteral("auto")) idx = 2;

    if (idx < 0) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("Modo invalido. Usa 'manual', 'assisted' o 'auto'."));
        writeJsonToObsData(out, resp);
        return;
    }

    if (g_ctx.dock) {
        QMetaObject::invokeMethod(
            g_ctx.dock,
            [idx]() {
                if (g_ctx.dock) {
                    g_ctx.dock->setAssistModeFromExternal(idx);
                }
            },
            Qt::QueuedConnection);
    }

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("assistMode"), mode);
    writeJsonToObsData(out, resp);
}

// ---------------------------------------------------------------------------
// 7. Camara de referencia y seguimiento de rostros
// ---------------------------------------------------------------------------
void handleRefcamGetStatus(obs_data_t *req, obs_data_t *resp, void *)
{
    if (optionalBool(req, "detectFaces") && g_ctx.refDock) {
        int base = -1;
        QMetaObject::invokeMethod(
            g_ctx.refDock,
            [&]() {
                if (g_ctx.refDock) {
                    base = g_ctx.refDock->requestReferenceFacesFromExternal();
                }
            },
            Qt::BlockingQueuedConnection);
        // Wait (off the UI thread) for the detection to finish.
        for (int waited = 0; base >= 0 && waited < 2500; waited += 100) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const QJsonObject st = callReferenceDock([](ReferenceDockWidget &d) { return d.statusJsonForExternal(); });
            if (st.value(QStringLiteral("detectionCount")).toInt() > base) {
                break;
            }
        }
    }
    writeJsonToObsData(callReferenceDock([](ReferenceDockWidget &d) { return d.statusJsonForExternal(); }), resp);
}

void handleRefcamAimPoint(obs_data_t *req, obs_data_t *resp, void *)
{
    double u = 0.0, v = 0.0;
    QString error;
    if (!requiredUnit(req, "u", u, error) || !requiredUnit(req, "v", v, error)) {
        writeJsonToObsData(errorJson(error), resp);
        return;
    }
    const QString ptz = ptzSelector(req);
    const bool force = optionalBool(req, "force");
    writeJsonToObsData(callReferenceDock([&](ReferenceDockWidget &d) { return d.aimPointFromExternal(ptz, u, v, force); }),
                       resp);
}

void handleRefcamAimBox(obs_data_t *req, obs_data_t *resp, void *)
{
    double u0 = 0.0, v0 = 0.0, u1 = 0.0, v1 = 0.0;
    QString error;
    if (!requiredUnit(req, "u0", u0, error) || !requiredUnit(req, "v0", v0, error) ||
        !requiredUnit(req, "u1", u1, error) || !requiredUnit(req, "v1", v1, error)) {
        writeJsonToObsData(errorJson(error), resp);
        return;
    }
    if (std::abs(u1 - u0) < 0.005 || std::abs(v1 - v0) < 0.005) {
        writeJsonToObsData(errorJson(QStringLiteral("Recuadro demasiado chico: usa 'refcam_aim_point' para un punto.")), resp);
        return;
    }
    const QString ptz = ptzSelector(req);
    const bool force = optionalBool(req, "force");
    writeJsonToObsData(callReferenceDock([&](ReferenceDockWidget &d) {
                           return d.aimBoxFromExternal(ptz, u0, v0, u1, v1, force);
                       }),
                       resp);
}

void handleFaceTrackStart(obs_data_t *req, obs_data_t *resp, void *)
{
    double u = 0.0, v = 0.0;
    QString error;
    if (!requiredUnit(req, "u", u, error) || !requiredUnit(req, "v", v, error)) {
        writeJsonToObsData(errorJson(error), resp);
        return;
    }
    const QString ptz = ptzSelector(req);
    const QString framing = getStringField(req, "framing");
    const bool force = optionalBool(req, "force");
    writeJsonToObsData(callReferenceDock([&](ReferenceDockWidget &d) {
                           return d.faceTrackStartFromExternal(ptz, u, v, framing, force);
                       }),
                       resp);
}

void handleFaceTrackStop(obs_data_t *req, obs_data_t *resp, void *)
{
    const QString ptz = ptzSelector(req);
    const bool all = optionalBool(req, "all");
    writeJsonToObsData(callReferenceDock([&](ReferenceDockWidget &d) { return d.faceTrackStopFromExternal(ptz, all); }),
                       resp);
}

void handleFaceTrackSetFraming(obs_data_t *req, obs_data_t *resp, void *)
{
    const QString ptz = ptzSelector(req);
    const QString framing = getStringField(req, "framing");
    writeJsonToObsData(callReferenceDock([&](ReferenceDockWidget &d) {
                           return d.faceTrackSetFramingFromExternal(ptz, framing);
                       }),
                       resp);
}

void handleFaceTrackFollowSpeaker(obs_data_t *req, obs_data_t *resp, void *)
{
    if (!req || !obs_data_has_user_value(req, "enabled")) {
        writeJsonToObsData(errorJson(QStringLiteral("Falta el parametro 'enabled' (true/false).")), resp);
        return;
    }
    const bool enabled = obs_data_get_bool(req, "enabled");
    QJsonObject params;
    if (obs_data_has_user_value(req, "holdMs")) {
        params.insert(QStringLiteral("holdMs"), static_cast<int>(obs_data_get_int(req, "holdMs")));
    }
    if (obs_data_has_user_value(req, "cooldownMs")) {
        params.insert(QStringLiteral("cooldownMs"), static_cast<int>(obs_data_get_int(req, "cooldownMs")));
    }
    if (obs_data_has_user_value(req, "toleranceDeg")) {
        params.insert(QStringLiteral("toleranceDeg"), obs_data_get_double(req, "toleranceDeg"));
    }
    if (obs_data_has_user_value(req, "autoBias")) {
        params.insert(QStringLiteral("autoBias"), obs_data_get_bool(req, "autoBias"));
    }
    if (obs_data_has_user_value(req, "resetBias")) {
        params.insert(QStringLiteral("resetBias"), obs_data_get_bool(req, "resetBias"));
    }
    writeJsonToObsData(callReferenceDock([&](ReferenceDockWidget &d) { return d.followSpeakerFromExternal(enabled, params); }),
                       resp);
}

void handleFaceTrackStatus(obs_data_t *, obs_data_t *resp, void *)
{
    QJsonObject st = callReferenceDock([](ReferenceDockWidget &d) { return d.statusJsonForExternal(); });
    if (!st.value(QStringLiteral("ok")).toBool()) {
        writeJsonToObsData(st, resp);
        return;
    }
    QJsonObject out = st.value(QStringLiteral("faceTracking")).toObject();
    out.insert(QStringLiteral("ok"), true);
    writeJsonToObsData(out, resp);
}

const std::vector<RequestSpec> &requestSpecs()
{
    const ParamSpec camName{"sourceName", "string", false, "Nombre de la fuente de la camara en OBS. Si se omite usa la primera camara registrada."};
    const ParamSpec camUuid{"sourceUuid", "string", false, "UUID de la fuente de la camara en OBS."};
    const ParamSpec ptz{"sourceName", "string", false, "PTZ asociada a la camara de referencia (nombre o UUID de su fuente en OBS). Si se omite usa la PTZ seleccionada en el dock."};
    const ParamSpec force{"force", "boolean", false, "Mover la PTZ aunque este al aire con 'No mover la camara al aire' activo (defecto false)."};
    const ParamSpec maxWidth{"maxWidth", "integer", false, "Ancho maximo del JPEG para reducir tokens de vision (defecto 1024).", 160, 1920};
    const ParamSpec quality{"quality", "integer", false, "Calidad JPEG (defecto 82).", 30, 95};
    const auto unit = [](const char *name, const char *desc) { return ParamSpec{name, "number", true, desc, 0.0, 1.0}; };
    const std::vector<const char *> framings{"closeup", "medium", "group"};
    const double nan = std::numeric_limits<double>::quiet_NaN();

    static const std::vector<RequestSpec> specs{
        {"describe_capabilities",
         "Devuelve esta documentacion completa del plugin, el proposito del sistema y la especificacion de cada comando para que un LLM sepa operarlo.",
         {}, "{ok, vendor, objectOverview, recommendedWorkflowForLLM, requests[]}", handleDescribeCapabilities, true},
        {"list_cameras",
         "Lista todas las camaras de red ONVIF/PTZ registradas actualmente en OBS Studio junto con su estado y presets visuales guardados.",
         {}, "{ok, count, cameras[{sourceUuid, sourceName, host, ptzUrl, profileToken, presets[]}]}", handleListCameras, true},
        {"capture_snapshot",
         "Captura un frame en vivo de cualquier fuente de OBS (camara, camara de referencia, panoramica Kandao...) y lo devuelve en JPEG para analisis visual.",
         {{"sourceName", "string", false, "Nombre de la fuente en OBS. Si se omite usa la primera camara registrada."},
          {"sourceUuid", "string", false, "UUID de la fuente en OBS."}, maxWidth, quality},
         "{ok, sourceName, sourceUuid, width, height, mimeType, imageBase64, dataUri}", handleCaptureSnapshot, true},
        {"capture_panorama",
         "Devuelve una captura JPEG del mapa panoramico actual (la franja 360 en vivo de la Kandao si esta activa, o el panorama PTZ guardado).",
         {{"maxWidth", "integer", false, "Ancho maximo del panorama JPEG (defecto 1280).", 320, 2560}, quality},
         "{ok, isKandaoLive, width, height, mimeType, imageBase64, dataUri, meta{panMin,panMax,tiltMin,tiltMax}}",
         handleCapturePanorama, true},
        {"ptz_move_absolute", "Mueve la camara PTZ ONVIF a coordenadas absolutas de Pan, Tilt y opcionalmente Zoom.",
         {camUuid, camName,
          {"pan", "number", true, "Paneo horizontal (-1 izquierda, 0 centro, +1 derecha).", -1.0, 1.0},
          {"tilt", "number", true, "Inclinacion vertical (-1 abajo, 0 centro, +1 arriba).", -1.0, 1.0},
          {"zoom", "number", false, "Nivel de zoom optico (0 gran angular, 1 zoom maximo).", 0.0, 1.0}},
         "{ok, sourceName, pan, tilt, zoom}", handlePtzMoveAbsolute, false},
        {"ptz_home", "Envia la camara PTZ a su posicion Home configurada.", {camUuid, camName}, "{ok, sourceName}",
         handlePtzHome, false},
        {"ptz_stop", "Detiene inmediatamente cualquier movimiento continuo de la camara PTZ.", {camUuid, camName},
         "{ok, sourceName}", handlePtzStop, false},
        {"ptz_list_presets", "Lista los presets visuales guardados (id, nombre, pan, tilt, zoom) para la camara.",
         {camUuid, camName}, "{ok, sourceName, presets[{id, name, pan, tilt, zoom}]}", handlePtzListPresets, true},
        {"ptz_goto_preset", "Mueve la camara PTZ al preset visual guardado indicado por presetId o presetName.",
         {camUuid, camName, {"presetId", "string", false, "ID del preset visual a invocar."},
          {"presetName", "string", false, "Nombre del preset (busqueda sin distinguir mayusculas)."}},
         "{ok, sourceName, presetId, presetName, pan, tilt, zoom}", handlePtzGotoPreset, false},
        {"kandao_get_status",
         "Devuelve el estado del modulo Kandao 360 Live: URL, modo de asistencia de audio (manual/assisted/auto), calibracion fisheye y zonas angulares configuradas.",
         {}, "{ok, liveRunning, baseUrl, assistMode, holdMs, cooldownMs, zones[]}", handleKandaoGetStatus, true},
        {"kandao_set_assist_mode",
         "Cambia el modo de asistencia de apuntado por audio DOA de la Kandao (manual, asistido por operador o automatico).",
         {{"mode", "string", true, "Modo de asistencia.", nan, nan, {"manual", "assisted", "auto"}}}, "{ok, assistMode}",
         handleKandaoSetAssistMode, false},
        {"refcam_get_status",
         "Estado de la camara de referencia: su fuente en OBS, las PTZ asociadas (calibradas, al aire, posicion), los rostros detectados en su imagen y las sesiones de seguimiento.",
         {{"detectFaces", "boolean", false, "Detectar rostros en un frame nuevo de la referencia antes de responder (espera hasta 2.5 s)."}},
         "{ok, reference{name, sourceName, sourceUuid, avoidProgram, depthBlend, aspect}, ptzs[{index, name, sourceName, sourceUuid, selected, online, calibrated, hasFovModel, onProgram, onPreview, pose}], faces[{index, u, v, x, y, w, h, score}], facesAgeMs, faceTracking{engineReady, defaultFraming, sessions[], followSpeaker}}",
         handleRefcamGetStatus, true},
        {"refcam_aim_point",
         "Centra la PTZ en un punto de la imagen de la camara de referencia (como un clic en el dock). Detiene el seguimiento de rostro de esa PTZ.",
         {unit("u", "Posicion horizontal en la imagen de referencia (0 izquierda, 1 derecha)."),
          unit("v", "Posicion vertical en la imagen de referencia (0 arriba, 1 abajo)."), ptz, force},
         "{ok, ptz, sourceName, switchedFromProgram, pan, tilt}", handleRefcamAimPoint, false},
        {"refcam_aim_box",
         "Encuadra con la PTZ un recuadro de la imagen de referencia: lo centra y ajusta el zoom para que lo llene (el zoom requiere el modelo de campo visual medido de la PTZ).",
         {unit("u0", "Esquina del recuadro en la referencia."), unit("v0", "Esquina del recuadro en la referencia."),
          unit("u1", "Esquina opuesta."), unit("v1", "Esquina opuesta."), ptz, force},
         "{ok, ptz, sourceName, switchedFromProgram, pan, tilt, zoom, zoomApplied, warning?}", handleRefcamAimBox, false},
        {"face_track_start",
         "Empieza a seguir con la PTZ el rostro mas cercano a (u,v) de la imagen de referencia (como mantener apretado sobre un rostro en el dock). Requiere PTZ calibrada y con modelo de campo visual.",
         {unit("u", "Centro del rostro en la referencia (de refcam_get_status.faces)."), unit("v", "Centro del rostro en la referencia."),
          {"framing", "string", false, "Encuadre: rostro y hombros, cintura arriba o todos los rostros. Defecto: el elegido en el dock.", nan, nan, framings},
          ptz, force},
         "{ok, ptz, sourceName, framing, pending, state?, message?}", handleFaceTrackStart, false},
        {"face_track_stop", "Detiene el seguimiento de rostro de la PTZ (la camara se detiene donde esta).",
         {ptz, {"all", "boolean", false, "Detener el seguimiento de todas las PTZ (defecto false)."}},
         "{ok, stopped, ptz?}", handleFaceTrackStop, false},
        {"face_track_set_framing",
         "Cambia el encuadre del seguimiento en curso de la PTZ y el encuadre por defecto del proximo seguimiento.",
         {{"framing", "string", true, "Encuadre.", nan, nan, framings}, ptz}, "{ok, framing, ptz?, appliedToActiveSession}",
         handleFaceTrackSetFraming, false},
        {"face_track_follow_speaker",
         "Seguir a quien habla: con la fuente 'Kandao 360 (panoramica)' como camara de referencia, el angulo de la voz (DOA), ayudado por los rostros detectados, elige a la persona y la PTZ la sigue. Respeta 'No mover la camara al aire' (otra PTZ libre toma al nuevo orador). Mientras esta activo, las zonas de audio de la Kandao no mueven presets.",
         {{"enabled", "boolean", true, "Activar o desactivar el seguimiento automatico de quien habla."},
          {"holdMs", "integer", false, "La voz debe mantenerse en una direccion este tiempo antes de cambiar (defecto 800).", 200, 5000},
          {"cooldownMs", "integer", false, "Tiempo minimo entre dos cambios automaticos (defecto 4000).", 0, 60000},
          {"toleranceDeg", "number", false, "Precision del angulo de voz: rostros dentro de este angulo cuentan como quien habla (defecto 15).", 3, 60},
          {"autoBias", "boolean", false, "Aprender el desvio del angulo de voz comparandolo con los rostros detectados (defecto true)."},
          {"resetBias", "boolean", false, "Olvidar el desvio aprendido (por ejemplo despues de cambiar el Yaw de la Kandao)."}},
         "{ok, enabled, available, active, holdMs, cooldownMs, toleranceDeg, speaking, lastAngleDeg, doaBias{auto, applied, offsetDeg, spreadDeg, samples}, seats[{id, u, v, score, visible, leading}]}",
         handleFaceTrackFollowSpeaker, false},
        {"face_track_status",
         "Estado del seguimiento de rostros: motor de deteccion y, por PTZ, estado (aiming, acquiring, tracking, searching, lost, paused), encuadre y estadisticas.",
         {}, "{ok, engineReady, engineError?, defaultFraming, startPending, sessions[{name, sourceName, sourceUuid, state, message, framing, groupMembers, stats}], followSpeaker{enabled, available, active, lastAngleDeg, doaBias, seats}}",
         handleFaceTrackStatus, true},
    };
    return specs;
}

const RequestSpec *findSpec(const QString &name)
{
    for (const RequestSpec &r : requestSpecs()) {
        if (name == QLatin1String(r.name)) {
            return &r;
        }
    }
    return nullptr;
}

} // namespace

ObsWebSocketBridge &ObsWebSocketBridge::instance()
{
    static ObsWebSocketBridge inst;
    return inst;
}

void ObsWebSocketBridge::initialize(const QString &storageBaseDir, PtzDockWidget *dock)
{
    m_storageBaseDir = storageBaseDir;
    m_dock = dock;
    g_ctx.storageBaseDir = storageBaseDir;
    g_ctx.dock = dock;

    if (m_vendor) return;

    m_vendor = obs_websocket_register_vendor(kVendorName);
    if (!m_vendor) {
        blog(LOG_INFO, "[obs-network-device] obs-websocket no disponible; registro de vendor omitido.");
        return;
    }

    for (const RequestSpec &r : requestSpecs()) {
        obs_websocket_vendor_register_request(m_vendor, r.name, r.handler, nullptr);
    }

    blog(LOG_INFO, "[obs-network-device] Vendor '%s' registrado en obs-websocket (%d requests disponibles para LLM/MCP).",
         kVendorName, static_cast<int>(requestSpecs().size()));
}

QJsonArray ObsWebSocketBridge::mcpTools()
{
    QJsonArray tools;
    for (const RequestSpec &r : requestSpecs()) {
        QJsonObject t;
        t.insert(QStringLiteral("name"), QString::fromLatin1(r.name));
        t.insert(QStringLiteral("description"),
                 QString::fromUtf8(r.description) + QStringLiteral(" Devuelve: ") + QString::fromLatin1(r.returns));
        t.insert(QStringLiteral("inputSchema"), inputSchema(r));
        QJsonObject ann;
        ann.insert(QStringLiteral("readOnlyHint"), r.readOnly);
        ann.insert(QStringLiteral("openWorldHint"), false);
        t.insert(QStringLiteral("annotations"), ann);
        tools.append(t);
    }
    return tools;
}

QJsonObject ObsWebSocketBridge::callRequest(const QString &name, const QJsonObject &args, bool &known)
{
    const RequestSpec *spec = findSpec(name);
    known = spec != nullptr;
    if (!spec) {
        return QJsonObject();
    }
    obs_data_t *req = obs_data_create_from_json(QJsonDocument(args).toJson(QJsonDocument::Compact).constData());
    if (!req) {
        req = obs_data_create();
    }
    obs_data_t *resp = obs_data_create();
    spec->handler(req, resp, nullptr);
    const char *json = obs_data_get_json(resp);
    const QJsonObject out = QJsonDocument::fromJson(json ? QByteArray(json) : QByteArray()).object();
    obs_data_release(resp);
    obs_data_release(req);
    return out;
}

QString ObsWebSocketBridge::agentInstructions()
{
    QString s = QString::fromUtf8(kOverview) + QStringLiteral("\n\nFlujo recomendado:\n");
    for (const char *w : kWorkflow) {
        s += QString::fromUtf8(w) + QLatin1Char('\n');
    }
    s += QStringLiteral("\nCoordenadas: u,v normalizados 0..1 sobre la imagen (0,0 arriba a la izquierda); pan/tilt ONVIF -1..1, zoom 0..1. "
                        "Las capturas llegan como imagenes; verifica cada movimiento con una captura.");
    return s;
}

void ObsWebSocketBridge::setReferenceDock(ReferenceDockWidget *dock)
{
    g_ctx.refDock = dock;
}

void ObsWebSocketBridge::setDock(PtzDockWidget *dock)
{
    m_dock = dock;
    g_ctx.dock = dock;
}

void ObsWebSocketBridge::shutdown()
{
    g_ctx.dock = nullptr;
    g_ctx.refDock = nullptr;
    m_dock = nullptr;
    m_vendor = nullptr;
}

void ObsWebSocketBridge::emitKandaoAudioEvent(const KandaoAudioEvent &ev)
{
    if (!m_vendor) return;
    obs_data_t *data = obs_data_create();
    obs_data_set_double(data, "angleDeg", ev.angleDeg);
    obs_data_set_bool(data, "speaking", ev.speaking);
    obs_data_set_double(data, "level", ev.level);
    obs_data_set_string(data, "matchedZoneId", ev.matchedZoneId.toUtf8().constData());
    obs_data_set_int(data, "timestampMs", ev.timestampMs);
    obs_websocket_vendor_emit_event(m_vendor, "kandao_audio_doa", data);
    obs_data_release(data);
}

} // namespace netdev
