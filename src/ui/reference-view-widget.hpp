#pragma once

#include "facetrack/face-types.hpp"
#include "refcam/refcam-types.hpp"
#include "refcam/view-geometry.hpp"

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QPolygonF>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QWidget>

namespace netdev {

// Live image with overlays, in normalized image coordinates (0..1) so it works with any
// widget size / aspect (letterboxed). Used for the reference camera in the dock and for
// both cameras in the calibration wizard.
class ReferenceViewWidget : public QWidget {
    Q_OBJECT

public:
    struct Aim {
        QPolygonF outline; // normalized points (PTZ view projected into the image)
        QColor color;
        QString label;
        bool selected = false;
        bool onProgram = false;
    };

    struct Marker {
        refcam::Vec2 pos;
        QColor color;
        QString label;
        bool ring = false;    // hollow ring instead of a dot
        bool hasLine = false; // residual line towards `lineTo`
        refcam::Vec2 lineTo;
    };

    // A detected face drawn over the image (plugin view only: never in OBS frames).
    struct FaceOverlay {
        facetrack::FaceDetection det; // normalized to the image
        QColor color;
        QString label;
        bool emphasized = false; // contour (box, ellipse, landmarks) instead of a thin box
    };

    explicit ReferenceViewWidget(QWidget *parent = nullptr);

    void setImage(const QImage &image);
    const QImage &image() const { return m_image; }
    void setPlaceholderText(const QString &text);
    void setAims(const QVector<Aim> &aims);
    void setMarkers(const QVector<Marker> &markers);
    void setTargetMarker(const refcam::Vec2 &pos, bool active);
    void setTargetBox(const refcam::Vec2 &a, const refcam::Vec2 &b, bool active);
    void setCenterCross(bool on);
    void setBoxSelectionEnabled(bool on) { m_boxEnabled = on; }
    void setCoverageGrid(int grid, const QVector<bool> &covered);
    void setFaces(const QVector<FaceOverlay> &faces);
    void setFramingBox(const facetrack::Box &box, const QColor &color, bool active);
    // State text in the top-left corner ("Tracking", "Searching...", "Lost").
    void setBadge(const QString &text, const QColor &color);
    // Press-and-hold (face selection): hold still this long without dragging.
    void setHoldEnabled(bool on) { m_holdEnabled = on; }
    static constexpr int kHoldMs = 350;

    refcam::ViewRect imageRect() const;

signals:
    void clicked(double u, double v, Qt::KeyboardModifiers modifiers);
    void boxSelected(double u0, double v0, double u1, double v1, Qt::KeyboardModifiers modifiers);
    // Press-and-hold: started / cursor moved while held / released (no clicked() then).
    void holdStarted(double u, double v);
    void holdMoved(double u, double v);
    void holdReleased(double u, double v, Qt::KeyboardModifiers modifiers);
    void holdCancelled();
    void escapePressed();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    QSize sizeHint() const override;

private:
    QPointF toWidget(double u, double v) const;
    void onHoldTimer();

    QImage m_image;
    QString m_placeholder;
    QVector<Aim> m_aims;
    QVector<Marker> m_markers;
    refcam::Vec2 m_target;
    bool m_hasTarget = false;
    refcam::Vec2 m_boxA, m_boxB;
    bool m_hasBox = false;
    bool m_centerCross = false;
    bool m_boxEnabled = true;
    int m_coverageGrid = 0;
    QVector<bool> m_covered;

    QVector<FaceOverlay> m_faces;
    facetrack::Box m_framingBox;
    QColor m_framingColor;
    bool m_hasFramingBox = false;
    QString m_badge;
    QColor m_badgeColor;
    bool m_holdEnabled = false;
    bool m_holding = false;
    QTimer m_holdTimer;

    bool m_pressed = false;
    bool m_dragging = false;
    QPointF m_pressPos;
    QPointF m_dragPos;
};

} // namespace netdev
