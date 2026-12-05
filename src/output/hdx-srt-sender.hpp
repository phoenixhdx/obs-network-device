#pragma once

#include "core/hdx-client.hpp"

#include <QJsonObject>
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

struct HdxManagerSettings {
    QString hdxUrl;
    QString passwordOrToken;
    QString dvi1SrtUrl;
    QString dvi2SrtUrl;
    int dvi1BitrateKbps = 4000;
    int dvi2BitrateKbps = 2000;
    int srtLatencyMs = 80;
    bool enableAudio = true;
};

/**
 * Manages live SRT outputs from OBS Studio to PhoenixHDX DVI 1 (DaVinci #2)
 * and DVI 2 (DM642 #1, automatically constrained to 720p Baseline 0-Bframes 1-ref).
 */
class HdxOutputManager {
public:
    static HdxOutputManager &instance();

    void initialize(const QString &configDir);
    void shutdown();

    HdxManagerSettings settings() const;
    void saveSettings(const HdxManagerSettings &s);

    bool start(HdxOutputChannel channel, const HdxOutputConfig &cfg, QString *errorOut = nullptr);
    void stop(HdxOutputChannel channel);
    void stopAll();

    bool isRunning(HdxOutputChannel channel) const;
    QJsonObject statusJson() const;

private:
    HdxOutputManager();
    ~HdxOutputManager();

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Registers the "hdx_output_filter" OBS source filter (dedicated scene/source -> PhoenixHDX SRT).
void registerHdxOutputFilter();

} // namespace netdev
