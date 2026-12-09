#pragma once

#include <QApplication>
#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>

namespace netdev::ui {

enum class IconKind {
    Search,
    Camera,
    Ptz,
    Sync,
    Audio,
    Settings,
    Help,
    Play,
    Download,
    Save,
    Trash,
    Refresh,
    Home,
    Add,
    Up,
    Down,
    Color,
    Magic,
    Reset,
    Close,
    Mcp,
    Hdx,
    Panorama,
    Check,
};

inline QIcon makeIcon(IconKind kind, const QColor &overrideColor = QColor())
{
    const int sz = 32;
    QPixmap pm(sz, sz);
    pm.fill(Qt::transparent);

    QColor fg = overrideColor.isValid()
                    ? overrideColor
                    : (QApplication::palette().color(QPalette::ButtonText));
    if (!fg.isValid()) {
        fg = QColor(0xe5, 0xe7, 0xeb);
    }

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(fg, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    switch (kind) {
    case IconKind::Search:
        p.drawEllipse(QRectF(5, 5, 15, 15));
        p.drawLine(QPointF(18, 18), QPointF(26, 26));
        break;
    case IconKind::Camera:
        p.drawRoundedRect(QRectF(4, 9, 17, 14), 3, 3);
        p.drawPolygon(QPolygonF({QPointF(21, 13), QPointF(28, 9), QPointF(28, 23), QPointF(21, 19)}));
        break;
    case IconKind::Ptz:
        p.drawEllipse(QRectF(10, 10, 12, 12));
        p.drawLine(QPointF(16, 3), QPointF(16, 8));
        p.drawLine(QPointF(16, 24), QPointF(16, 29));
        p.drawLine(QPointF(3, 16), QPointF(8, 16));
        p.drawLine(QPointF(24, 16), QPointF(29, 16));
        break;
    case IconKind::Sync:
        p.drawEllipse(QRectF(5, 5, 22, 22));
        p.drawLine(QPointF(16, 9), QPointF(16, 16));
        p.drawLine(QPointF(16, 16), QPointF(22, 19));
        break;
    case IconKind::Audio:
        p.drawRoundedRect(QRectF(12, 4, 8, 14), 4, 4);
        p.drawArc(QRectF(8, 10, 16, 13), 180 * 16, 180 * 16);
        p.drawLine(QPointF(16, 23), QPointF(16, 28));
        p.drawLine(QPointF(11, 28), QPointF(21, 28));
        break;
    case IconKind::Settings:
        p.drawEllipse(QRectF(11, 11, 10, 10));
        for (int i = 0; i < 8; ++i) {
            p.save();
            p.translate(16, 16);
            p.rotate(i * 45.0);
            p.drawLine(QPointF(0, -13), QPointF(0, -9));
            p.restore();
        }
        break;
    case IconKind::Help:
        p.drawEllipse(QRectF(4, 4, 24, 24));
        p.drawArc(QRectF(12, 9, 8, 7), 0, 180 * 16);
        p.drawLine(QPointF(16, 16), QPointF(16, 19));
        p.drawPoint(QPointF(16, 23));
        break;
    case IconKind::Play: {
        p.setBrush(fg);
        p.drawPolygon(QPolygonF({QPointF(10, 7), QPointF(25, 16), QPointF(10, 25)}));
        break;
    }
    case IconKind::Download:
        p.drawLine(QPointF(16, 5), QPointF(16, 20));
        p.drawLine(QPointF(10, 15), QPointF(16, 21));
        p.drawLine(QPointF(22, 15), QPointF(16, 21));
        p.drawLine(QPointF(6, 26), QPointF(26, 26));
        break;
    case IconKind::Save:
        p.drawRoundedRect(QRectF(5, 5, 22, 22), 2, 2);
        p.drawRect(QRectF(10, 5, 12, 8));
        p.drawRect(QRectF(9, 17, 14, 10));
        break;
    case IconKind::Trash:
        p.drawLine(QPointF(6, 9), QPointF(26, 9));
        p.drawLine(QPointF(12, 5), QPointF(20, 5));
        p.drawRoundedRect(QRectF(9, 9, 14, 18), 2, 2);
        p.drawLine(QPointF(14, 14), QPointF(14, 22));
        p.drawLine(QPointF(18, 14), QPointF(18, 22));
        break;
    case IconKind::Refresh:
        p.drawArc(QRectF(6, 6, 20, 20), 40 * 16, 280 * 16);
        p.drawLine(QPointF(22, 7), QPointF(25, 12));
        p.drawLine(QPointF(25, 12), QPointF(19, 13));
        break;
    case IconKind::Home:
        p.drawLine(QPointF(5, 15), QPointF(16, 5));
        p.drawLine(QPointF(16, 5), QPointF(27, 15));
        p.drawLine(QPointF(8, 14), QPointF(8, 26));
        p.drawLine(QPointF(24, 14), QPointF(24, 26));
        p.drawLine(QPointF(8, 26), QPointF(24, 26));
        break;
    case IconKind::Add:
        p.drawLine(QPointF(16, 6), QPointF(16, 26));
        p.drawLine(QPointF(6, 16), QPointF(26, 16));
        break;
    case IconKind::Up:
        p.drawLine(QPointF(8, 20), QPointF(16, 10));
        p.drawLine(QPointF(16, 10), QPointF(24, 20));
        break;
    case IconKind::Down:
        p.drawLine(QPointF(8, 12), QPointF(16, 22));
        p.drawLine(QPointF(16, 22), QPointF(24, 12));
        break;
    case IconKind::Color:
        p.setBrush(QColor(0x38, 0xbd, 0xf8));
        p.drawEllipse(QRectF(6, 6, 12, 12));
        p.setBrush(QColor(0xf5, 0x9e, 0x0b));
        p.drawEllipse(QRectF(14, 12, 12, 12));
        break;
    case IconKind::Magic:
        p.drawLine(QPointF(6, 26), QPointF(22, 10));
        p.drawLine(QPointF(16, 4), QPointF(16, 8));
        p.drawLine(QPointF(24, 16), QPointF(28, 16));
        p.drawLine(QPointF(23, 6), QPointF(26, 9));
        break;
    case IconKind::Reset:
        p.drawArc(QRectF(6, 6, 20, 20), 140 * 16, -280 * 16);
        p.drawLine(QPointF(10, 7), QPointF(7, 12));
        p.drawLine(QPointF(7, 12), QPointF(13, 13));
        break;
    case IconKind::Close:
        p.drawLine(QPointF(8, 8), QPointF(24, 24));
        p.drawLine(QPointF(24, 8), QPointF(8, 24));
        break;
    case IconKind::Mcp:
        p.drawRoundedRect(QRectF(5, 8, 22, 16), 4, 4);
        p.drawPoint(QPointF(12, 16));
        p.drawPoint(QPointF(20, 16));
        p.drawLine(QPointF(16, 4), QPointF(16, 8));
        break;
    case IconKind::Hdx:
        p.drawRoundedRect(QRectF(4, 7, 24, 16), 3, 3);
        p.drawLine(QPointF(10, 27), QPointF(22, 27));
        p.drawLine(QPointF(16, 23), QPointF(16, 27));
        break;
    case IconKind::Panorama:
        p.drawArc(QRectF(4, 8, 24, 16), 0, 360 * 16);
        p.drawLine(QPointF(4, 16), QPointF(28, 16));
        break;
    case IconKind::Check:
        p.drawLine(QPointF(6, 17), QPointF(13, 24));
        p.drawLine(QPointF(13, 24), QPointF(26, 9));
        break;
    }

    p.end();
    QIcon icon;
    icon.addPixmap(pm);
    return icon;
}

} // namespace netdev::ui
