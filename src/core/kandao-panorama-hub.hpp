#pragma once

#include "core/fisheye-stitcher.hpp"

#include <QImage>
#include <QObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>

namespace netdev {

struct KandaoStreamConfig {
    QString baseUrl;
    QString rtspLeft;
    QString rtspRight;
    FisheyeCalibration calibration;
    uint64_t revision = 0;
};

/**
 * Comparte la panoramica 360 cosida de la Kandao entre la consola PTZ (que tiene el
 * KandaoClient) y las fuentes "Kandao 360° (panoramica)" de OBS, sin libobs.
 *
 * - publish(): la consola entrega cada panoramica nueva; se llama a los suscriptores
 *   (en el hilo de quien publica) y se guarda la ultima.
 * - addDemand()/removeDemand(): una fuente visible (en escena, en la vista previa o usada
 *   como camara de referencia) pide que la Kandao este en vivo. demandChanged se emite en
 *   el hilo principal, asi la consola enciende o apaga el vivo aunque su casilla este apagada.
 *
 * Seguro para llamar desde cualquier hilo (las fuentes de OBS se muestran y destruyen en
 * otros hilos). Crear la instancia en el hilo principal (obs_module_load).
 *
 * Tambien lleva la direccion de quien habla (DOA) de la consola al dock de la camara de
 * referencia, para "seguir a quien habla" sobre la panoramica.
 */
class KandaoPanoramaHub : public QObject {
    Q_OBJECT
public:
    using Subscriber = std::function<void(const QImage &panorama)>;

    static KandaoPanoramaHub &instance();

    void publish(const QImage &panorama);
    QImage lastPanorama() const;
    uint64_t panoramaCount() const;

    // Devuelve un id para unsubscribe(). El callback no debe llamar al hub.
    int subscribe(Subscriber cb);
    void unsubscribe(int id);

    void addDemand();
    void removeDemand();
    bool demanded() const;

    // Live RTSP URLs and fisheye calibration for GPU-accelerated stitching in OBS.
    void setStreamConfig(const QString &baseUrl,
                         const QString &rtspLeft,
                         const QString &rtspRight,
                         const FisheyeCalibration &calibration);
    void updateCalibrationFromSource(const FisheyeCalibration &calibration);
    KandaoStreamConfig streamConfig() const;

    void setRtspActive(bool active);
    bool isRtspActive() const;

    // Voice direction (Kandao DOA). `u` is the horizontal position on the panorama (0..1),
    // mapped by the console's stitcher like the DOA it draws. Call on the UI thread.
    void publishSpeaker(double u, double angleDeg, bool speaking, double level);
    // The reference dock follows the speaker: the console's "Auto PTZ" zones step aside.
    void setFollowSpeakerActive(bool active);
    bool followSpeakerActive() const;

signals:
    void demandChanged(bool demanded);
    void speakerUpdated(double u, double angleDeg, bool speaking, double level);
    void followSpeakerChanged(bool active);
    void calibrationUpdatedFromSource(const netdev::FisheyeCalibration &oldCalib,
                                      const netdev::FisheyeCalibration &newCalib);

private:
    KandaoPanoramaHub();
    void notifyDemand(bool demanded);

    mutable std::mutex m_mutex;
    QImage m_last;
    uint64_t m_count = 0;
    std::map<int, Subscriber> m_subscribers;
    int m_nextId = 1;
    int m_demand = 0;
    bool m_followSpeaker = false;
    bool m_rtspActive = false;
    KandaoStreamConfig m_streamConfig;
};

} // namespace netdev
