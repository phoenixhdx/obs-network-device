#pragma once

#include <QImage>
#include <QPointer>
#include <QString>

namespace netdev {

class PtzDockWidget;
class ReferenceDockWidget;
struct KandaoAudioEvent;

/**
 * Registra el vendor oficial "obs-network-device" dentro de obs-websocket v5.
 * Expone requests autodescriptivos para LLMs/agentes (describe_capabilities),
 * capturas de imagen Base64 JPEG (capture_snapshot, capture_panorama),
 * control PTZ ONVIF, presets visuales, estado/control de Kandao 360° + Audio DOA y la
 * camara de referencia con el seguimiento de rostros (refcam_*, face_track_*).
 */
class ObsWebSocketBridge {
public:
    static ObsWebSocketBridge &instance();

    void initialize(const QString &storageBaseDir, PtzDockWidget *dock);
    void setDock(PtzDockWidget *dock);
    void setReferenceDock(ReferenceDockWidget *dock);
    void shutdown();

    void emitKandaoAudioEvent(const KandaoAudioEvent &ev);
    bool isRegistered() const { return m_vendor != nullptr; }

private:
    ObsWebSocketBridge() = default;

    void *m_vendor = nullptr;
    QString m_storageBaseDir;
    QPointer<PtzDockWidget> m_dock;
};

} // namespace netdev
