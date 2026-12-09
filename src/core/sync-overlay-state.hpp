#pragma once

#include <graphics/graphics.h>
#include <obs.h>

#include <QColor>
#include <QDateTime>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QString>

#include <atomic>
#include <cstdint>

namespace netdev {

inline std::atomic<bool> &syncTimecodeOverlayFlag()
{
    static std::atomic<bool> enabled{false};
    return enabled;
}

inline bool isSyncTimecodeOverlayEnabled()
{
    return syncTimecodeOverlayFlag().load(std::memory_order_acquire);
}

inline void setSyncTimecodeOverlayEnabled(bool enabled)
{
    syncTimecodeOverlayFlag().store(enabled, std::memory_order_release);
}

/**
 * Dibuja una marca de tiempo en vivo (HH:MM:SS.mmm + nombre + delay) en la esquina
 * superior izquierda de la fuente OBS usando una textura GPU dinamica (0% costo si esta apagada).
 */
inline void drawSyncTimecodeOverlay(gs_texture_t *&tex,
                                    uint32_t outW,
                                    uint32_t outH,
                                    const QString &tag,
                                    int delayMs)
{
    if (!isSyncTimecodeOverlayEnabled() || outW < 160 || outH < 60) {
        return;
    }

    constexpr int kBadgeW = 420;
    constexpr int kBadgeH = 44;

    QImage img(kBadgeW, kBadgeH, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(QColor(15, 23, 42, 215));
    p.setPen(QColor(56, 189, 248, 220));
    p.drawRoundedRect(QRectF(1, 1, kBadgeW - 2, kBadgeH - 2), 6, 6);

    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    const QString text = (delayMs > 0)
                             ? QStringLiteral("%1  |  %2  (+%3 ms)").arg(ts, tag).arg(delayMs)
                             : QStringLiteral("%1  |  %2").arg(ts, tag);

    QFont f(QStringLiteral("Menlo"), 15, QFont::Bold);
    f.setStyleHint(QFont::Monospace);
    p.setFont(f);
    p.setPen(QColor(248, 250, 252));
    p.drawText(QRect(10, 0, kBadgeW - 20, kBadgeH), Qt::AlignVCenter | Qt::AlignLeft, text);
    p.end();

    if (!tex) {
        const uint8_t *ptr = img.constBits();
        tex = gs_texture_create(kBadgeW, kBadgeH, GS_RGBA, 1, &ptr, GS_DYNAMIC);
    } else {
        gs_texture_set_image(tex, img.constBits(), static_cast<uint32_t>(img.bytesPerLine()), false);
    }

    if (!tex) {
        return;
    }

    gs_effect_t *defaultFx = obs_get_base_effect(OBS_EFFECT_DEFAULT);
    if (!defaultFx) {
        return;
    }
    gs_eparam_t *imageParam = gs_effect_get_param_by_name(defaultFx, "image");
    gs_effect_set_texture(imageParam, tex);

    gs_matrix_push();
    gs_matrix_translate3f(12.0f, 12.0f, 0.0f);
    while (gs_effect_loop(defaultFx, "Draw")) {
        gs_draw_sprite(tex, 0, kBadgeW, kBadgeH);
    }
    gs_matrix_pop();
}

} // namespace netdev
