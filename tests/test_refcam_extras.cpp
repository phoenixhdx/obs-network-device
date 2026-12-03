// Tests that need Qt types: panorama click regression (built from simulated tiles),
// persistence of reference-camera data, ONVIF Imaging (IR-cut filter) parsers.

#include "test-extras.hpp"

#include "core/panorama-builder.hpp"
#include "refcam/qimage-gray.hpp"
#include "refcam/ptz-process.hpp"
#include "sim/ptz-sim.hpp"

#include <QImage>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

using namespace netdev;
using namespace netdev::sim;

namespace {

int g_fail = 0;
bool g_verb = false;

void check(bool cond, const char *expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [extras line %d]: %s\n", line, expr);
        ++g_fail;
    }
}
#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

QImage toRgbImage(const refcam::GrayFrame &f)
{
    return refcam::toQImage(f).convertToFormat(QImage::Format_RGB32);
}

struct PanoErr {
    double rms = 0.0;
    double max = 0.0;
    double edgeRms = 0.0; // clicks far from tile centers
};

// Scans the simulated PTZ like PanoramaScanner does, stitches with PanoramaBuilder and
// measures, for many clicks, the difference between the pan/tilt returned by
// PanoramaMapper::pixelToPanTilt and the pan/tilt that really centers the scene point
// displayed under the click (errors in fractions of the PTZ field of view).
PanoErr panoramaClickError(SimPtz ptz, const PanoramaScanSettings &cfg, double fovPan, double fovTilt,
                           PanoramaMeta *metaOut)
{
    Scene scene;
    scene.ledOn = false;
    std::mt19937 rng(99);
    ptz.positionNoise = 0.0;
    ptz.width = 480;
    ptz.height = 270;

    QVector<CapturedTile> tiles;
    for (int r = 0; r < cfg.rows; ++r) {
        const double rowFrac = cfg.rows > 1 ? static_cast<double>(r) / (cfg.rows - 1) : 0.5;
        const double tilt = cfg.tiltMax - rowFrac * (cfg.tiltMax - cfg.tiltMin);
        for (int c = 0; c < cfg.cols; ++c) {
            const double colFrac = cfg.cols > 1 ? static_cast<double>(c) / (cfg.cols - 1) : 0.5;
            const double pan = cfg.panMin + colFrac * (cfg.panMax - cfg.panMin);
            ptz.moveTo(PtzPose{pan, tilt, cfg.scanZoom, true}, rng);
            CapturedTile t;
            t.col = c;
            t.row = r;
            t.pan = pan;
            t.tilt = tilt;
            t.image = toRgbImage(ptz.capture(scene, rng));
            tiles.push_back(t);
        }
    }
    const PanoramaBuildResult built = PanoramaBuilder::build(tiles, cfg);
    CHECK(built.ok);
    PanoErr e;
    if (!built.ok) {
        return e;
    }
    const PanoramaMeta &m = built.meta;
    if (metaOut) {
        *metaOut = m;
    }
    if (g_verb) {
        std::printf("    canvas %dx%d\n", m.width, m.height);
        for (const PanoramaTileMeta &t : m.tiles) {
            std::printf("    tile c%d r%d pan %.3f tilt %.3f center %.1f,%.1f size %.0fx%.0f\n", t.col, t.row, t.pan, t.tilt,
                        t.centerX, t.centerY, t.tileW, t.tileH);
        }
    }
    int n = 0, ne = 0;
    double ss = 0.0, sse = 0.0;
    std::uniform_real_distribution<double> ux(0.0, 1.0);
    for (int i = 0; i < 400; ++i) {
        // Click somewhere inside the area covered by tiles
        const PanoramaTileMeta &t = m.tiles[static_cast<int>(ux(rng) * m.tiles.size()) % m.tiles.size()];
        const double fx = ux(rng) - 0.5, fy = ux(rng) - 0.5; // offset within that tile
        const double px = t.centerX + fx * t.tileW;
        const double py = t.centerY + fy * t.tileH;
        if (px < 0 || py < 0 || px >= m.width || py >= m.height) {
            continue;
        }
        // Tile that dominates the blend at this pixel = nearest center
        const PanoramaTileMeta *best = nullptr;
        double bd = 1e300;
        for (const PanoramaTileMeta &q : m.tiles) {
            const double d = std::hypot((q.centerX - px) / q.tileW, (q.centerY - py) / q.tileH);
            if (d < bd) {
                bd = d;
                best = &q;
            }
        }
        const Pinhole cam = ptz.cameraAt(PtzPose{best->pan, best->tilt, cfg.scanZoom, true});
        const double cx = (px - (best->centerX - 0.5 * best->tileW)) / best->tileW * cam.width;
        const double cy = (py - (best->centerY - 0.5 * best->tileH)) / best->tileH * cam.height;
        const V3 world = scene.hit(cam.pos, cam.rayDir(cx, cy));
        double tp, tt, mp, mt;
        ptz.anglesToCenter(world, tp, tt);
        if (std::abs(tp) > 0.98 || std::abs(tt) > 0.98) {
            continue; // the camera cannot reach it: clamping is the right answer there
        }
        if (!PanoramaMapper::pixelToPanTilt(m, px, py, mp, mt)) {
            continue;
        }
        const double err = std::hypot((mp - tp) / fovPan, (mt - tt) / fovTilt);
        if (g_verb && i < 25) {
            std::printf("    click %.0f,%.0f tile c%d r%d off %.2f,%.2f truth %.3f,%.3f mapped %.3f,%.3f err %.1f%%\n", px, py,
                        best->col, best->row, (px - best->centerX) / best->tileW, (py - best->centerY) / best->tileH, tp,
                        tt, mp, mt, err * 100);
        }
        ss += err * err;
        e.max = std::max(e.max, err);
        ++n;
        const double off = std::max(std::abs((px - best->centerX) / best->tileW), std::abs((py - best->centerY) / best->tileH));
        if (off > 0.25) {
            sse += err * err;
            ++ne;
        }
    }
    e.rms = n ? std::sqrt(ss / n) : 1.0;
    e.edgeRms = ne ? std::sqrt(sse / ne) : 0.0;
    return e;
}

void testPanoramaClickRegression()
{
    // Regression for "clicking on the panorama does not center the camera there".
    // Cause: the pixel <-> pan/tilt scale of the panorama came from the stitching layout.
    // When neighbouring tiles did not overlap (the default 5x3 scan over +-0.85 on a PTZ
    // with ~340 deg of pan), the registration accepted look-alike texture as overlap (or
    // fell back to a fixed 72% step), compressing the layout, so any click away from a
    // tile center was scaled wrong (simulated: 9.4% rms / 23.5% max of the FOV).
    SimPtz wide;
    wide.mountYaw = 0.0;
    wide.mountPitch = 0.0;
    wide.mountRoll = 0.0;
    wide.pos = V3{0.0, 0.0, 0.0};
    const double fovPanA = 1.0 / std::abs(wide.truePanGain(0.0));
    const double fovTiltA = 1.0 / std::abs(wide.trueTiltGain(0.0));

    // A1: no FOV information -> the result must be flagged as approximate
    PanoramaScanSettings a;
    PanoramaMeta metaA;
    const PanoErr ea = panoramaClickError(wide, a, fovPanA, fovTiltA, &metaA);
    CHECK(metaA.scaleSource == QStringLiteral("assumed"));

    // A2: same scan with the field of view measured by the FOV calibrator (phase
    // correlation on simulated frames, not the simulator truth)
    {
        Scene scene;
        scene.ledOn = false;
        std::mt19937 rng(4);
        SimPtz probe = wide;
        probe.positionNoise = 0.0;
        refcam::FovCalibrationParams fp;
        fp.zooms = {0.0};
        refcam::FovCalibrator cal(fp);
        const refcam::PtzStep st = runProcess(cal, probe, scene, rng);
        CHECK(st.kind == refcam::PtzStep::Kind::Done);
        a.panGain = cal.model().panGain(0.0);
        a.tiltGain = cal.model().tiltGain(0.0);
        int measuredRows = 0;
        // pan gain at each row's tilt (what PanoramaScanner measures before scanning)
        for (int r = 0; r < a.rows; ++r) {
            const double rowTilt = a.tiltMax - (a.rows > 1 ? static_cast<double>(r) / (a.rows - 1) : 0.5) * (a.tiltMax - a.tiltMin);
            refcam::FovCalibrationParams rp;
            rp.zooms = {0.0};
            rp.measureTilt = false;
            probe.state = PtzPose{0.0, rowTilt, 0.0, true};
            refcam::FovCalibrator rc(rp);
            // Looking steeply at the ceiling the pan motion is mostly a rotation: that row
            // may fail; the builder completes it with the cos(elevation) model.
            const refcam::PtzStep rs = runProcess(rc, probe, scene, rng);
            measuredRows += (rs.kind == refcam::PtzStep::Kind::Done) ? 1 : 0;
            if (g_verb) {
                std::printf("    row %d tilt %.2f: pan gain %.3f (center %.3f) %s\n", r, rowTilt, rc.measuredPanGain(), a.panGain, rs.message.c_str());
                for (const std::string &l : rc.log()) std::printf("      %s\n", l.c_str());
            }
            a.rowPanGains.push_back(rs.kind == refcam::PtzStep::Kind::Done ? rc.measuredPanGain() : 0.0);
        }
        CHECK(measuredRows >= 2);
    }
    PanoramaMeta metaA2;
    const PanoErr ea2 = panoramaClickError(wide, a, fovPanA, fovTiltA, &metaA2);
    CHECK(metaA2.scaleSource == QStringLiteral("measured"));
    CHECK(metaA2.tiltRadPerUnit > 0.0);
    // Recovered spherical model vs simulator truth (45 deg per tilt unit)
    CHECK(std::abs(metaA2.tiltRadPerUnit / (45.0 * 3.14159265358979 / 180.0) - 1.0) < 0.15);
    // Round trip through the measured-scale mapping
    {
        double p = 0.0, t = 0.0, x = 0.0, y = 0.0;
        CHECK(PanoramaMapper::pixelToPanTilt(metaA2, metaA2.width * 0.37, metaA2.height * 0.61, p, t));
        CHECK(PanoramaMapper::panTiltToPixel(metaA2, p, t, x, y));
        CHECK(std::abs(x - metaA2.width * 0.37) < 1.0 && std::abs(y - metaA2.height * 0.61) < 1.0);
    }
    // Without the per-row gains (single FOV measurement) the local linear model is used
    PanoramaScanSettings a3 = a;
    a3.rowPanGains.clear();
    const PanoErr ea3 = panoramaClickError(wide, a3, fovPanA, fovTiltA, nullptr);

    // B: small pan range per unit (overlapping tiles), registration alone is enough
    SimPtz narrow = wide;
    narrow.panDegPerUnit = 60.0;
    narrow.tiltDegPerUnit = 30.0;
    PanoramaScanSettings b;
    b.tiltMin = -0.45;
    b.tiltMax = 0.45;
    PanoramaMeta metaB;
    const PanoErr eb = panoramaClickError(narrow, b, 1.0 / std::abs(narrow.truePanGain(0.0)),
                                          1.0 / std::abs(narrow.trueTiltGain(0.0)), &metaB);
    CHECK(metaB.scaleSource == QStringLiteral("registration"));

    // C: 5x5 overlapping scan reaching +-38 deg of tilt
    SimPtz tall = narrow;
    tall.tiltDegPerUnit = 45.0;
    PanoramaScanSettings c;
    c.rows = 5;
    const PanoErr ec = panoramaClickError(tall, c, 1.0 / std::abs(tall.truePanGain(0.0)),
                                          1.0 / std::abs(tall.trueTiltGain(0.0)), nullptr);

    std::printf("  panorama, tiles without overlap, FOV unknown : rms %.1f%% max %.1f%% of FOV (flagged '%s')\n",
                ea.rms * 100.0, ea.max * 100.0, metaA.scaleSource.toUtf8().constData());
    std::printf("  panorama, tiles without overlap, FOV measured: rms %.1f%% max %.1f%% of FOV\n", ea2.rms * 100.0,
                ea2.max * 100.0);
    std::printf("  panorama, tiles without overlap, FOV measured at the horizon only: rms %.1f%% max %.1f%% of FOV\n",
                ea3.rms * 100.0, ea3.max * 100.0);
    std::printf("  panorama, overlapping 5x3                    : rms %.1f%% max %.1f%% of FOV\n", eb.rms * 100.0,
                eb.max * 100.0);
    std::printf("  panorama, overlapping 5x5, tilt +-38 deg     : rms %.1f%% max %.1f%% of FOV\n", ec.rms * 100.0,
                ec.max * 100.0);
    CHECK(ea2.rms < 0.02);
    CHECK(ea2.max < 0.05);
    CHECK(ea3.rms < ea.rms);
    CHECK(eb.rms < 0.02);
    CHECK(ec.rms < 0.03);
}


} // namespace

int runExtraTests(bool verbose)
{
    g_verb = verbose;
    g_fail = 0;
    std::printf("  [panorama click regression]\n");
    testPanoramaClickRegression();
    return g_fail;
}
