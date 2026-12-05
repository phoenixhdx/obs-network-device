#pragma once

#include "core/device-types.hpp"
#include "refcam/fov-model.hpp"
#include "core/kandao-client.hpp"

#include <QImage>
#include <QRectF>
#include <QVector>
#include <QWidget>

namespace netdev {

class PanoramaViewWidget : public QWidget {
    Q_OBJECT

public:
    explicit PanoramaViewWidget(QWidget *parent = nullptr);

    void setPanorama(const QImage &image, const PanoramaMeta &meta);
    void clearPanorama();

    void setSavedPresets(const QVector<SavedPtzPreset> &presets);
    void setCurrentPosition(const PtzPosition &pos, bool valid);
    void setTargetPosition(double pan, double tilt, bool active);
    void setTargetBox(const QRectF &imageRect, bool active);
    void setMaxOpticalZoom(double maxOpticalZoom);
    // Measured PTZ field of view (optional): exact view rectangle and box-to-zoom.
    void setFovModel(const refcam::FovModel &model);
    void setKandaoLiveMode(bool live);
    void setAudioZones(const QVector<KandaoAudioZone> &zones, double yawOffsetDeg);
    void setAudioDoa(double angleDeg, bool speaking, const QString &suggestedZoneId);

    bool hasPanorama() const { return !m_image.isNull() && m_meta.isValid(); }
    const PanoramaMeta &panoramaMeta() const { return m_meta; }

signals:
    void pointClicked(double pan, double tilt);
    void areaSelected(double pan, double tilt, double zoom, const QRectF &imageRect);
    void presetPinClicked(const QString &presetId);
    void savePresetRequested();
    void zoomRequested(int deltaSteps);
    void audioZoneClicked(const QString &zoneId);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    QSize sizeHint() const override;

private:
    QRectF computeImageRect() const;
    QPointF imageToWidget(const QRectF &imgRect, double px, double py) const;
    QRectF imageRectToWidget(const QRectF &imgRect, const QRectF &imageBox) const;
    QRectF widgetBoxToImage(const QRectF &imgRect, const QRectF &widgetBox) const;
    QPointF clampPointToRect(const QRectF &rect, const QPointF &pos) const;
    bool widgetToImage(const QRectF &imgRect, const QPointF &pos, double &pxOut, double &pyOut) const;
    int hitTestPresetPin(const QRectF &imgRect, const QPointF &widgetPos) const;

    QImage m_image;
    PanoramaMeta m_meta;
    QVector<SavedPtzPreset> m_presets;

    PtzPosition m_currentPos;
    bool m_hasCurrentPos = false;

    double m_targetPan = 0.0;
    double m_targetTilt = 0.0;
    bool m_hasTarget = false;

    QRectF m_targetBoxImage;
    bool m_hasTargetBox = false;
    double m_maxOpticalZoom = 12.0;
    refcam::FovModel m_fov;

    bool m_dragging = false;
    bool m_dragMoved = false;
    QPointF m_dragStartWidget;
    QPointF m_dragCurrentWidget;

    int m_hoveredPinIndex = -1;

    // Overlay de Kandao 360 Live + Zonas de audio + Radar DOA
    bool m_kandaoLiveMode = false;
    QVector<KandaoAudioZone> m_audioZones;
    double m_yawOffsetDeg = 0.0;
    double m_audioAngleDeg = 0.0;
    bool m_audioSpeaking = false;
    QString m_suggestedZoneId;
};

} // namespace netdev
