#include "core/kandao-panorama-hub.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <QThread>

#include <vector>

namespace netdev {

KandaoPanoramaHub &KandaoPanoramaHub::instance()
{
    static KandaoPanoramaHub hub;
    return hub;
}

KandaoPanoramaHub::KandaoPanoramaHub()
{
    // demandChanged has to reach the dock on the UI thread even if the first caller is
    // an OBS thread.
    if (QCoreApplication *app = QCoreApplication::instance()) {
        if (thread() != app->thread()) {
            moveToThread(app->thread());
        }
    }
}

void KandaoPanoramaHub::publish(const QImage &panorama)
{
    if (panorama.isNull()) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_last = panorama;
    ++m_count;
    // Under the lock: unsubscribe() (a source being destroyed) waits for the callbacks.
    for (const auto &kv : m_subscribers) {
        kv.second(panorama);
    }
}

QImage KandaoPanoramaHub::lastPanorama() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_last;
}

uint64_t KandaoPanoramaHub::panoramaCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_count;
}

int KandaoPanoramaHub::subscribe(Subscriber cb)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const int id = m_nextId++;
    m_subscribers.emplace(id, std::move(cb));
    return id;
}

void KandaoPanoramaHub::unsubscribe(int id)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_subscribers.erase(id);
}

void KandaoPanoramaHub::addDemand()
{
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        changed = ++m_demand == 1;
    }
    if (changed) {
        notifyDemand(true);
    }
}

void KandaoPanoramaHub::removeDemand()
{
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_demand > 0) {
            changed = --m_demand == 0;
        }
    }
    if (changed) {
        notifyDemand(false);
    }
}

bool KandaoPanoramaHub::demanded() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_demand > 0;
}

void KandaoPanoramaHub::setStreamConfig(const QString &baseUrl,
                                        const QString &rtspLeft,
                                        const QString &rtspRight,
                                        const FisheyeCalibration &calibration)
{
    FisheyeCalibration oldCal;
    bool orientChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        oldCal = m_streamConfig.calibration;
        orientChanged = (oldCal.flip180 != calibration.flip180) ||
                        (oldCal.mirrorH != calibration.mirrorH) ||
                        (std::abs(oldCal.yawOffsetDeg - calibration.yawOffsetDeg) > 1e-4);
        m_streamConfig.baseUrl = baseUrl;
        m_streamConfig.rtspLeft = rtspLeft;
        m_streamConfig.rtspRight = rtspRight;
        m_streamConfig.calibration = calibration;
        ++m_streamConfig.revision;
    }
    if (orientChanged) {
        QMetaObject::invokeMethod(
            this, [this, oldCal, calibration]() { emit calibrationUpdatedFromSource(oldCal, calibration); },
            Qt::QueuedConnection);
    }
}

void KandaoPanoramaHub::updateCalibrationFromSource(const FisheyeCalibration &calibration)
{
    FisheyeCalibration clean = calibration;
    clean.sanitize();
    FisheyeCalibration oldCal;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        oldCal = m_streamConfig.calibration;
        if (oldCal != clean) {
            m_streamConfig.calibration = clean;
            ++m_streamConfig.revision;
            changed = true;
        }
    }
    if (changed) {
        QMetaObject::invokeMethod(
            this, [this, oldCal, clean]() { emit calibrationUpdatedFromSource(oldCal, clean); },
            Qt::QueuedConnection);
    }
}

KandaoStreamConfig KandaoPanoramaHub::streamConfig() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_streamConfig;
}

void KandaoPanoramaHub::setRtspActive(bool active)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rtspActive = active;
}

bool KandaoPanoramaHub::isRtspActive() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_rtspActive;
}

void KandaoPanoramaHub::publishSpeaker(double u, double angleDeg, bool speaking, double level)
{
    emit speakerUpdated(u, angleDeg, speaking, level);
}

void KandaoPanoramaHub::setFollowSpeakerActive(bool active)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_followSpeaker == active) {
            return;
        }
        m_followSpeaker = active;
    }
    emit followSpeakerChanged(active);
}

bool KandaoPanoramaHub::followSpeakerActive() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_followSpeaker;
}

void KandaoPanoramaHub::notifyDemand(bool demanded)
{
    // Queued: delivered on the hub's (UI) thread, never inside an OBS callback.
    QMetaObject::invokeMethod(this, [this, demanded]() { emit demandChanged(demanded); }, Qt::QueuedConnection);
}

} // namespace netdev
