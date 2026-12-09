#pragma once

#include "core/fisheye-stitcher.hpp"

#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVector>

namespace netdev {

enum class KandaoAssistMode {
    Manual = 0,
    Assisted = 1,
    Auto = 2,
};

struct KandaoAudioZone {
    QString id;
    QString name;
    double startAngleDeg = 0.0;
    double endAngleDeg = 60.0;
    QString targetCameraUuid;
    QString targetPresetId;

    bool containsAngle(double angleDeg) const;
    QJsonObject toJson() const;
    static KandaoAudioZone fromJson(const QJsonObject &obj);
};

struct KandaoAudioEvent {
    double angleDeg = 0.0;
    bool speaking = false;
    double level = 0.0;
    QString matchedZoneId;
    qint64 timestampMs = 0;
};

struct KandaoSettings {
    QString baseUrl = QStringLiteral("http://192.168.1.100:8088");
    QString camLeftId = QStringLiteral("2");
    QString camRightId = QStringLiteral("3");
    int previewFps = 2;
    KandaoAssistMode assistMode = KandaoAssistMode::Assisted;
    int holdMs = 700;
    int cooldownMs = 2500;
    FisheyeCalibration calibration;
    QVector<KandaoAudioZone> zones;

    QJsonObject toJson() const;
    static KandaoSettings fromJson(const QJsonObject &obj);
    static KandaoSettings defaultWithSampleZones();
};

/**
 * Cliente Qt6 para la Kandao Control API (SSE de audio DOA + snapshots dual-fisheye
 * cosidos con FisheyeStitcher + motor de zonas con debounce/cooldown para asistir PTZ).
 */
class KandaoClient : public QObject {
    Q_OBJECT

public:
    explicit KandaoClient(QObject *parent = nullptr);
    ~KandaoClient() override;

    void setSettings(const KandaoSettings &settings);
    const KandaoSettings &settings() const { return m_settings; }
    const FisheyeStitcher &stitcher() const { return m_stitcher; }

    bool loadSettingsFromFile(const QString &filePath);
    bool saveSettingsToFile(const QString &filePath) const;

    void startLive();
    void stopLive();
    bool isLiveRunning() const { return m_liveRunning; }

    void connectEventStream();
    void disconnectEventStream();
    void fetchDualSnapshots();

    // Metodos deterministas (tambien usados por tests unitarios)
    static bool parseDoaFromSseJson(const QJsonObject &obj, double &angleOut, bool &speakingOut, double &levelOut);
    int findZoneIndexForAngle(double angleDeg) const;
    KandaoAudioEvent evaluateAudioAngle(double angleDeg, bool speaking, double level, qint64 nowMs);
    void processSseLine(const QByteArray &line);

signals:
    void connectionStatusChanged(const QString &status);
    void livePanoramaReady(const QImage &panorama);
    void audioAngleUpdated(const KandaoAudioEvent &event);
    void appEvent(const QJsonObject &event); // every event of the app's SSE stream
    void zoneSuggested(const KandaoAudioZone &zone);
    void zoneTriggered(const KandaoAudioZone &zone);

private slots:
    void onSseReadyRead();
    void onSseFinished();
    void onSnapshotTimerTick();

private:
    void tryEmitStitchedFrame();

    QNetworkAccessManager m_nam;
    QNetworkAccessManager m_snapNam;
    KandaoSettings m_settings;
    FisheyeStitcher m_stitcher;

    bool m_liveRunning = false;
    QPointer<QNetworkReply> m_sseReply;
    QByteArray m_sseBuffer;
    QTimer m_snapshotTimer;
    QTimer m_reconnectTimer;

    QImage m_lastLeft;
    QImage m_lastRight;
    bool m_leftPending = false;
    bool m_rightPending = false;

    // Estado de hold / cooldown para evitar rebotes de PTZ
    QString m_pendingZoneId;
    qint64 m_pendingZoneSinceMs = 0;
    QString m_lastTriggeredZoneId;
    qint64 m_lastTriggerMs = 0;
};

} // namespace netdev
