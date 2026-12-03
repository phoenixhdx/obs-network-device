// Offscreen test of the reference view widget: clicks and drags must map to the same
// normalized image coordinates whatever the widget size / aspect (letterbox bars).

#include "ui/reference-view-widget.hpp"

#include <QApplication>
#include <QImage>
#include <QSignalSpy>
#include <QTest>

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace netdev;

namespace {

int g_failures = 0;
void check(bool cond, const char *expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}
#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

void clickAt(ReferenceViewWidget &w, double u, double v, double &gotU, double &gotV, bool &got)
{
    const refcam::ViewRect r = w.imageRect();
    QSignalSpy spy(&w, &ReferenceViewWidget::clicked);
    const QPoint pt(static_cast<int>(std::lround(r.x + u * r.w)), static_cast<int>(std::lround(r.y + v * r.h)));
    QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, pt);
    got = spy.count() == 1;
    if (got) {
        gotU = spy.at(0).at(0).toDouble();
        gotV = spy.at(0).at(1).toDouble();
    }
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    QImage img(1920, 1080, QImage::Format_RGB32);
    img.fill(Qt::darkGray);

    for (const QSize size : {QSize(400, 600), QSize(900, 300), QSize(640, 360), QSize(333, 777)}) {
        ReferenceViewWidget w;
        w.resize(size);
        w.setImage(img);
        w.show();
        QCoreApplication::processEvents();
        const refcam::ViewRect r = w.imageRect();
        CHECK(std::abs(r.w / r.h - 16.0 / 9.0) < 0.01);
        double u = 0, v = 0;
        bool got = false;
        clickAt(w, 0.25, 0.75, u, v, got);
        CHECK(got);
        CHECK(std::abs(u - 0.25) < 2.0 / r.w && std::abs(v - 0.75) < 2.0 / r.h);

        // A click on the letterbox bar is ignored
        QSignalSpy spy(&w, &ReferenceViewWidget::clicked);
        if (r.y > 4) {
            QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, QPoint(size.width() / 2, 1));
        } else {
            QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, QPoint(1, size.height() / 2));
        }
        CHECK(spy.count() == 0);

        // Drag -> box in normalized coordinates (Shift modifier forwarded)
        QSignalSpy boxSpy(&w, &ReferenceViewWidget::boxSelected);
        const QPoint a(static_cast<int>(r.x + 0.2 * r.w), static_cast<int>(r.y + 0.3 * r.h));
        const QPoint b(static_cast<int>(r.x + 0.6 * r.w), static_cast<int>(r.y + 0.7 * r.h));
        QTest::mousePress(&w, Qt::LeftButton, Qt::ShiftModifier, a);
        QMouseEvent move(QEvent::MouseMove, QPointF(b), w.mapToGlobal(QPointF(b)), Qt::NoButton, Qt::LeftButton,
                         Qt::ShiftModifier);
        QCoreApplication::sendEvent(&w, &move);
        QTest::mouseRelease(&w, Qt::LeftButton, Qt::ShiftModifier, b);
        CHECK(boxSpy.count() == 1);
        if (boxSpy.count() == 1) {
            const QList<QVariant> args = boxSpy.at(0);
            CHECK(std::abs(args.at(0).toDouble() - 0.2) < 3.0 / r.w);
            CHECK(std::abs(args.at(1).toDouble() - 0.3) < 3.0 / r.h);
            CHECK(std::abs(args.at(2).toDouble() - 0.6) < 3.0 / r.w);
            CHECK(std::abs(args.at(3).toDouble() - 0.7) < 3.0 / r.h);
            CHECK(args.at(4).value<Qt::KeyboardModifiers>().testFlag(Qt::ShiftModifier));
        }

        // Overlays paint without crashing
        ReferenceViewWidget::Aim aim;
        aim.outline << QPointF(0.1, 0.1) << QPointF(0.3, 0.1) << QPointF(0.3, 0.25) << QPointF(0.1, 0.25);
        aim.color = Qt::cyan;
        aim.label = QStringLiteral("1 Stage");
        aim.selected = true;
        aim.onProgram = true;
        w.setAims({aim});
        w.setMarkers({ReferenceViewWidget::Marker{refcam::Vec2{0.5, 0.5}, Qt::green, QStringLiteral("3"), false, true,
                                                  refcam::Vec2{0.52, 0.49}}});
        w.setCoverageGrid(4, QVector<bool>(16, true));
        w.setCenterCross(true);
        const QImage shot = w.grab().toImage();
        CHECK(!shot.isNull());
    }

    // Face tracking: press-and-hold selects a face (no click), overlays are drawn only on
    // the widget, never into the image it shows (the frame captured from OBS).
    {
        ReferenceViewWidget w;
        w.resize(640, 360);
        QImage frame(640, 360, QImage::Format_RGB32);
        frame.fill(QColor(90, 90, 90));
        w.setImage(frame);
        w.setHoldEnabled(true);
        w.show();
        QCoreApplication::processEvents();
        const refcam::ViewRect r = w.imageRect();
        const QPoint pt(static_cast<int>(r.x + 0.4 * r.w), static_cast<int>(r.y + 0.5 * r.h));
        QSignalSpy started(&w, &ReferenceViewWidget::holdStarted);
        QSignalSpy released(&w, &ReferenceViewWidget::holdReleased);
        QSignalSpy clicked(&w, &ReferenceViewWidget::clicked);
        QTest::mousePress(&w, Qt::LeftButton, Qt::NoModifier, pt);
        QTest::qWait(ReferenceViewWidget::kHoldMs + 150);
        CHECK(started.count() == 1);
        QTest::mouseRelease(&w, Qt::LeftButton, Qt::NoModifier, pt);
        CHECK(released.count() == 1);
        CHECK(clicked.count() == 0);
        if (released.count() == 1) {
            CHECK(std::abs(released.at(0).at(0).toDouble() - 0.4) < 3.0 / r.w);
        }
        // A quick click is still a click.
        QTest::mouseClick(&w, Qt::LeftButton, Qt::NoModifier, pt);
        CHECK(clicked.count() == 1 && released.count() == 1);
        // Esc while not pressing = stop request.
        QSignalSpy esc(&w, &ReferenceViewWidget::escapePressed);
        QTest::keyClick(&w, Qt::Key_Escape);
        CHECK(esc.count() == 1);

        const QImage before = w.image().copy();
        const QImage plain = w.grab().toImage();
        ReferenceViewWidget::FaceOverlay f;
        f.det.box = facetrack::Box{0.35, 0.3, 0.12, 0.2};
        for (int i = 0; i < facetrack::kLandmarks; ++i) {
            f.det.landmarks[i] = refcam::Vec2{0.38 + 0.015 * i, 0.38 + 0.01 * i};
        }
        f.color = QColor(250, 204, 21);
        f.label = QStringLiteral("Tracking");
        f.emphasized = true;
        w.setFaces({f});
        w.setFramingBox(facetrack::Box{0.2, 0.15, 0.4, 0.4}, Qt::white, true);
        w.setBadge(QStringLiteral("Tracking"), QColor(34, 197, 94));
        const QImage overlaid = w.grab().toImage();
        CHECK(overlaid != plain);          // drawn on the view...
        CHECK(w.image() == before);        // ...but the frame itself is untouched
        CHECK(w.image().pixel(static_cast<int>(0.41 * 640), static_cast<int>(0.4 * 360)) == QColor(90, 90, 90).rgb());
    }

    if (g_failures) {
        std::fprintf(stderr, "%d widget check(s) FAILED.\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("All reference view widget tests passed.\n");
    return EXIT_SUCCESS;
}
