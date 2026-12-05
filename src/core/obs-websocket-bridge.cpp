#include "core/obs-websocket-bridge.hpp"

#include "core/device-registry.hpp"
#include "core/hdx-client.hpp"
#include "core/kandao-app-api.hpp"
#include "core/kandao-client.hpp"
#include "core/obs-frame-capture.hpp"
#include "core/obs-websocket-api.h"
#include "core/panorama-store.hpp"
#include "onvif/onvif-client.hpp"
#include "output/hdx-srt-sender.hpp"
#include "ui/ptz-dock.hpp"
#include "ui/reference-dock.hpp"
#include "plugin-support.h"

#include <obs.h>
#include <obs-frontend-api.h>

#include <QBuffer>
#include <QDateTime>
#include <QImage>
#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QRegularExpression>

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
    "10) Kandao: 'kandao_list_devices' encuentra las Kandao de la red; 'kandao_get_controls' / 'kandao_set_controls' leen y cambian cada control de hardware; 'kandao_app_status' / 'kandao_set_config' la transmision; 'kandao_snapshot' ve cada camara; 'kandao_events' sigue sus eventos.",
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

// ---------------------------------------------------------------------------
// 8. Kandao: control total de la app Kandao MultiStreamer (todas las Kandao de la red)
// ---------------------------------------------------------------------------
QJsonObject requestJson(obs_data_t *req)
{
    const char *json = req ? obs_data_get_json(req) : nullptr;
    return json ? QJsonDocument::fromJson(QByteArray(json)).object() : QJsonObject();
}

// The Kandao configured in the PTZ console, the default target.
QString consoleKandaoUrl()
{
    QString url;
    if (g_ctx.dock) {
        QMetaObject::invokeMethod(
            g_ctx.dock,
            [&]() {
                if (g_ctx.dock) {
                    url = g_ctx.dock->kandaoStatusJson().value(QStringLiteral("baseUrl")).toString();
                }
            },
            Qt::BlockingQueuedConnection);
    }
    return url;
}

bool resolveKandao(const QJsonObject &args, QString &baseUrl, obs_data_t *resp)
{
    QString err;
    baseUrl = KandaoDirectory::instance().resolve(args.value(QStringLiteral("device")).toString(), consoleKandaoUrl(), &err);
    if (baseUrl.isEmpty()) {
        writeJsonToObsData(errorJson(err), resp);
        return false;
    }
    return true;
}

// The app's answer as ours: {ok, device, ...its fields} or {ok:false, error, device}.
void writeKandaoResult(const KandaoHttpResult &r, const QString &baseUrl, obs_data_t *resp,
                       const QJsonObject &extra = QJsonObject())
{
    QJsonObject out = r.json;
    if (!r.ok || (out.contains(QStringLiteral("error")) && !out.value(QStringLiteral("ok")).toBool())) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), r.error.isEmpty() ? out.value(QStringLiteral("error")).toString() : r.error);
    } else {
        out.insert(QStringLiteral("ok"), true);
    }
    out.insert(QStringLiteral("device"), baseUrl);
    for (auto it = extra.begin(); it != extra.end(); ++it) {
        out.insert(it.key(), it.value());
    }
    writeJsonToObsData(out, resp);
}

QJsonObject deviceJson(const KandaoDevice &d)
{
    QJsonObject o;
    o.insert(QStringLiteral("name"), d.name);
    o.insert(QStringLiteral("baseUrl"), d.baseUrl);
    o.insert(QStringLiteral("cameras"), QJsonArray::fromStringList(d.cameras));
    o.insert(QStringLiteral("onvifUrl"), d.onvifUrl);
    return o;
}

void handleKandaoListDevices(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    if (a.value(QStringLiteral("scan")).toBool(true)) {
        KandaoAppApi::discover(std::clamp(a.value(QStringLiteral("timeoutMs")).toInt(2500), 500, 10000));
    }
    const QString console = KandaoAppApi::normalizeBaseUrl(consoleKandaoUrl());
    if (!console.isEmpty()) {
        KandaoDevice d;
        d.baseUrl = console;
        KandaoDirectory::instance().remember(d);
    }
    QJsonArray list;
    for (const KandaoDevice &d : KandaoDirectory::instance().devices()) {
        QJsonObject o = deviceJson(d);
        o.insert(QStringLiteral("usedByPtzConsole"), d.baseUrl == console);
        list.append(o);
    }
    QJsonObject out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("count"), list.size());
    out.insert(QStringLiteral("devices"), list);
    writeJsonToObsData(out, resp);
}

void handleKandaoAppStatus(obs_data_t *req, obs_data_t *resp, void *)
{
    QString base;
    if (!resolveKandao(requestJson(req), base, resp)) return;
    const KandaoHttpResult r = KandaoAppApi::get(base, QStringLiteral("/api/status"));
    KandaoDevice d;
    if (r.ok && KandaoDiscovery::parseStatus(r.json, d)) {
        d.baseUrl = base;
        KandaoDirectory::instance().remember(d);
    }
    writeKandaoResult(r, base, resp);
}

void handleKandaoGetControls(obs_data_t *req, obs_data_t *resp, void *)
{
    QString base;
    if (!resolveKandao(requestJson(req), base, resp)) return;
    writeKandaoResult(KandaoAppApi::get(base, QStringLiteral("/api/kandao/state"), 8000), base, resp);
}

void handleKandaoSetControls(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    const QJsonObject params = KandaoAppApi::pick(a, KandaoAppApi::controlKeys());
    if (params.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Indica al menos un control: %1.")
                                         .arg(KandaoAppApi::controlKeys().join(QStringLiteral(", ")))),
                           resp);
        return;
    }
    const KandaoHttpResult r = KandaoAppApi::post(base, QStringLiteral("/api/kandao/param"), params);
    // Each control answers "ok" or why not ("hidl_err:..."): ok only if all of them took.
    QJsonObject extra;
    const QJsonObject applied = r.json.value(QStringLiteral("applied")).toObject();
    QJsonArray failed;
    for (auto it = applied.begin(); it != applied.end(); ++it) {
        if (it.value().toString() != QLatin1String("ok")) {
            failed.append(it.key());
        }
    }
    extra.insert(QStringLiteral("failed"), failed);
    writeKandaoResult(r, base, resp, extra);
}

void handleKandaoInvokeHidl(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    const QString method = a.value(QStringLiteral("method")).toString().trimmed();
    if (method.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Falta 'method' (ver hidlMethods en kandao_get_controls).")), resp);
        return;
    }
    // args: a JSON array, as text (obs-websocket cannot carry arrays of plain values).
    QJsonArray args;
    const QJsonValue av = a.value(QStringLiteral("args"));
    if (av.isString() && !av.toString().trimmed().isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(av.toString().toUtf8());
        if (!doc.isArray()) {
            writeJsonToObsData(errorJson(QStringLiteral("'args' debe ser un arreglo JSON, por ejemplo \"[1]\".")), resp);
            return;
        }
        args = doc.array();
    } else if (av.isArray()) {
        args = av.toArray();
    }
    QJsonObject body;
    body.insert(QStringLiteral("method"), method);
    body.insert(QStringLiteral("args"), args);
    writeKandaoResult(KandaoAppApi::post(base, QStringLiteral("/api/kandao/invoke"), body), base, resp);
}

void handleKandaoSetConfig(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    QJsonObject body = KandaoAppApi::pick(a, KandaoAppApi::configKeys());
    if (body.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Indica al menos un ajuste: %1.")
                                         .arg(KandaoAppApi::configKeys().join(QStringLiteral(", ")))),
                           resp);
        return;
    }
    body.insert(QStringLiteral("apply"), a.value(QStringLiteral("apply")).toBool(true));
    writeKandaoResult(KandaoAppApi::post(base, QStringLiteral("/api/config"), body, 15000), base, resp);
}

void handleKandaoStreaming(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    const bool run = a.value(QStringLiteral("running")).toBool();
    const KandaoHttpResult r =
        KandaoAppApi::post(base, run ? QStringLiteral("/api/start") : QStringLiteral("/api/stop"), QJsonObject());
    QJsonObject extra;
    extra.insert(QStringLiteral("running"), run);
    writeKandaoResult(r, base, resp, extra);
}

void handleKandaoClock(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    if (a.value(QStringLiteral("sync")).toBool()) {
        const KandaoHttpResult s = KandaoAppApi::post(base, QStringLiteral("/api/clock/sync"), QJsonObject(), 10000);
        if (!s.ok) {
            writeKandaoResult(s, base, resp);
            return;
        }
    }
    const qint64 sent = QDateTime::currentMSecsSinceEpoch();
    const KandaoHttpResult r = KandaoAppApi::get(base, QStringLiteral("/api/clock?clientSendMs=%1").arg(sent));
    const qint64 recv = QDateTime::currentMSecsSinceEpoch();
    QJsonObject extra;
    extra.insert(QStringLiteral("localSendMs"), sent);
    extra.insert(QStringLiteral("localRecvMs"), recv);
    extra.insert(QStringLiteral("rttMs"), recv - sent);
    writeKandaoResult(r, base, resp, extra);
}

void handleKandaoEvents(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    const KandaoHttpResult r = KandaoAppApi::get(base, QStringLiteral("/api/kandao/events"));
    if (!r.ok) {
        writeKandaoResult(r, base, resp);
        return;
    }
    const double since = a.value(QStringLiteral("sinceEpochMs")).toDouble(0.0);
    QStringList types;
    for (const QString &t : a.value(QStringLiteral("types")).toString().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        types.append(t.trimmed().toUpper());
    }
    const int limit = std::clamp(a.value(QStringLiteral("limit")).toInt(50), 1, 500);
    QJsonArray all;
    double last = since;
    for (const QJsonValue v : r.json.value(QStringLiteral("events")).toArray()) {
        const QJsonObject ev = v.toObject();
        const double t = ev.value(QStringLiteral("epochMs")).toDouble();
        if (t <= since || (!types.isEmpty() && !types.contains(ev.value(QStringLiteral("type")).toString()))) {
            continue;
        }
        all.append(ev);
        last = std::max(last, t);
    }
    QJsonArray out;
    for (int i = std::max(0, static_cast<int>(all.size()) - limit); i < all.size(); ++i) {
        out.append(all[i]);
    }
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("device"), base);
    o.insert(QStringLiteral("count"), out.size());
    o.insert(QStringLiteral("events"), out);
    o.insert(QStringLiteral("lastEpochMs"), last);
    writeJsonToObsData(o, resp);
}

void handleKandaoEventsSubscribe(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    QJsonObject body;
    body.insert(QStringLiteral("callbacks"), a.value(QStringLiteral("callbacks")).toBool(true));
    body.insert(QStringLiteral("pollAudio"), a.value(QStringLiteral("pollAudio")).toBool(false));
    body.insert(QStringLiteral("intervalMs"), std::clamp(a.value(QStringLiteral("intervalMs")).toInt(500), 50, 10000));
    writeKandaoResult(KandaoAppApi::post(base, QStringLiteral("/api/kandao/events/subscribe"), body), base, resp);
}

void handleKandaoPresets(obs_data_t *req, obs_data_t *resp, void *)
{
    QString base;
    if (!resolveKandao(requestJson(req), base, resp)) return;
    writeKandaoResult(KandaoAppApi::get(base, QStringLiteral("/api/kandao/presets")), base, resp);
}

void handleKandaoPresetSave(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    QJsonObject body;
    body.insert(QStringLiteral("id"), a.value(QStringLiteral("id")).toString());
    body.insert(QStringLiteral("name"), a.value(QStringLiteral("name")).toString());
    body.insert(QStringLiteral("captureCurrent"), a.value(QStringLiteral("captureCurrent")).toBool(true));
    body.insert(QStringLiteral("params"),
                KandaoAppApi::pick(a.value(QStringLiteral("params")).toObject(), KandaoAppApi::controlKeys()));
    const KandaoHttpResult r = KandaoAppApi::post(base, QStringLiteral("/api/kandao/presets"), body);
    QJsonObject extra;
    extra.insert(QStringLiteral("preset"), r.json);
    writeKandaoResult(r, base, resp, extra);
}

void handleKandaoPresetApplyOrDelete(obs_data_t *req, obs_data_t *resp, bool apply)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    QString id = a.value(QStringLiteral("id")).toString().trimmed();
    const QString name = a.value(QStringLiteral("name")).toString().trimmed();
    if (id.isEmpty() && !name.isEmpty()) {
        const KandaoHttpResult list = KandaoAppApi::get(base, QStringLiteral("/api/kandao/presets"));
        for (const QJsonValue v : list.json.value(QStringLiteral("presets")).toArray()) {
            if (v.toObject().value(QStringLiteral("name")).toString().compare(name, Qt::CaseInsensitive) == 0) {
                id = v.toObject().value(QStringLiteral("id")).toString();
                break;
            }
        }
    }
    if (id.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Preset no encontrado: indica 'id' o 'name' (ver kandao_presets).")), resp);
        return;
    }
    QJsonObject body;
    body.insert(QStringLiteral("id"), id);
    const KandaoHttpResult r = KandaoAppApi::post(
        base, apply ? QStringLiteral("/api/kandao/presets/apply") : QStringLiteral("/api/kandao/presets/delete"), body);
    QJsonObject extra;
    extra.insert(QStringLiteral("id"), id);
    writeKandaoResult(r, base, resp, extra);
}

void handleKandaoPresetApply(obs_data_t *req, obs_data_t *resp, void *)
{
    handleKandaoPresetApplyOrDelete(req, resp, true);
}

void handleKandaoPresetDelete(obs_data_t *req, obs_data_t *resp, void *)
{
    handleKandaoPresetApplyOrDelete(req, resp, false);
}

void handleKandaoLogs(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    const KandaoHttpResult r = KandaoAppApi::get(base, QStringLiteral("/api/logs"));
    if (!r.ok) {
        writeKandaoResult(r, base, resp);
        return;
    }
    const QJsonArray logs = r.json.value(QStringLiteral("logs")).toArray();
    const int tail = std::clamp(a.value(QStringLiteral("tail")).toInt(100), 1, 2000);
    QJsonArray out;
    for (int i = std::max(0, static_cast<int>(logs.size()) - tail); i < logs.size(); ++i) {
        out.append(logs[i]);
    }
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("device"), base);
    o.insert(QStringLiteral("total"), logs.size());
    o.insert(QStringLiteral("logs"), out);
    writeJsonToObsData(o, resp);
}

void handleKandaoSnapshot(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    QString cam = a.value(QStringLiteral("camera")).toString().trimmed();
    if (cam.isEmpty()) {
        cam = QStringLiteral("0");
    }
    cam.remove(QRegularExpression(QStringLiteral("[^0-9A-Za-z_-]")));
    const KandaoHttpResult r = KandaoAppApi::get(base, QStringLiteral("/snapshot/%1.jpg").arg(cam), 8000);
    if (!r.ok) {
        writeKandaoResult(r, base, resp);
        return;
    }
    const QImage img = QImage::fromData(r.body, "JPEG");
    int w = 0, h = 0;
    const QByteArray jpg = encodeImageToJpeg(img, std::clamp(a.value(QStringLiteral("maxWidth")).toInt(1280), 160, 3840),
                                             a.value(QStringLiteral("quality")).toInt(82), w, h);
    if (jpg.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("La Kandao devolvio una imagen invalida.")), resp);
        return;
    }
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("device"), base);
    o.insert(QStringLiteral("camera"), cam);
    o.insert(QStringLiteral("sourceWidth"), img.width());
    o.insert(QStringLiteral("sourceHeight"), img.height());
    o.insert(QStringLiteral("width"), w);
    o.insert(QStringLiteral("height"), h);
    const QByteArray ntp = r.headers.value("x-capture-ntp-ms");
    if (!ntp.isEmpty()) {
        o.insert(QStringLiteral("captureNtpMs"), ntp.toDouble());
    }
    o.insert(QStringLiteral("mimeType"), QStringLiteral("image/jpeg"));
    const QString b64 = QString::fromLatin1(jpg.toBase64());
    o.insert(QStringLiteral("imageBase64"), b64);
    o.insert(QStringLiteral("dataUri"), QStringLiteral("data:image/jpeg;base64,") + b64);
    writeJsonToObsData(o, resp);
}

QJsonObject ensureObsOmniSource(const QString &sourceName, const QString &rtspUrl)
{
    QJsonObject res;
    if (sourceName.isEmpty() || rtspUrl.isEmpty()) {
        res.insert(QStringLiteral("createdOrUpdated"), false);
        return res;
    }

    auto applyFn = [&]() {
        obs_data_t *settings = obs_data_create();
        obs_data_set_string(settings, "device_name", sourceName.toUtf8().constData());
        obs_data_set_string(settings, "rtsp_uri", rtspUrl.toUtf8().constData());
        obs_data_set_string(settings, "rtsp_transport", "tcp");
        obs_data_set_string(settings, "latency_mode", "ultra");
        obs_data_set_bool(settings, "low_latency", true);
        obs_data_set_bool(settings, "enable_audio", true);
        obs_data_set_bool(settings, "auto_reconnect", true);

        obs_source_t *existing = obs_get_source_by_name(sourceName.toUtf8().constData());
        if (existing) {
            obs_source_update(existing, settings);
            res.insert(QStringLiteral("createdOrUpdated"), true);
            res.insert(QStringLiteral("action"), QStringLiteral("updated"));
            res.insert(QStringLiteral("sourceName"), sourceName);
            const char *uuid = obs_source_get_uuid(existing);
            if (uuid) res.insert(QStringLiteral("sourceUuid"), QString::fromUtf8(uuid));
            obs_source_release(existing);
        } else {
            obs_source_t *created = obs_source_create("network_device_source",
                                                      sourceName.toUtf8().constData(), settings, nullptr);
            if (created) {
                obs_source_t *sceneSrc = obs_frontend_get_current_scene();
                if (sceneSrc) {
                    obs_scene_t *scene = obs_scene_from_source(sceneSrc);
                    if (scene) {
                        obs_scene_add(scene, created);
                    }
                    obs_source_release(sceneSrc);
                }
                res.insert(QStringLiteral("createdOrUpdated"), true);
                res.insert(QStringLiteral("action"), QStringLiteral("created"));
                res.insert(QStringLiteral("sourceName"), sourceName);
                const char *uuid = obs_source_get_uuid(created);
                if (uuid) res.insert(QStringLiteral("sourceUuid"), QString::fromUtf8(uuid));
                obs_source_release(created);
            } else {
                res.insert(QStringLiteral("createdOrUpdated"), false);
                res.insert(QStringLiteral("error"), QStringLiteral("No se pudo crear la fuente network_device_source."));
            }
        }
        obs_data_release(settings);
    };

    if (g_ctx.dock) {
        QMetaObject::invokeMethod(g_ctx.dock, applyFn, Qt::BlockingQueuedConnection);
    } else {
        applyFn();
    }
    return res;
}

void handleKandaoOmniStatus(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    writeKandaoResult(KandaoAppApi::get(base, QStringLiteral("/api/omni/status"), 5000), base, resp);
}

void handleKandaoOmniStart(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;

    QJsonObject body;
    body.insert(QStringLiteral("streamMode"), std::clamp(a.value(QStringLiteral("streamMode")).toInt(1), 1, 4));
    const double brMbps = std::clamp(a.value(QStringLiteral("bitrateMbps")).toDouble(4.0), 1.0, 15.0);
    body.insert(QStringLiteral("bitrate"), static_cast<int>(brMbps * 1000000.0));
    body.insert(QStringLiteral("hostTimeForPts"), a.value(QStringLiteral("hostTimeForPts")).toBool(false));

    const KandaoHttpResult r = KandaoAppApi::post(base, QStringLiteral("/api/omni/start"), body, 12000);
    if (!r.ok || !r.json.value(QStringLiteral("ok")).toBool(false)) {
        writeKandaoResult(r, base, resp);
        return;
    }

    QJsonObject out = r.json;
    out.insert(QStringLiteral("device"), base);

    const bool createSrc = a.value(QStringLiteral("createObsSource")).toBool(true);
    const QString rtspUrl = out.value(QStringLiteral("rtspUrl")).toString().trimmed();
    if (createSrc && !rtspUrl.isEmpty()) {
        QString srcName = a.value(QStringLiteral("sourceName")).toString().trimmed();
        if (srcName.isEmpty()) {
            srcName = QStringLiteral("Kandao Omni 360");
        }
        out.insert(QStringLiteral("obsSource"), ensureObsOmniSource(srcName, rtspUrl));
    }
    writeJsonToObsData(out, resp);
}

void handleKandaoOmniStop(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;

    QJsonObject body;
    body.insert(QStringLiteral("resumeLocal"), a.value(QStringLiteral("resumeLocal")).toBool(true));
    writeKandaoResult(KandaoAppApi::post(base, QStringLiteral("/api/omni/stop"), body, 10000), base, resp);
}

void handleKandaoOmniCv(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString base;
    if (!resolveKandao(a, base, resp)) return;
    const QString cmd = a.value(QStringLiteral("command")).toString();
    if (cmd.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Falta 'command' para enviar a MeetingHost OSC.")), resp);
        return;
    }
    QJsonObject body;
    body.insert(QStringLiteral("command"), cmd);
    writeKandaoResult(KandaoAppApi::post(base, QStringLiteral("/api/omni/cv"), body, 8000), base, resp);
}

void handleHdxListDevices(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    const bool scan = a.value(QStringLiteral("scan")).toBool(true);
    const int timeoutMs = std::clamp(a.value(QStringLiteral("timeoutMs")).toInt(2000), 500, 10000);

    if (scan) {
        const QList<HdxDiscoveredDevice> found = HdxClient::discover(timeoutMs);
        for (const auto &d : found) {
            HdxDeviceProfile existing;
            if (!HdxOutputManager::instance().findDevice(d.baseUrl, existing)) {
                HdxDeviceProfile p;
                p.id = d.id;
                p.name = d.name;
                p.hdxUrl = d.baseUrl;
                HdxOutputManager::instance().upsertDevice(p);
            }
        }
    }
    writeJsonToObsData(HdxOutputManager::instance().statusJson(), resp);
}

void handleHdxOutputStatus(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QJsonObject out = HdxOutputManager::instance().statusJson();
    QString hdxUrl = a.value(QStringLiteral("hdxUrl")).toString().trimmed();
    QString secret = a.value(QStringLiteral("passwordOrToken")).toString().trimmed();
    const QString devQuery = a.value(QStringLiteral("device")).toString().trimmed();
    if (hdxUrl.isEmpty() && !devQuery.isEmpty()) {
        HdxDeviceProfile p;
        if (HdxOutputManager::instance().findDevice(devQuery, p)) {
            hdxUrl = p.hdxUrl;
            if (secret.isEmpty()) secret = p.passwordOrToken;
        }
    }
    if (!hdxUrl.isEmpty()) {
        const HdxRxInfo rx = HdxClient::fetchRxInfo(hdxUrl, secret, 5000);
        QJsonObject rxObj;
        rxObj.insert(QStringLiteral("ok"), rx.ok);
        rxObj.insert(QStringLiteral("enabled"), rx.enabled);
        rxObj.insert(QStringLiteral("receiverUp"), rx.receiverUp);
        rxObj.insert(QStringLiteral("srtLatencyMs"), rx.srtLatencyMs);
        rxObj.insert(QStringLiteral("dvi1SrtUrl"), rx.dvi1SrtUrl);
        rxObj.insert(QStringLiteral("dvi2SrtUrl"), rx.dvi2SrtUrl);
        rxObj.insert(QStringLiteral("dvi2Enabled"), rx.dvi2Enabled);
        rxObj.insert(QStringLiteral("dvi2Why"), rx.dvi2Why);
        if (!rx.error.isEmpty()) rxObj.insert(QStringLiteral("error"), rx.error);
        out.insert(QStringLiteral("hdxRx"), rxObj);
    }
    writeJsonToObsData(out, resp);
}

void handleHdxOutputStart(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    const QString chStr = a.value(QStringLiteral("channel")).toString(QStringLiteral("dvi1")).toLower();
    const HdxOutputChannel channel = (chStr == QLatin1String("dvi2") || chStr == QLatin1String("2"))
                                         ? HdxOutputChannel::Dvi2
                                         : HdxOutputChannel::Dvi1;

    const QString devQuery = a.value(QStringLiteral("device")).toString().trimmed();
    HdxDeviceProfile prof;
    const bool foundProf = HdxOutputManager::instance().findDevice(devQuery, prof);

    QString hdxUrl = a.value(QStringLiteral("hdxUrl")).toString(foundProf ? prof.hdxUrl : QString()).trimmed();
    QString secret = a.value(QStringLiteral("passwordOrToken")).toString(foundProf ? prof.passwordOrToken : QString()).trimmed();
    QString srtUrl = a.value(QStringLiteral("srtUrl")).toString().trimmed();
    int latencyMs = a.value(QStringLiteral("srtLatencyMs")).toInt(foundProf ? prof.srtLatencyMs : 80);

    if (!foundProf && (!hdxUrl.isEmpty() || !srtUrl.isEmpty())) {
        prof.hdxUrl = hdxUrl;
        prof.name = !devQuery.isEmpty() ? devQuery : (!hdxUrl.isEmpty() ? hdxUrl : QStringLiteral("PhoenixHDX"));
        prof.passwordOrToken = secret;
        prof.id = HdxOutputManager::instance().upsertDevice(prof);
    }

    if (srtUrl.isEmpty() && !hdxUrl.isEmpty()) {
        const HdxRxInfo rx = HdxClient::fetchRxInfo(hdxUrl, secret, 5000);
        if (!rx.ok) {
            writeJsonToObsData(errorJson(QStringLiteral("No se pudo leer /api/v1/rx: %1").arg(rx.error)), resp);
            return;
        }
        srtUrl = (channel == HdxOutputChannel::Dvi2) ? rx.dvi2SrtUrl : rx.dvi1SrtUrl;
        if (!a.contains(QStringLiteral("srtLatencyMs"))) {
            latencyMs = rx.srtLatencyMs;
        }
    }
    if (srtUrl.isEmpty() && foundProf) {
        srtUrl = (channel == HdxOutputChannel::Dvi2) ? prof.dvi2SrtUrl : prof.dvi1SrtUrl;
    }

    HdxOutputConfig cfg;
    cfg.srtUrl = srtUrl;
    cfg.bitrateKbps = a.value(QStringLiteral("bitrateKbps"))
                          .toInt(channel == HdxOutputChannel::Dvi2 ? (foundProf ? prof.dvi2BitrateKbps : 2000)
                                                                   : (foundProf ? prof.dvi1BitrateKbps : 4000));
    cfg.srtLatencyMs = latencyMs;
    cfg.enableAudio = a.value(QStringLiteral("enableAudio")).toBool(channel == HdxOutputChannel::Dvi1);
    cfg.sourceName = a.value(QStringLiteral("sourceName"))
                         .toString(channel == HdxOutputChannel::Dvi2 ? prof.dvi2SourceName : prof.dvi1SourceName)
                         .trimmed();

    const QString targetId = prof.id.isEmpty() ? QStringLiteral("hdx_default") : prof.id;
    QString err;
    bool ok = false;
    auto runStart = [&]() { ok = HdxOutputManager::instance().start(targetId, channel, cfg, &err); };
    if (g_ctx.dock) {
        QMetaObject::invokeMethod(g_ctx.dock, runStart, Qt::BlockingQueuedConnection);
    } else {
        runStart();
    }

    QJsonObject out = HdxOutputManager::instance().statusJson();
    out.insert(QStringLiteral("ok"), ok);
    out.insert(QStringLiteral("deviceId"), targetId);
    if (!ok) out.insert(QStringLiteral("error"), err);
    writeJsonToObsData(out, resp);
}

void handleHdxOutputStop(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    const QString devQuery = a.value(QStringLiteral("device")).toString().trimmed();
    const QString chStr = a.value(QStringLiteral("channel")).toString(QStringLiteral("all")).toLower();

    auto runStop = [&]() {
        if (devQuery.isEmpty() && chStr == QLatin1String("all")) {
            HdxOutputManager::instance().stopAll();
            return;
        }
        HdxDeviceProfile p;
        if (!HdxOutputManager::instance().findDevice(devQuery, p)) {
            if (chStr == QLatin1String("all")) HdxOutputManager::instance().stopAll();
            return;
        }
        if (chStr == QLatin1String("dvi1") || chStr == QLatin1String("1")) {
            HdxOutputManager::instance().stop(p.id, HdxOutputChannel::Dvi1);
        } else if (chStr == QLatin1String("dvi2") || chStr == QLatin1String("2")) {
            HdxOutputManager::instance().stop(p.id, HdxOutputChannel::Dvi2);
        } else {
            HdxOutputManager::instance().stopDevice(p.id);
        }
    };
    if (g_ctx.dock) {
        QMetaObject::invokeMethod(g_ctx.dock, runStop, Qt::BlockingQueuedConnection);
    } else {
        runStop();
    }
    writeJsonToObsData(HdxOutputManager::instance().statusJson(), resp);
}

void handleHdxProvisionObs(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    const QString devQuery = a.value(QStringLiteral("device")).toString().trimmed();
    HdxDeviceProfile prof;
    const bool found = !devQuery.isEmpty() && HdxOutputManager::instance().findDevice(devQuery, prof);

    const QString hdxUrl = a.value(QStringLiteral("hdxUrl")).toString(found ? prof.hdxUrl : QString()).trimmed();
    const QString secret = a.value(QStringLiteral("passwordOrToken")).toString(found ? prof.passwordOrToken : QString()).trimmed();
    const QString onvifUrl = a.value(QStringLiteral("onvifServiceUrl")).toString(found ? prof.onvifServiceUrl : QString()).trimmed();
    const QString name = a.value(QStringLiteral("name")).toString(found ? prof.name : QString()).trimmed();

    if (!found && hdxUrl.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Indica 'device' (equipo registrado) o 'hdxUrl' para aprovisionar el PhoenixHDX.")), resp);
        return;
    }

    if (!hdxUrl.isEmpty()) prof.hdxUrl = hdxUrl;
    if (!secret.isEmpty()) prof.passwordOrToken = secret;
    if (!onvifUrl.isEmpty()) prof.onvifServiceUrl = onvifUrl;
    if (!name.isEmpty()) {
        prof.name = name;
    } else if (prof.name.isEmpty()) {
        prof.name = !devQuery.isEmpty() ? devQuery : prof.hdxUrl;
    }
    const QString targetId = HdxOutputManager::instance().upsertDevice(prof);

    QJsonObject result;
    auto runProvision = [&]() { result = HdxOutputManager::instance().provisionInObs(targetId); };
    if (g_ctx.dock) {
        QMetaObject::invokeMethod(g_ctx.dock, runProvision, Qt::BlockingQueuedConnection);
    } else {
        runProvision();
    }
    writeJsonToObsData(result, resp);
}

void handleHdxRemoveDevice(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    const QString devQuery = a.value(QStringLiteral("device")).toString().trimmed();
    if (devQuery.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Falta 'device' (id, nombre o URL del PhoenixHDX a quitar).")), resp);
        return;
    }
    HdxDeviceProfile p;
    if (!HdxOutputManager::instance().findDevice(devQuery, p)) {
        writeJsonToObsData(errorJson(QStringLiteral("No se encontro el equipo PhoenixHDX '%1'.").arg(devQuery)), resp);
        return;
    }
    auto runRemove = [&]() { HdxOutputManager::instance().removeDevice(p.id); };
    if (g_ctx.dock) {
        QMetaObject::invokeMethod(g_ctx.dock, runRemove, Qt::BlockingQueuedConnection);
    } else {
        runRemove();
    }
    QJsonObject out = HdxOutputManager::instance().statusJson();
    out.insert(QStringLiteral("removedDeviceId"), p.id);
    out.insert(QStringLiteral("removedName"), p.name);
    writeJsonToObsData(out, resp);
}

void handleHdxAudioMatrixGet(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString hdxUrl = a.value(QStringLiteral("hdxUrl")).toString().trimmed();
    QString secret = a.value(QStringLiteral("passwordOrToken")).toString().trimmed();
    const QString devQuery = a.value(QStringLiteral("device")).toString().trimmed();
    if (hdxUrl.isEmpty() && !devQuery.isEmpty()) {
        HdxDeviceProfile p;
        if (HdxOutputManager::instance().findDevice(devQuery, p)) {
            hdxUrl = p.hdxUrl;
            if (secret.isEmpty()) secret = p.passwordOrToken;
        }
    }
    if (hdxUrl.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Indica 'device' o 'hdxUrl' para consultar la matriz de audio del PhoenixHDX.")), resp);
        return;
    }
    writeJsonToObsData(HdxClient::getAudioMatrix(hdxUrl, secret, 5000), resp);
}

void handleHdxAudioMatrixSet(obs_data_t *req, obs_data_t *resp, void *)
{
    const QJsonObject a = requestJson(req);
    QString hdxUrl = a.value(QStringLiteral("hdxUrl")).toString().trimmed();
    QString secret = a.value(QStringLiteral("passwordOrToken")).toString().trimmed();
    const QString devQuery = a.value(QStringLiteral("device")).toString().trimmed();
    if (hdxUrl.isEmpty() && !devQuery.isEmpty()) {
        HdxDeviceProfile p;
        if (HdxOutputManager::instance().findDevice(devQuery, p)) {
            hdxUrl = p.hdxUrl;
            if (secret.isEmpty()) secret = p.passwordOrToken;
        }
    }
    if (hdxUrl.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Indica 'device' o 'hdxUrl' para configurar la matriz de audio del PhoenixHDX.")), resp);
        return;
    }
    const QJsonObject body = a.value(QStringLiteral("body")).toObject();
    if (body.isEmpty()) {
        writeJsonToObsData(errorJson(QStringLiteral("Falta el objeto JSON 'body' con los cambios de la matriz o controles de audio.")), resp);
        return;
    }
    const bool usePatch = a.value(QStringLiteral("patch")).toBool(false);
    writeJsonToObsData(HdxClient::setAudioMatrix(hdxUrl, secret, body, usePatch, 5000), resp);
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
    const ParamSpec kDev{"device", "string", false, "Kandao a usar: su nombre (kandao_list_devices), IP o URL. Si se omite usa la de la consola PTZ o la unica conocida."};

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
        // 8. Kandao: control total de la app (cualquier Kandao de la red)
        {"kandao_list_devices",
         "Lista las Kandao Meeting Pro con la app Kandao MultiStreamer: las encontradas en la red (mDNS _kandao._tcp/_http._tcp confirmadas con /api/status) y la configurada en la consola PTZ. Los demas pedidos kandao_* aceptan 'device' con su nombre, IP o URL.",
         {{"scan", "boolean", false, "Buscar en la red antes de responder (defecto true)."},
          {"timeoutMs", "integer", false, "Tiempo de busqueda (defecto 2500).", 500, 10000}},
         "{ok, count, devices[{name, baseUrl, cameras[], onvifUrl, usedByPtzConsole}]}", handleKandaoListDevices, true},
        {"kandao_app_status",
         "Estado completo de la app en la Kandao: canales que transmite (id de camara, puerto RTSP, resolucion), camaras disponibles, configuracion de transmision, ONVIF, mDNS, reloj NTP.",
         {kDev}, "{ok, device, channels[], availableCameras[], config{}, onvifUrl, mdnsName, clock{}, ...}", handleKandaoAppStatus, true},
        {"kandao_get_controls",
         "Lee el estado de todos los controles de hardware de la Kandao (interfaz HIDL de Kandao): modo de trabajo, EV, FOV lock, mute, espejo, barra panoramica, rotacion, sensibilidad IA, HDMI, tecla Home, foco, datos CV, volumen del sistema, y la lista hidlMethods de metodos invocables.",
         {kDev}, "{ok, device, params{workMode, evValue, fovLock, muteState, mirrorState, panoramaState, rotationState, aiSensitivityState, hdmiModeEnableSwitch, hdmiResolution, homeKeyEnable, focus, modeValue, cvExternalMode, deviceState, cvData, cvDataText, ...}, systemAudio{}, hidlMethods[]}",
         handleKandaoGetControls, true},
        {"kandao_set_controls",
         "Cambia uno o varios controles de hardware de la Kandao (cada switch del panel de la app). Indica solo los que quieras cambiar. Cada control responde 'ok' o el error de la Kandao en 'applied'; 'failed' lista los que no tomaron.",
         {kDev,
          {"workMode", "integer", false, "Modo de trabajo de la Kandao (que arma su cerebro con las camaras): 0 bruto/reposo, 1 panoramico 360, 2 presentacion (una persona, la que habla), 3 seguimiento del orador, 4 cuadricula (varias personas). Numeracion tomada de la app; confirmar con la Kandao real.", 0, 4},
          {"evValue", "integer", false, "Compensacion de exposicion en medios pasos: -6..6 = -3..+3 EV (sube o baja el brillo de la imagen).", -6, 6},
          {"fovLock", "integer", false, "1 = bloquear el encuadre actual (la IA deja de mover/recortar la imagen; equivale al 'Screen Lock' del control remoto), 0 = libre.", 0, 1},
          {"muteState", "integer", false, "1 = silenciar los microfonos de la Kandao a nivel hardware (y su DOA), 0 = activos.", 0, 1},
          {"sysMicMute", "boolean", false, "Silenciar el microfono a nivel Android (lo que capta la app para el audio AAC del RTSP)."},
          {"volume", "integer", false, "Volumen del parlante de la Kandao (0..15).", 0, 15},
          {"mirrorState", "integer", false, "1 = imagen espejada horizontalmente (invierte izquierda/derecha; tambien invierte el sentido del paneo con el control remoto).", 0, 1},
          {"panoramaState", "integer", false, "1 = mostrar la barra panoramica 360 arriba de la imagen principal de la Kandao (salida propia de Kandao), 0 = ocultarla.", 0, 1},
          {"rotationState", "integer", false, "1 = rotar la imagen 180 grados (Kandao colgada del techo / invertida), 0 = normal.", 0, 1},
          {"aiSensitivityState", "integer", false, "Sensibilidad del seguimiento IA (rostro + voz): 0 baja (cambia poco de persona), 1 media, 2 alta (reacciona rapido).", 0, 5},
          {"focus", "integer", false, "Foco / zoom digital del recorte principal (valor crudo de la Kandao)."},
          {"modeValue", "integer", false, "Sub-valor del modo de trabajo (valor crudo HIDL; su significado depende del workMode)."},
          {"hdmiModeEnableSwitch", "integer", false, "1 = habilitar la salida HDMI (modo Pro: la Kandao funciona sola conectada a un monitor), 0 = deshabilitada.", 0, 1},
          {"hdmiResolution", "integer", false, "Resolucion de la salida HDMI (valor crudo de la Kandao)."},
          {"homeKeyEnable", "boolean", false, "Habilitar la tecla Home del control remoto / boton fisico (volver al launcher de Kandao)."},
          {"keyLed", "integer", false, "Estado/brillo de los LED de las teclas fisicas (0 apagados).", 0, 10},
          {"cvExternalMode", "integer", false, "Modo CV externo: 1 = la vision (deteccion de personas) la comanda un sistema externo por cvCommand en lugar de la IA interna, 0 = interna."},
          {"cvCommand", "string", false, "Comando de vision por computadora en texto UTF-8 que se envia tal cual al modulo CV de la Kandao (setKandaoHidlCvData)."}},
         "{ok, device, applied{control: 'ok' | 'hidl_err:...'}, failed[]}", handleKandaoSetControls, false},
        {"kandao_invoke_hidl",
         "Invoca cualquier metodo de la interfaz HIDL de la Kandao por nombre (acceso total para lo que no tenga control propio). Los metodos y sus firmas estan en hidlMethods de kandao_get_controls.",
         {kDev, {"method", "string", true, "Nombre del metodo HIDL, por ejemplo getKandaoHidlDeviceState."},
          {"args", "string", false, "Argumentos como arreglo JSON en texto, por ejemplo \"[1]\" o \"[]\" (defecto sin argumentos)."}},
         "{ok, device, method, result}", handleKandaoInvokeHidl, false},
        {"kandao_set_config",
         "Cambia la configuracion de transmision de la app (lo de la pestana Configuracion de su web) y por defecto reinicia la transmision para aplicarla. Indica solo lo que cambia; los valores actuales estan en kandao_app_status.config.",
         {kDev,
          {"apply", "boolean", false, "Reiniciar la transmision con la configuracion nueva (defecto true)."},
          {"cameras", "string", false, "Camaras a transmitir, separadas por coma: '0' imagen principal de la Kandao (la que arma su IA), '2' y '3' cada lente fisheye en crudo. Ej. '0,2,3'."},
          {"basePort", "integer", false, "Puerto RTSP de la primera camara; las demas usan los siguientes.", 1024, 65535},
          {"resolution", "string", false, "Resolucion de cada canal, 'ANCHOxALTO' (ej. '1920x1080')."},
          {"strategy", "string", false, "Como abrir varias camaras: 'logical' (una camara logica de Android que entrega todas sincronizadas) o 'separate' (cada camara abierta por separado).", nan, nan, {"logical", "separate"}},
          {"format", "string", false, "Codificacion de video: H.264 (RTSP, liviano) o MJPEG (mas ancho de banda, sin retardo de codificador).", nan, nan, {"h264", "mjpeg"}},
          {"bitrateMbps", "number", false, "Bitrate de video por canal en Mbps."},
          {"fps", "integer", false, "Cuadros por segundo.", 1, 60},
          {"webPort", "integer", false, "Puerto de la web/API de la app (defecto 8088).", 1024, 65535},
          {"rtspPort", "integer", false, "Puerto RTSP comun.", 1024, 65535},
          {"onvifEnabled", "boolean", false, "Publicar la Kandao como camara ONVIF (WS-Discovery)."},
          {"serviceName", "string", false, "Nombre con que se anuncia por mDNS (lo que muestra kandao_list_devices)."},
          {"h264Profile", "string", false, "Perfil H.264: baseline (sin cuadros B, menor retardo, maxima compatibilidad), main o high (mejor calidad por bit).", nan, nan, {"baseline", "main", "high"}},
          {"bitrateMode", "string", false, "Bitrate constante (cbr: estable para la red) o variable (vbr: mejor calidad en escenas quietas).", nan, nan, {"cbr", "vbr"}},
          {"iFrameIntervalSec", "number", false, "Segundos entre cuadros clave (menos = se engancha mas rapido, mas bitrate)."},
          {"lowLatencyMode", "boolean", false, "Modo de baja latencia del codificador."},
          {"rtspQueueSize", "integer", false, "Cuadros en cola por cliente RTSP (menos = menos retardo, mas cortes)."},
          {"disableStabilization", "boolean", false, "Desactivar la estabilizacion de imagen de Android (agrega retardo y recorta)."},
          {"lockFpsRange", "boolean", false, "Fijar el rango de FPS del sensor (evita que baje en poca luz)."},
          {"audioEnabled", "boolean", false, "Agregar la pista de audio AAC a los RTSP."},
          {"audioSampleRate", "integer", false, "Frecuencia de muestreo del audio (ej. 48000)."},
          {"audioChannels", "integer", false, "Canales de audio (1 o 2).", 1, 2},
          {"audioBitrateKbps", "integer", false, "Bitrate del audio en kbps."},
          {"ntpEnabled", "boolean", false, "Sincronizar el reloj de la Kandao por SNTP (base de los tiempos de captura)."},
          {"ntpServer", "string", false, "Servidor NTP (defecto pool.ntp.org; mejor el de la red local)."},
          {"ntpSyncIntervalSec", "integer", false, "Cada cuanto resincronizar el reloj."},
          {"rtcpSrEnabled", "boolean", false, "Enviar RTCP Sender Reports con la hora NTP de captura (permite medir el retardo del video)."}},
         "{ok, device, config{}}", handleKandaoSetConfig, false},
        {"kandao_streaming",
         "Arranca o detiene la transmision RTSP de la app en la Kandao.",
         {kDev, {"running", "boolean", true, "true arranca, false detiene."}}, "{ok, device, running}", handleKandaoStreaming, false},
        {"kandao_clock",
         "Reloj de la Kandao: su hora NTP, desfase y ultimo sincronismo; con sync=true fuerza una sincronizacion NTP antes. Incluye el tiempo de ida y vuelta medido desde OBS.",
         {kDev, {"sync", "boolean", false, "Forzar una sincronizacion NTP antes de leer (defecto false)."}},
         "{ok, device, ntpServer, offsetMs, synced, lastSyncWallMs, localSendMs, localRecvMs, rttMs, ...}", handleKandaoClock, false},
        {"kandao_events",
         "Eventos de la Kandao (historial de la app): AUDIO_DOA (direccion de voz), PARAM_SET, HIDL_INVOKE, PRESET_SAVED/APPLIED/DELETED, SYSTEM y los callbacks HIDL. Para seguirlos, llama de nuevo con sinceEpochMs = lastEpochMs.",
         {kDev, {"sinceEpochMs", "number", false, "Solo eventos posteriores a este instante (epochMs del evento)."},
          {"types", "string", false, "Tipos a incluir separados por coma, por ejemplo 'AUDIO_DOA,PARAM_SET'."},
          {"limit", "integer", false, "Maximo de eventos (los mas recientes, defecto 50).", 1, 500}},
         "{ok, device, count, events[{ts, epochMs, type, data}], lastEpochMs}", handleKandaoEvents, true},
        {"kandao_events_subscribe",
         "Configura que eventos genera la Kandao: suscripcion a los callbacks HIDL y sondeo periodico del angulo de voz (AUDIO_DOA).",
         {kDev, {"callbacks", "boolean", false, "Suscribirse a los callbacks HIDL de la Kandao (defecto true)."},
          {"pollAudio", "boolean", false, "Leer el DOA periodicamente y emitir AUDIO_DOA (defecto false)."},
          {"intervalMs", "integer", false, "Periodo del sondeo de audio (defecto 500).", 50, 10000}},
         "{ok, device, ...}", handleKandaoEventsSubscribe, false},
        {"kandao_presets",
         "Lista los presets guardados en la Kandao (combinaciones de controles: modo, EV, FOV lock, espejo, panoramica, rotacion, sensibilidad IA, foco, volumen, comando CV).",
         {kDev}, "{ok, device, presets[{id, name, params{}}]}", handleKandaoPresets, true},
        {"kandao_preset_save",
         "Guarda un preset en la Kandao. Con captureCurrent=true (defecto) toma los controles actuales; 'params' los reemplaza o agrega.",
         {kDev, {"name", "string", true, "Nombre del preset."},
          {"id", "string", false, "Id a sobrescribir (si se omite se crea uno nuevo)."},
          {"captureCurrent", "boolean", false, "Guardar los controles actuales de la Kandao (defecto true)."},
          {"params", "object", false, "Controles a guardar, con los mismos nombres que kandao_set_controls."}},
         "{ok, device, preset{id, name, params}}", handleKandaoPresetSave, false},
        {"kandao_preset_apply", "Aplica un preset guardado en la Kandao (por id o nombre).",
         {kDev, {"id", "string", false, "Id del preset."}, {"name", "string", false, "Nombre del preset (si no se da el id)."}},
         "{ok, device, id, preset, applied{}}", handleKandaoPresetApply, false},
        {"kandao_preset_delete", "Borra un preset guardado en la Kandao (por id o nombre).",
         {kDev, {"id", "string", false, "Id del preset."}, {"name", "string", false, "Nombre del preset (si no se da el id)."}},
         "{ok, device, id}", handleKandaoPresetDelete, false},
        {"kandao_logs", "Ultimas lineas del registro de la app en la Kandao (para diagnosticar camaras, codificador, red, HIDL).",
         {kDev, {"tail", "integer", false, "Cantidad de lineas (defecto 100).", 1, 2000}}, "{ok, device, total, logs[]}",
         handleKandaoLogs, true},
        {"kandao_snapshot",
         "Captura JPEG de una camara de la Kandao directo de la app (sin OBS): '0' la imagen principal, '2' y '3' cada lente fisheye en crudo. Incluye la hora NTP de captura.",
         {kDev, {"camera", "string", false, "Id de camara (defecto '0'; ver kandao_app_status.channels)."},
          {"maxWidth", "integer", false, "Ancho maximo del JPEG (defecto 1280).", 160, 3840}, quality},
         "{ok, device, camera, sourceWidth, sourceHeight, width, height, captureNtpMs, mimeType, imageBase64, dataUri}",
         handleKandaoSnapshot, true},
        {"kandao_omni_status",
         "Consulta el estado del Modo Omni (servidor RTSP 360 nativo de MeetingHost via API OSC :8080): si esta disponible, activo y su URL RTSP.",
         {kDev}, "{ok, device, oscAvailable, active, streamMode, bitrate, hostTimeForPts, rtspUrl}",
         handleKandaoOmniStatus, true},
        {"kandao_omni_start",
         "Activa el Modo Omni en la Kandao (cosido 360 por hardware MediaTek en MeetingHost con hostTimeForPts=false, ideal para PCs OBS con poca CPU) y opcionalmente crea/actualiza la fuente RTSP en OBS Studio.",
         {kDev,
          {"streamMode", "integer", false, "Modo de stream Omni (1 panoramica 360, 2 presentacion, 3 seguimiento orador; defecto 1).", 1, 4},
          {"bitrateMbps", "number", false, "Bitrate RTSP en Mbps (defecto 4).", 1.0, 15.0},
          {"hostTimeForPts", "boolean", false, "false usa el reloj interno de la camara para entrega inmediata sin servidor Omni externo (defecto false)."},
          {"createObsSource", "boolean", false, "Crear o actualizar automaticamente una fuente 'Dispositivo de red' en la escena actual de OBS apuntando al RTSP Omni (defecto true)."},
          {"sourceName", "string", false, "Nombre de la fuente OBS a crear/actualizar (defecto 'Kandao Omni 360')."}},
         "{ok, device, active, sessionId, rtspUrl, obsSource{createdOrUpdated, action, sourceName, sourceUuid}}",
         handleKandaoOmniStart, false},
        {"kandao_omni_stop",
         "Detiene el Modo Omni (MeetingHost RTSP) y opcionalmente vuelve a levantar el streaming multi-camara propio de Kandao MultiStreamer.",
         {kDev, {"resumeLocal", "boolean", false, "Volver a iniciar los 3 canales locales de Kandao MultiStreamer al salir de Omni (defecto true)."}},
         "{ok, device, active}", handleKandaoOmniStop, false},
        {"kandao_omni_cv",
         "Envia un comando CV en texto UTF-8 a traves de la API OSC (:8080) de MeetingHost (util cuando HIDL directo esta bloqueado por SELinux).",
         {kDev, {"command", "string", true, "Comando CV UTF-8 para camera.execCvCommand."}},
         "{ok, device, raw}", handleKandaoOmniCv, false},
        // 9. Salidas PhoenixHDX (Multi-HDX · DVI 1 / DVI 2 por SRT)
        {"hdx_list_devices",
         "Descubre equipos PhoenixHDX en la red por mDNS (_hdx._tcp / _hdxtp._tcp) y lista todos los equipos registrados junto con el estado de sus salidas DVI 1 y DVI 2.",
         {{"scan", "boolean", false, "Escanear la red por mDNS antes de responder (defecto true)."},
          {"timeoutMs", "integer", false, "Tiempo de escaneo mDNS en ms (defecto 2000).", 500, 10000}},
         "{ok, deviceCount, activeOutputs, devices[{id, name, hdxUrl, dvi1{}, dvi2{}}]}",
         handleHdxListDevices, true},
        {"hdx_output_status",
         "Estado de todas las salidas SRT hacia los equipos PhoenixHDX registrados (DVI 1 y DVI 2). Si se pasa 'device' o 'hdxUrl', consulta /api/v1/rx del equipo.",
         {{"device", "string", false, "Nombre, id o URL de un PhoenixHDX registrado (opcional)."},
          {"hdxUrl", "string", false, "IP o URL del equipo PhoenixHDX (opcional)."},
          {"passwordOrToken", "string", false, "Clave admin o token Bearer del PhoenixHDX (opcional)."}},
         "{ok, deviceCount, activeOutputs, devices[], hdxRx?{...}}",
         handleHdxOutputStatus, true},
        {"hdx_output_start",
         "Inicia una salida SRT desde OBS hacia DVI 1 (DaVinci #2, hasta 1080p+AAC) o DVI 2 (DM642 #1, 720p Baseline 0 B-frames 1-ref) de cualquiera de los equipos PhoenixHDX. Soporta multiples HDX y salidas simultaneas.",
         {{"device", "string", false, "Nombre, id o URL del PhoenixHDX destino (ver hdx_list_devices)."},
          {"channel", "string", false, "Salida destino: 'dvi1' o 'dvi2' (defecto 'dvi1').", nan, nan, {"dvi1", "dvi2"}},
          {"hdxUrl", "string", false, "IP o URL del PhoenixHDX para consultar /api/v1/rx."},
          {"passwordOrToken", "string", false, "Clave admin o token Bearer del PhoenixHDX."},
          {"srtUrl", "string", false, "URL SRT explicita (si se omite se obtiene de /api/v1/rx o la guardada)."},
          {"sourceName", "string", false, "Escena o fuente especifica de OBS a enviar (vacio = Program)."},
          {"bitrateKbps", "integer", false, "Bitrate de video en kbps.", 500, 15000},
          {"srtLatencyMs", "integer", false, "Latencia SRT en ms (defecto 80).", 20, 1000},
          {"enableAudio", "boolean", false, "Enviar audio AAC (solo DVI 1, defecto true)."}},
         "{ok, deviceId, deviceCount, activeOutputs, devices[], error?}", handleHdxOutputStart, false},
        {"hdx_output_stop",
         "Detiene una o todas las salidas SRT hacia uno o todos los PhoenixHDX.",
         {{"device", "string", false, "Nombre, id o URL del PhoenixHDX (vacio con channel='all' detiene todos)."},
          {"channel", "string", false, "Salida a detener: 'dvi1', 'dvi2' o 'all' (defecto 'all').", nan, nan, {"dvi1", "dvi2", "all"}}},
         "{ok, deviceCount, activeOutputs, devices[]}", handleHdxOutputStop, false},
        {"hdx_provision_obs",
         "Aprovisiona en un solo paso un equipo PhoenixHDX en OBS: crea/actualiza la camara EagleEye ONVIF (con audio en el mezclador), la capturadora DVI-In (/api/v1/av/pc), el canal dedicado de microfonos HDX (/api/v1/av/audio en el mezclador) y refresca las URLs SRT de DVI 1 y DVI 2.",
         {{"device", "string", false, "Nombre, id o URL de un PhoenixHDX ya registrado (opcional si se pasa hdxUrl)."},
          {"hdxUrl", "string", false, "IP o URL del PhoenixHDX (ej. http://192.168.1.50:8080)."},
          {"name", "string", false, "Nombre amigable para el equipo y sus fuentes en OBS (opcional)."},
          {"passwordOrToken", "string", false, "Clave admin o token Bearer del PhoenixHDX (opcional)."},
          {"onvifServiceUrl", "string", false, "URL ONVIF explicita de la EagleEye (si se omite se deduce de /api/v1/av/camera o puerto 8080/onvif/device_service)."}},
         "{ok, deviceId, createdSources[], cameraSource, pcSource, audioSource, dvi1SrtUrl, dvi2SrtUrl, audioMatrix{}}",
         handleHdxProvisionObs, false},
        {"hdx_remove_device",
         "Quita un equipo PhoenixHDX registrado: detiene sus salidas SRT (DVI 1 / DVI 2) y elimina de todas las escenas y del mezclador de audio de OBS las fuentes aprovisionadas para ese equipo.",
         {{"device", "string", true, "Nombre, id o URL del PhoenixHDX a quitar."}},
         "{ok, removedDeviceId, removedName, deviceCount, activeOutputs, devices[]}",
         handleHdxRemoveDevice, false},
        {"hdx_audio_matrix_get",
         "Lee la matriz de mezcla de audio por hardware del PhoenixHDX (GET /api/v1/audio/matrix): ganancias de entradas/microfonos, ruteos de salida, mutes y niveles.",
         {{"device", "string", false, "Nombre, id o URL de un PhoenixHDX registrado."},
          {"hdxUrl", "string", false, "IP o URL del PhoenixHDX (alternativa a 'device')."},
          {"passwordOrToken", "string", false, "Clave admin o token Bearer del PhoenixHDX (opcional)."}},
         "{ok, matrix{...}, error?}", handleHdxAudioMatrixGet, true},
        {"hdx_audio_matrix_set",
         "Configura la matriz de audio por hardware del PhoenixHDX (PUT /api/v1/audio/matrix) o parametros rapidos de audio/microfono (PATCH /api/v1/audio con patch=true).",
         {{"device", "string", false, "Nombre, id o URL de un PhoenixHDX registrado."},
          {"hdxUrl", "string", false, "IP o URL del PhoenixHDX (alternativa a 'device')."},
          {"passwordOrToken", "string", false, "Clave admin o token Bearer del PhoenixHDX (opcional)."},
          {"body", "object", true, "Objeto JSON a enviar al endpoint de audio/matriz del PhoenixHDX."},
          {"patch", "boolean", false, "false usa PUT /api/v1/audio/matrix (defecto); true usa PATCH /api/v1/audio."}},
         "{ok, matrix{...}, error?}", handleHdxAudioMatrixSet, false},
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

void ObsWebSocketBridge::emitKandaoAppEvent(const QJsonObject &ev)
{
    if (!m_vendor) return;
    obs_data_t *data = obs_data_create_from_json(QJsonDocument(ev).toJson(QJsonDocument::Compact).constData());
    if (!data) return;
    obs_websocket_vendor_emit_event(m_vendor, "kandao_app_event", data);
    obs_data_release(data);
}

} // namespace netdev
