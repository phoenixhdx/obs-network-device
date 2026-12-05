#include "core/obs-websocket-bridge.hpp"

#include "core/device-registry.hpp"
#include "core/kandao-client.hpp"
#include "core/obs-frame-capture.hpp"
#include "core/obs-websocket-api.h"
#include "core/panorama-store.hpp"
#include "onvif/onvif-client.hpp"
#include "ui/ptz-dock.hpp"

#include <obs.h>

#include <QBuffer>
#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>

#include <algorithm>
#include <chrono>
#include <future>
#include <memory>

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
};

BridgeContext g_ctx;

// ---------------------------------------------------------------------------
// 1. describe_capabilities: manual autodescriptivo pensado para LLMs/agentes
// ---------------------------------------------------------------------------
void handleDescribeCapabilities(obs_data_t *, obs_data_t *resp, void *)
{
    QJsonObject root;
    root.insert(QStringLiteral("ok"), true);
    root.insert(QStringLiteral("vendor"), QString::fromLatin1(kVendorName));
    root.insert(QStringLiteral("version"), QStringLiteral("1.1.0"));
    root.insert(QStringLiteral("objectOverview"),
                QStringLiteral("obs-network-device es un plugin de OBS Studio que gestiona camaras IP ONVIF "
                               "con control PTZ (Pan, Tilt, Zoom), mapas panoramicos, presets visuales y "
                               "asistencia de apuntado por audio 360 grados (Kandao Meeting Pro Dual-Fisheye + DOA). "
                               "Este vendor de obs-websocket permite a un LLM o agente externo inspeccionar "
                               "las camaras disponibles, tomar capturas JPEG en Base64 para ver la escena en vivo "
                               "y el panorama completo de la sala, mover camaras PTZ, activar presets guardados "
                               "y consultar o configurar el asistente de audio de la Kandao."));

    QJsonArray workflow;
    workflow.append(QStringLiteral("1) Llama a 'list_cameras' para conocer las camaras ONVIF/PTZ activas y sus sourceUuid/sourceName."));
    workflow.append(QStringLiteral("2) Llama a 'capture_snapshot' (o 'capture_panorama') para recibir una imagen JPEG Base64 (dataUri) y ver la escena."));
    workflow.append(QStringLiteral("3) Usa 'ptz_list_presets' + 'ptz_goto_preset' para ir a encuadres guardados, o 'ptz_move_absolute' con pan [-1..1], tilt [-1..1], zoom [0..1]."));
    workflow.append(QStringLiteral("4) Llama de nuevo a 'capture_snapshot' despues de mover la camara para confirmar visualmente el encuadre."));
    workflow.append(QStringLiteral("5) Consulta 'kandao_get_status' para leer el angulo DOA de voz (0..360) y las zonas configuradas."));
    root.insert(QStringLiteral("recommendedWorkflowForLLM"), workflow);

    QJsonArray reqs;
    auto addReq = [&](const char *name, const char *desc, const QJsonObject &params, const char *returns) {
        QJsonObject r;
        r.insert(QStringLiteral("requestType"), QString::fromLatin1(name));
        r.insert(QStringLiteral("description"), QString::fromLatin1(desc));
        r.insert(QStringLiteral("parameters"), params);
        r.insert(QStringLiteral("returns"), QString::fromLatin1(returns));
        reqs.append(r);
    };

    addReq("describe_capabilities",
           "Devuelve esta documentacion completa del plugin, el proposito del sistema y la especificacion de cada comando para que un LLM sepa operarlo.",
           QJsonObject{},
           "{ok, vendor, objectOverview, recommendedWorkflowForLLM, requests[]}");

    addReq("list_cameras",
           "Lista todas las camaras de red ONVIF/PTZ registradas actualmente en OBS Studio junto con su estado y presets visuales guardados.",
           QJsonObject{},
           "{ok, count, cameras[{sourceUuid, sourceName, host, ptzUrl, profileToken, presets[]}]}");

    {
        QJsonObject p;
        p.insert(QStringLiteral("sourceName"), QStringLiteral("string (opcional) - Nombre de la fuente en OBS. Si se omite usa la primera camara registrada."));
        p.insert(QStringLiteral("sourceUuid"), QStringLiteral("string (opcional) - UUID de la fuente en OBS."));
        p.insert(QStringLiteral("maxWidth"), QStringLiteral("int (opcional, defecto 1024, rango 160..1920) - Ancho maximo del JPEG para reducir tokens de vision."));
        p.insert(QStringLiteral("quality"), QStringLiteral("int (opcional, defecto 82, rango 30..95) - Calidad JPEG."));
        addReq("capture_snapshot",
               "Captura un frame en vivo de la fuente/camara en OBS y lo devuelve codificado en JPEG Base64 (y dataUri) listo para analisis visual por un LLM.",
               p,
               "{ok, sourceName, sourceUuid, width, height, mimeType, imageBase64, dataUri}");
    }

    {
        QJsonObject p;
        p.insert(QStringLiteral("maxWidth"), QStringLiteral("int (opcional, defecto 1280) - Ancho maximo del panorama JPEG."));
        p.insert(QStringLiteral("quality"), QStringLiteral("int (opcional, defecto 82) - Calidad JPEG."));
        addReq("capture_panorama",
               "Devuelve una captura JPEG Base64 del mapa panoramico actual (la franja 360 en vivo de la Kandao si esta activa, o el panorama PTZ guardado).",
               p,
               "{ok, isKandaoLive, width, height, mimeType, imageBase64, dataUri, meta{panMin,panMax,tiltMin,tiltMax}}");
    }

    {
        QJsonObject p;
        p.insert(QStringLiteral("sourceUuid"), QStringLiteral("string (opcional) - Camara objetivo."));
        p.insert(QStringLiteral("sourceName"), QStringLiteral("string (opcional) - Nombre de camara objetivo."));
        p.insert(QStringLiteral("pan"), QStringLiteral("double (requerido, -1.0 a +1.0) - Paneo horizontal (-1 izquierda, 0 centro, +1 derecha)."));
        p.insert(QStringLiteral("tilt"), QStringLiteral("double (requerido, -1.0 a +1.0) - Inclinacion vertical (-1 abajo, 0 centro, +1 arriba)."));
        p.insert(QStringLiteral("zoom"), QStringLiteral("double (opcional, 0.0 a 1.0) - Nivel de zoom optico (0 gran angular, 1 zoom maximo)."));
        addReq("ptz_move_absolute",
               "Mueve la camara PTZ ONVIF a coordenadas absolutas de Pan, Tilt y opcionalmente Zoom.",
               p,
               "{ok, sourceName, pan, tilt, zoom}");
    }

    {
        QJsonObject p;
        p.insert(QStringLiteral("sourceUuid"), QStringLiteral("string (opcional)"));
        p.insert(QStringLiteral("sourceName"), QStringLiteral("string (opcional)"));
        addReq("ptz_home",
               "Envia la camara PTZ a su posicion Home configurada.",
               p,
               "{ok, sourceName}");
    }

    {
        QJsonObject p;
        p.insert(QStringLiteral("sourceUuid"), QStringLiteral("string (opcional)"));
        p.insert(QStringLiteral("sourceName"), QStringLiteral("string (opcional)"));
        addReq("ptz_stop",
               "Detiene inmediatamente cualquier movimiento continuo de la camara PTZ.",
               p,
               "{ok, sourceName}");
    }

    {
        QJsonObject p;
        p.insert(QStringLiteral("sourceUuid"), QStringLiteral("string (opcional)"));
        p.insert(QStringLiteral("sourceName"), QStringLiteral("string (opcional)"));
        addReq("ptz_list_presets",
               "Lista los presets visuales guardados (id, nombre, pan, tilt, zoom) para la camara.",
               p,
               "{ok, sourceName, presets[{id, name, pan, tilt, zoom}]}");
    }

    {
        QJsonObject p;
        p.insert(QStringLiteral("sourceUuid"), QStringLiteral("string (opcional)"));
        p.insert(QStringLiteral("sourceName"), QStringLiteral("string (opcional)"));
        p.insert(QStringLiteral("presetId"), QStringLiteral("string (opcional) - ID del preset visual a invocar."));
        p.insert(QStringLiteral("presetName"), QStringLiteral("string (opcional) - Nombre del preset (busqueda sin distinguir mayusculas)."));
        addReq("ptz_goto_preset",
               "Mueve la camara PTZ al preset visual guardado indicado por presetId o presetName.",
               p,
               "{ok, sourceName, presetId, presetName, pan, tilt, zoom}");
    }

    addReq("kandao_get_status",
           "Devuelve el estado del modulo Kandao 360 Live: URL, modo de asistencia de audio (manual/assisted/auto), calibracion fisheye y zonas angulares configuradas.",
           QJsonObject{},
           "{ok, liveRunning, baseUrl, assistMode, holdMs, cooldownMs, zones[]}");

    {
        QJsonObject p;
        p.insert(QStringLiteral("mode"), QStringLiteral("string (requerido): 'manual', 'assisted' o 'auto'."));
        addReq("kandao_set_assist_mode",
               "Cambia el modo de asistencia de apuntado por audio DOA de la Kandao (manual, asistido por operador o automatico).",
               p,
               "{ok, assistMode}");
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

    obs_websocket_vendor_register_request(m_vendor, "describe_capabilities", handleDescribeCapabilities, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "list_cameras", handleListCameras, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "capture_snapshot", handleCaptureSnapshot, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "capture_panorama", handleCapturePanorama, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "ptz_move_absolute", handlePtzMoveAbsolute, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "ptz_home", handlePtzHome, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "ptz_stop", handlePtzStop, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "ptz_list_presets", handlePtzListPresets, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "ptz_goto_preset", handlePtzGotoPreset, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "kandao_get_status", handleKandaoGetStatus, nullptr);
    obs_websocket_vendor_register_request(m_vendor, "kandao_set_assist_mode", handleKandaoSetAssistMode, nullptr);

    blog(LOG_INFO, "[obs-network-device] Vendor '%s' registrado en obs-websocket (11 requests disponibles para LLM/MCP).",
         kVendorName);
}

void ObsWebSocketBridge::setDock(PtzDockWidget *dock)
{
    m_dock = dock;
    g_ctx.dock = dock;
}

void ObsWebSocketBridge::shutdown()
{
    g_ctx.dock = nullptr;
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
