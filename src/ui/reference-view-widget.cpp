#include "reference-view-widget.hpp"

#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace netdev {

namespace {
constexpr double kDragThresholdPx = 8.0;
constexpr double kMargin = 2.0;
} // namespace

ReferenceViewWidget::ReferenceViewWidget(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(200, 120);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    m_holdTimer.setSingleShot(true);
    m_holdTimer.setInterval(kHoldMs);
    connect(&m_holdTimer, &QTimer::timeout, this, &ReferenceViewWidget::onHoldTimer);
}

void ReferenceViewWidget::setFaces(const QVector<FaceOverlay> &faces)
{
    m_faces = faces;
    update();
}

void ReferenceViewWidget::setFramingBox(const facetrack::Box &box, const QColor &color, bool active)
{
    m_framingBox = box;
    m_framingColor = color;
    m_hasFramingBox = active;
    update();
}

void ReferenceViewWidget::setBadge(const QString &text, const QColor &color)
{
    m_badge = text;
    m_badgeColor = color;
    update();
}

void ReferenceViewWidget::onHoldTimer()
{
    if (!m_pressed || m_dragging || !m_holdEnabled) {
        return;
    }
    m_holding = true;
    double u = 0.0, v = 0.0;
    refcam::widgetToNorm(imageRect(), m_dragPos.x(), m_dragPos.y(), u, v);
    setCursor(Qt::PointingHandCursor);
    emit holdStarted(refcam::clamp01(u), refcam::clamp01(v));
}

QSize ReferenceViewWidget::sizeHint() const
{
    return QSize(480, 270);
}

void ReferenceViewWidget::setImage(const QImage &image)
{
    m_image = image;
    update();
}

void ReferenceViewWidget::setPlaceholderText(const QString &text)
{
    m_placeholder = text;
    update();
}

void ReferenceViewWidget::setAims(const QVector<Aim> &aims)
{
    m_aims = aims;
    update();
}

void ReferenceViewWidget::setMarkers(const QVector<Marker> &markers)
{
    m_markers = markers;
    update();
}

void ReferenceViewWidget::setTargetMarker(const refcam::Vec2 &pos, bool active)
{
    m_target = pos;
    m_hasTarget = active;
    if (active) {
        m_hasBox = false;
    }
    update();
}

void ReferenceViewWidget::setTargetBox(const refcam::Vec2 &a, const refcam::Vec2 &b, bool active)
{
    m_boxA = a;
    m_boxB = b;
    m_hasBox = active;
    update();
}

void ReferenceViewWidget::setCenterCross(bool on)
{
    m_centerCross = on;
    update();
}

void ReferenceViewWidget::setCoverageGrid(int grid, const QVector<bool> &covered)
{
    m_coverageGrid = grid;
    m_covered = covered;
    update();
}

refcam::ViewRect ReferenceViewWidget::imageRect() const
{
    const double iw = m_image.isNull() ? 16.0 : m_image.width();
    const double ih = m_image.isNull() ? 9.0 : m_image.height();
    return refcam::letterbox(width(), height(), iw, ih, kMargin);
}

QPointF ReferenceViewWidget::toWidget(double u, double v) const
{
    double x = 0.0, y = 0.0;
    refcam::normToWidget(imageRect(), u, v, x, y);
    return QPointF(x, y);
}

void ReferenceViewWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.fillRect(rect(), QColor(17, 20, 27));

    const refcam::ViewRect vr = imageRect();
    const QRectF ir(vr.x, vr.y, vr.w, vr.h);
    if (m_image.isNull()) {
        p.setPen(QColor(55, 65, 81));
        p.drawRect(ir);
        p.setPen(QColor(156, 163, 175));
        p.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap, m_placeholder);
        return;
    }
    p.drawImage(ir, m_image);
    p.setClipRect(ir);

    if (m_coverageGrid > 0) {
        const double cw = vr.w / m_coverageGrid;
        const double ch = vr.h / m_coverageGrid;
        for (int gy = 0; gy < m_coverageGrid; ++gy) {
            for (int gx = 0; gx < m_coverageGrid; ++gx) {
                const int idx = gy * m_coverageGrid + gx;
                const bool covered = idx < m_covered.size() && m_covered.at(idx);
                const QRectF cell(vr.x + gx * cw, vr.y + gy * ch, cw, ch);
                p.fillRect(cell, covered ? QColor(34, 197, 94, 28) : QColor(239, 68, 68, 22));
                p.setPen(QPen(QColor(255, 255, 255, 40), 1.0, Qt::DotLine));
                p.drawRect(cell);
            }
        }
    }

    if (m_centerCross) {
        const QPointF c = toWidget(0.5, 0.5);
        p.setPen(QPen(QColor(255, 255, 255, 170), 1.0));
        p.drawLine(QPointF(c.x() - 14, c.y()), QPointF(c.x() - 4, c.y()));
        p.drawLine(QPointF(c.x() + 4, c.y()), QPointF(c.x() + 14, c.y()));
        p.drawLine(QPointF(c.x(), c.y() - 14), QPointF(c.x(), c.y() - 4));
        p.drawLine(QPointF(c.x(), c.y() + 4), QPointF(c.x(), c.y() + 14));
    }

    // PTZ aims (selected last so it is on top)
    QVector<const Aim *> order;
    for (const Aim &a : m_aims) {
        if (!a.selected) {
            order.push_back(&a);
        }
    }
    for (const Aim &a : m_aims) {
        if (a.selected) {
            order.push_back(&a);
        }
    }
    for (const Aim *a : order) {
        if (a->outline.size() < 2) {
            continue;
        }
        QPolygonF poly;
        for (const QPointF &q : a->outline) {
            poly << toWidget(q.x(), q.y());
        }
        QColor fill = a->color;
        fill.setAlpha(a->selected ? 40 : 18);
        p.setBrush(fill);
        p.setPen(QPen(a->color, a->selected ? 2.4 : 1.4, a->onProgram ? Qt::SolidLine : Qt::DashLine));
        p.drawPolygon(poly);
        const QPointF c = poly.boundingRect().center();
        p.setPen(QPen(a->color, 1.6));
        p.drawLine(QPointF(c.x() - 6, c.y()), QPointF(c.x() + 6, c.y()));
        p.drawLine(QPointF(c.x(), c.y() - 6), QPointF(c.x(), c.y() + 6));
        QString label = a->label;
        if (a->onProgram) {
            label += QStringLiteral("  ● LIVE");
        }
        QFont f = p.font();
        f.setBold(true);
        p.setFont(f);
        const QRectF br = poly.boundingRect();
        const QPointF tp(br.left() + 4, br.top() + 14);
        p.setPen(QColor(0, 0, 0, 180));
        p.drawText(tp + QPointF(1, 1), label);
        p.setPen(a->onProgram ? QColor(248, 113, 113) : a->color);
        p.drawText(tp, label);
    }

    for (const Marker &m : m_markers) {
        const QPointF c = toWidget(m.pos.x, m.pos.y);
        if (m.hasLine) {
            p.setPen(QPen(m.color, 1.4));
            p.drawLine(c, toWidget(m.lineTo.x, m.lineTo.y));
        }
        if (m.ring) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(m.color, 2.0));
            p.drawEllipse(c, 9.0, 9.0);
            p.drawLine(QPointF(c.x() - 13, c.y()), QPointF(c.x() - 5, c.y()));
            p.drawLine(QPointF(c.x() + 5, c.y()), QPointF(c.x() + 13, c.y()));
        } else {
            p.setBrush(m.color);
            p.setPen(QPen(QColor(255, 255, 255), 1.2));
            p.drawEllipse(c, 6.0, 6.0);
        }
        if (!m.label.isEmpty()) {
            p.setPen(QColor(0, 0, 0, 200));
            p.drawText(c + QPointF(9, -7), m.label);
            p.setPen(QColor(255, 255, 255));
            p.drawText(c + QPointF(8, -8), m.label);
        }
    }

    if (m_hasBox) {
        const QRectF r = QRectF(toWidget(m_boxA.x, m_boxA.y), toWidget(m_boxB.x, m_boxB.y)).normalized();
        p.setBrush(QColor(34, 197, 94, 30));
        p.setPen(QPen(QColor(34, 197, 94), 2.0, Qt::DashLine));
        p.drawRect(r);
    } else if (m_hasTarget) {
        const QPointF c = toWidget(m_target.x, m_target.y);
        p.setBrush(QColor(34, 197, 94, 45));
        p.setPen(QPen(QColor(34, 197, 94), 2.0, Qt::DashLine));
        p.drawEllipse(c, 12.0, 12.0);
    }

    if (m_hasFramingBox) {
        const QRectF r = QRectF(toWidget(m_framingBox.x, m_framingBox.y),
                                toWidget(m_framingBox.right(), m_framingBox.bottom()))
                             .normalized();
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(m_framingColor, 1.2, Qt::DashDotLine));
        p.drawRect(r);
    }

    for (const FaceOverlay &f : m_faces) {
        const facetrack::Box &b = f.det.box;
        const QRectF r = QRectF(toWidget(b.x, b.y), toWidget(b.right(), b.bottom())).normalized();
        p.setBrush(Qt::NoBrush);
        if (!f.emphasized) {
            p.setPen(QPen(f.color, 1.2));
            p.drawRect(r);
        } else {
            // Contour: box corners, head ellipse and the five landmarks.
            QColor fill = f.color;
            fill.setAlpha(35);
            p.setPen(QPen(f.color, 2.2));
            p.setBrush(fill);
            p.drawEllipse(r.adjusted(-0.08 * r.width(), -0.12 * r.height(), 0.08 * r.width(), 0.06 * r.height()));
            p.setBrush(Qt::NoBrush);
            const double c = std::min(r.width(), r.height()) * 0.25;
            const QPointF corners[4] = {r.topLeft(), r.topRight(), r.bottomRight(), r.bottomLeft()};
            const double sx[4] = {1, -1, -1, 1}, sy[4] = {1, 1, -1, -1};
            for (int i = 0; i < 4; ++i) {
                p.drawLine(corners[i], corners[i] + QPointF(sx[i] * c, 0));
                p.drawLine(corners[i], corners[i] + QPointF(0, sy[i] * c));
            }
            p.setPen(QPen(QColor(255, 255, 255), 1.0));
            p.setBrush(f.color);
            const double rad = std::clamp(r.width() * 0.035, 1.8, 4.0);
            for (const refcam::Vec2 &l : f.det.landmarks) {
                p.drawEllipse(toWidget(l.x, l.y), rad, rad);
            }
            p.setBrush(Qt::NoBrush);
        }
        if (!f.label.isEmpty()) {
            QFont font = p.font();
            font.setBold(f.emphasized);
            p.setFont(font);
            const QPointF tp(r.left(), r.top() - 5);
            p.setPen(QColor(0, 0, 0, 200));
            p.drawText(tp + QPointF(1, 1), f.label);
            p.setPen(f.color);
            p.drawText(tp, f.label);
        }
    }

    if (m_dragging) {
        const QRectF r = QRectF(m_pressPos, m_dragPos).normalized();
        p.setBrush(QColor(16, 185, 129, 45));
        p.setPen(QPen(QColor(52, 211, 153), 2.0));
        p.drawRect(r);
    }
    p.setClipping(false);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(100, 116, 139, 180), 1.0));
    p.drawRect(ir);

    if (!m_badge.isEmpty()) {
        QFont font = p.font();
        font.setBold(true);
        p.setFont(font);
        const QFontMetricsF fm(font);
        const QRectF br(ir.left() + 6, ir.top() + 6, fm.horizontalAdvance(m_badge) + 16, fm.height() + 6);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 170));
        p.drawRoundedRect(br, 4, 4);
        p.setBrush(m_badgeColor);
        p.drawEllipse(QPointF(br.left() + 7, br.center().y()), 3.5, 3.5);
        p.setPen(m_badgeColor);
        p.drawText(br.adjusted(13, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, m_badge);
    }
}

void ReferenceViewWidget::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || m_image.isNull()) {
        QWidget::mousePressEvent(event);
        return;
    }
    double u = 0.0, v = 0.0;
    if (!refcam::widgetToNorm(imageRect(), event->position().x(), event->position().y(), u, v)) {
        return;
    }
    m_pressed = true;
    m_dragging = false;
    m_holding = false;
    m_pressPos = event->position();
    m_dragPos = m_pressPos;
    if (m_holdEnabled) {
        m_holdTimer.start();
    }
    event->accept();
}

void ReferenceViewWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_pressed) {
        double u = 0.0, v = 0.0;
        const bool inside = !m_image.isNull() &&
                            refcam::widgetToNorm(imageRect(), event->position().x(), event->position().y(), u, v);
        setCursor(inside ? Qt::CrossCursor : Qt::ArrowCursor);
        return;
    }
    const refcam::ViewRect vr = imageRect();
    m_dragPos = QPointF(std::clamp(event->position().x(), vr.x, vr.x + vr.w),
                        std::clamp(event->position().y(), vr.y, vr.y + vr.h));
    if (m_holding) {
        double u = 0.0, v = 0.0;
        refcam::widgetToNorm(vr, m_dragPos.x(), m_dragPos.y(), u, v);
        emit holdMoved(refcam::clamp01(u), refcam::clamp01(v));
        return;
    }
    if (m_boxEnabled && !m_dragging &&
        std::hypot(m_dragPos.x() - m_pressPos.x(), m_dragPos.y() - m_pressPos.y()) >= kDragThresholdPx) {
        m_dragging = true;
        m_holdTimer.stop();
    }
    update();
}

void ReferenceViewWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_pressed) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    m_pressed = false;
    m_holdTimer.stop();
    const refcam::ViewRect vr = imageRect();
    double u0 = 0.0, v0 = 0.0, u1 = 0.0, v1 = 0.0;
    if (m_holding) {
        m_holding = false;
        setCursor(Qt::CrossCursor);
        refcam::widgetToNorm(vr, m_dragPos.x(), m_dragPos.y(), u1, v1);
        emit holdReleased(refcam::clamp01(u1), refcam::clamp01(v1), event->modifiers());
        event->accept();
        return;
    }
    refcam::widgetToNorm(vr, m_pressPos.x(), m_pressPos.y(), u0, v0);
    if (m_dragging) {
        m_dragging = false;
        refcam::widgetToNorm(vr, m_dragPos.x(), m_dragPos.y(), u1, v1);
        u1 = refcam::clamp01(u1);
        v1 = refcam::clamp01(v1);
        update();
        emit boxSelected(std::min(u0, u1), std::min(v0, v1), std::max(u0, u1), std::max(v0, v1), event->modifiers());
    } else {
        update();
        emit clicked(u0, v0, event->modifiers());
    }
    event->accept();
}

void ReferenceViewWidget::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        if (m_pressed) {
            const bool wasHolding = m_holding;
            m_pressed = false;
            m_dragging = false;
            m_holding = false;
            m_holdTimer.stop();
            update();
            if (wasHolding) {
                emit holdCancelled();
            }
            return;
        }
        emit escapePressed();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace netdev
