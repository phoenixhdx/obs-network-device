#pragma once

#include "core/hdx-client.hpp"

#include <QJsonObject>
#include <QList>
#include <QString>

#include <memory>

namespace netdev {

enum class HdxOutputChannel {
    Dvi1 = 1,
    Dvi2 = 2,
};

struct HdxOutputConfig {
    QString srtUrl;
    int bitrateKbps = 4000;
    int audioBitrateKbps = 128;
    int srtLatencyMs = 80;
    bool enableAudio = true;
    // Empty = OBS Program (obs_get_video). Non-empty = dedicated OBS source/scene via obs_view_t.
    QString sourceName;
};

struct HdxDeviceProfile {
    QString id;
    QString name;
    QString hdxUrl;
    QString passwordOrToken;
    QString onvifServiceUrl;
    QString dvi1SrtUrl;
    QString dvi1SourceName; // empty = Program
    int dvi1BitrateKbps = 4000;
    QString dvi2SrtUrl;
    QString dvi2SourceName; // empty = Program
    int dvi2BitrateKbps = 2000;
    int srtLatencyMs = 80;
    bool enableAudio = true;

    // OBS sources auto-provisioned for this HDX (cleaned up automatically on removeDevice)
    QString obsCameraSourceName;
    QString obsPcSourceName;
    QString obsAudioSourceName;
};

/**
 * Manages live SRT outputs from OBS Studio to multiple PhoenixHDX appliances,
 * each supporting independent DVI 1 (DaVinci #2) and DVI 2 (DM642 #1) outputs
 * simultaneously (Program or any dedicated OBS scene/source).
 */
class HdxOutputManager {
public:
    static HdxOutputManager &instance();

    void initialize(const QString &configDir);
    void shutdown();

    QList<HdxDeviceProfile> devices() const;
    bool findDevice(const QString &idOrNameOrUrl, HdxDeviceProfile &out) const;
    QString upsertDevice(const HdxDeviceProfile &profile);
    void removeDevice(const QString &deviceId);

    // Provisions EagleEye ONVIF camera, DVI-In capture card, dedicated audio input (OBS mixer),
    // and refreshes DVI 1 / DVI 2 SRT URLs in one step. Must be called on OBS UI thread.
    QJsonObject provisionInObs(const QString &deviceId);

    bool start(const QString &deviceId, HdxOutputChannel channel, const HdxOutputConfig &cfg,
               QString *errorOut = nullptr);
    void stop(const QString &deviceId, HdxOutputChannel channel);
    void stopDevice(const QString &deviceId);
    void stopAll();

    bool isRunning(const QString &deviceId, HdxOutputChannel channel) const;
    QJsonObject statusJson() const;

    static QString makeDeviceId(const QString &nameOrUrl);

private:
    HdxOutputManager();
    ~HdxOutputManager();

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Registers the "hdx_output_filter" OBS source filter (dedicated scene/source -> PhoenixHDX SRT).
void registerHdxOutputFilter();

} // namespace netdev
