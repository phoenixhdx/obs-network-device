// Reference-camera / PTZ calibration tests. Everything runs against the simulator in
// tests/sim (no camera, no OBS): synthetic frames go through the real blob detector,
// phase correlation, FOV calibration, visual servoing and model fitting code.

#include "refcam/fov-model.hpp"
#include "refcam/image-ops.hpp"
#include "refcam/mapping-model.hpp"
#include "refcam/ptz-process.hpp"
#include "refcam/ptz-selection.hpp"
#include "refcam/view-geometry.hpp"
#include "sim/ptz-sim.hpp"

#include "test-extras.hpp"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace netdev;
using namespace netdev::refcam;
using namespace netdev::sim;

namespace {

int g_failures = 0;
bool g_verbose = false;

void check(bool cond, const char *expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

// Standard rig used by most tests ------------------------------------------------------

struct Rig {
    Scene scene;
    Pinhole ref;
    SimPtz ptz;
    std::mt19937 rng{12345};

    Rig()
    {
        ref.width = 640;
        ref.height = 360;
        ref.hfovDeg = 90.0;
        ref.k1 = -0.08;
        ref.pos = V3{0.0, 0.0, 0.0};
        ref.R = yawDeg(-2.0) * pitchDeg(-4.0);
        scene.ledOn = false;
    }

    GrayFrame refFrame() { return render(ref, scene, rng, 2.0, true); }

    // Truth: pan/tilt that centers the point seen at (u, v) when it lies at `depth`.
    void truth(double u, double v, double depth, double &pan, double &tilt) const
    {
        ptz.anglesToCenter(pointOnRay(ref, u, v, depth), pan, tilt);
    }
};

FovModel runFovCalibration(Rig &rig, DriveStats *stats = nullptr)
{
    rig.scene.ledOn = false;
    rig.ptz.state = PtzPose{0.0, 0.0, 0.0, true};
    FovCalibrationParams p;
    FovCalibrator cal(p);
    const PtzStep st = runProcess(cal, rig.ptz, rig.scene, rig.rng, 600, stats);
    if (g_verbose) {
        for (const std::string &l : cal.log()) {
            std::printf("    fov: %s\n", l.c_str());
        }
    }
    CHECK(st.kind == PtzStep::Kind::Done);
    return cal.model();
}

// Calibrates N points with LED targets at `depth` using the real servo; returns points.
std::vector<CalPoint> collectPoints(Rig &rig, const FovModel &fov, const std::vector<Vec2> &targets, double depth,
                                    int layer, int *servoFailures = nullptr, double *maxServoErr = nullptr)
{
    std::vector<CalPoint> pts;
    std::uniform_real_distribution<double> jog(-0.3, 0.3);
    for (const Vec2 &t : targets) {
        rig.scene.ledOn = true;
        rig.scene.led = pointOnRay(rig.ref, t.x, t.y, depth);

        // 1) detect the LED in the reference image
        const BlobResult rb = detectBrightBlob(rig.refFrame(), BlobParams());
        CHECK(rb.found && !rb.ambiguous);
        if (!rb.found) {
            continue;
        }

        // 2) PTZ starting point: predicted by the partial calibration when possible,
        //    otherwise a rough manual aim (truth +- ~25% of the view, like a technician jog).
        CalPoint cp;
        cp.u = rb.x;
        cp.v = rb.y;
        cp.layer = layer;
        PairCalibration partial;
        partial.points = pts;
        RefPtzMapping map;
        double sp = 0.0, stl = 0.0;
        bool predicted = false;
        const auto manualAim = [&]() {
            double tp, tt;
            rig.ptz.anglesToCenter(rig.scene.led, tp, tt);
            sp = tp + jog(rig.rng) * fov.hfovUnits(0.0);
            stl = tt + jog(rig.rng) * fov.vfovUnits(0.0);
        };
        if (canPredictFromPartial(pts) && map.fit(partial, &fov) && map.refToPtz(cp.u, cp.v, 0.0, sp, stl)) {
            predicted = true;
        } else {
            manualAim();
        }
        rig.ptz.moveTo(PtzPose{sp, stl, 0.0, true}, rig.rng);

        ServoParams sp2;
        sp2.zoom = 0.0;
        VisualServo servo(fov, sp2);
        PtzStep st = runProcess(servo, rig.ptz, rig.scene, rig.rng);
        if (st.kind != PtzStep::Kind::Done && predicted) {
            // Prediction missed the target: the technician jogs the PTZ and retries.
            if (g_verbose) {
                std::printf("    prediction missed, manual retry\n");
            }
            manualAim();
            rig.ptz.moveTo(PtzPose{sp, stl, 0.0, true}, rig.rng);
            st = runProcess(servo, rig.ptz, rig.scene, rig.rng);
        }
        if (st.kind != PtzStep::Kind::Done) {
            if (servoFailures) {
                ++*servoFailures;
            }
            if (g_verbose) {
                std::printf("    servo failed (%s): %s\n", predicted ? "predicted" : "manual", st.message.c_str());
            }
            continue;
        }
        if (maxServoErr) {
            double tp, tt;
            rig.ptz.anglesToCenter(rig.scene.led, tp, tt);
            const double e = std::hypot((servo.result().pan - tp) / fov.hfovUnits(0.0),
                                        (servo.result().tilt - tt) / fov.vfovUnits(0.0));
            *maxServoErr = std::max(*maxServoErr, e);
        }
        cp.pan = servo.result().pan;
        cp.tilt = servo.result().tilt;
        cp.zoom = servo.result().zoom;
        pts.push_back(cp);
    }
    rig.scene.ledOn = false;
    return pts;
}

std::vector<Vec2> gridTargets(int nx, int ny, double lo, double hi, std::mt19937 &rng)
{
    std::uniform_real_distribution<double> j(-0.03, 0.03);
    std::vector<Vec2> out;
    for (int y = 0; y < ny; ++y) {
        for (int x = 0; x < nx; ++x) {
            const double u = lo + (hi - lo) * (nx > 1 ? static_cast<double>(x) / (nx - 1) : 0.5);
            const double v = lo + (hi - lo) * (ny > 1 ? static_cast<double>(y) / (ny - 1) : 0.5);
            out.push_back(Vec2{u + j(rng), v + j(rng)});
        }
    }
    return out;
}

// Error statistics of a fitted mapping against the simulator truth, at a given depth,
// as a fraction of the PTZ wide field of view.
struct ErrStats {
    double rms = 0.0;
    double max = 0.0;
};

ErrStats evalMapping(const Rig &rig, const RefPtzMapping &map, const FovModel &fov, double depth, double lo, double hi,
                     double blend = 0.0)
{
    ErrStats s;
    int n = 0;
    double ss = 0.0;
    for (int i = 0; i <= 10; ++i) {
        for (int j = 0; j <= 10; ++j) {
            const double u = lo + (hi - lo) * i / 10.0;
            const double v = lo + (hi - lo) * j / 10.0;
            double tp, tt, mp, mt;
            rig.truth(u, v, depth, tp, tt);
            if (!map.refToPtz(u, v, blend, mp, mt)) {
                continue;
            }
            const double e = std::hypot((mp - tp) / fov.hfovUnits(0.0), (mt - tt) / fov.vfovUnits(0.0));
            ss += e * e;
            s.max = std::max(s.max, e);
            ++n;
        }
    }
    s.rms = n ? std::sqrt(ss / n) : 1.0;
    return s;
}

// --------------------------------------------------------------------------------------

void testBlobDetection()
{
    Rig rig;
    rig.scene.ledOn = true;
    rig.scene.led = pointOnRay(rig.ref, 0.31, 0.62, 5.0);
    double lx, ly;
    rig.ref.project(rig.scene.led, lx, ly);

    // Single LED
    BlobResult r = detectBrightBlob(rig.refFrame(), BlobParams());
    CHECK(r.found);
    CHECK(!r.ambiguous);
    CHECK(std::abs(r.x * rig.ref.width - lx) < 0.6);
    CHECK(std::abs(r.y * rig.ref.height - ly) < 0.6);

    // No LED
    rig.scene.ledOn = false;
    r = detectBrightBlob(rig.refFrame(), BlobParams());
    CHECK(!r.found);

    // Dim LED below the absolute floor is ignored
    rig.scene.ledOn = true;
    rig.scene.ledBrightness = 0.15;
    r = detectBrightBlob(rig.refFrame(), BlobParams());
    CHECK(!r.found);
    rig.scene.ledBrightness = 1.0;

    // A big lamp (window) is rejected by size; the LED is still found
    rig.scene.lampOn = true;
    rig.scene.lamp = pointOnRay(rig.ref, 0.75, 0.25, 8.99);
    rig.scene.lampRadius = 0.6;
    r = detectBrightBlob(rig.refFrame(), BlobParams());
    CHECK(r.found);
    CHECK(!r.ambiguous);
    CHECK(std::abs(r.x * rig.ref.width - lx) < 0.6);

    // A small lamp of similar strength -> ambiguous; background subtraction resolves it
    rig.scene.lampRadius = 0.035;
    rig.scene.lamp = pointOnRay(rig.ref, 0.75, 0.25, 8.99);
    r = detectBrightBlob(rig.refFrame(), BlobParams());
    if (g_verbose) {
        std::printf("  small lamp: found %d ambiguous %d candidates %d\n", r.found, r.ambiguous, r.candidates);
    }
    CHECK(r.found);
    CHECK(r.ambiguous);
    rig.scene.ledOn = false;
    const GrayFrame bg = rig.refFrame();
    rig.scene.ledOn = true;
    r = detectBrightBlob(rig.refFrame(), BlobParams(), &bg);
    CHECK(r.found);
    CHECK(!r.ambiguous);
    CHECK(std::abs(r.x * rig.ref.width - lx) < 0.8);
    rig.scene.lampOn = false;

    // Infrared LED is invisible to a PTZ in day mode, visible in night mode
    rig.scene.ledInfrared = true;
    rig.ptz.seesIr = false;
    double p, t;
    rig.ptz.anglesToCenter(rig.scene.led, p, t);
    rig.ptz.state = PtzPose{p, t, 0.0, true};
    CHECK(!detectBrightBlob(rig.ptz.capture(rig.scene, rig.rng), BlobParams()).found);
    rig.ptz.seesIr = true;
    r = detectBrightBlob(rig.ptz.capture(rig.scene, rig.rng), BlobParams());
    CHECK(r.found);
    CHECK(std::abs(r.x - 0.5) < 0.01 && std::abs(r.y - 0.5) < 0.01);
    rig.scene.ledInfrared = false;

    // Stability: 4 consistent detections -> stable; a jump resets it
    BlobStabilizer stab(4, 0.004);
    for (int i = 0; i < 4; ++i) {
        stab.push(detectBrightBlob(rig.refFrame(), BlobParams()));
    }
    CHECK(stab.isStable());
    BlobResult moved = detectBrightBlob(rig.refFrame(), BlobParams());
    moved.x += 0.05;
    stab.push(moved);
    CHECK(!stab.isStable());
    BlobResult lost;
    stab.push(lost);
    CHECK(!stab.isStable());
}

void testPhaseCorrelation()
{
    Rig rig;
    rig.ptz.state = PtzPose{0.0, 0.0, 0.3, true};
    const GrayFrame a = rig.ptz.capture(rig.scene, rig.rng);
    rig.ptz.positionNoise = 0.0;
    const double dPan = 0.012;
    rig.ptz.moveTo(PtzPose{dPan, 0.0, 0.3, true}, rig.rng);
    const GrayFrame b = rig.ptz.capture(rig.scene, rig.rng);
    const ShiftResult s = phaseCorrelate(a, b);
    CHECK(s.ok);
    const double expected = rig.ptz.truePanGain(0.3) * dPan * rig.ptz.width;
    if (g_verbose) {
        std::printf("  phase correlation: dx %.2f px (expected %.2f), dy %.2f, response %.3f\n", s.dx, expected, s.dy,
                    s.response);
    }
    CHECK(std::abs(s.dx - expected) < 0.04 * std::abs(expected) + 0.5);
    CHECK(std::abs(s.dy) < 2.5);

    // Unrelated images: low response
    rig.ptz.moveTo(PtzPose{0.6, 0.3, 0.3, true}, rig.rng);
    const GrayFrame c = rig.ptz.capture(rig.scene, rig.rng);
    const ShiftResult u = phaseCorrelate(a, c);
    CHECK(u.response < s.response * 0.5);
}

void testFovCalibrationAndServo()
{
    Rig rig;
    DriveStats st;
    const FovModel fov = runFovCalibration(rig, &st);
    CHECK(fov.isValid());
    CHECK(fov.samples().size() == 5);
    double worst = 0.0;
    for (const FovSample &s : fov.samples()) {
        const double ep = std::abs(s.panGain / rig.ptz.truePanGain(s.zoom) - 1.0);
        const double et = std::abs(s.tiltGain / rig.ptz.trueTiltGain(s.zoom) - 1.0);
        worst = std::max({worst, ep, et});
        if (g_verbose) {
            std::printf("  FOV zoom %.2f: pan gain %.3f (true %.3f), tilt gain %.3f (true %.3f)\n", s.zoom, s.panGain,
                        rig.ptz.truePanGain(s.zoom), s.tiltGain, rig.ptz.trueTiltGain(s.zoom));
        }
    }
    std::printf("  FOV calibration: worst gain error %.1f%% over 5 zooms (%d moves, %d frames)\n", worst * 100.0,
                st.moves, st.captures);
    CHECK(worst < 0.05);
    // Signs: pan right moves content left, tilt up moves content down
    CHECK(fov.panGain(0.0) < 0.0);
    CHECK(fov.tiltGain(0.0) > 0.0);
    // Interpolated zoom between samples
    const double mid = fov.panGain(0.6);
    CHECK(std::abs(mid / rig.ptz.truePanGain(0.6) - 1.0) < 0.08);
    // zoomForSpan inverts hfovUnits
    const double z = fov.zoomForSpan(fov.hfovUnits(0.42), 0.0);
    CHECK(std::abs(z - 0.42) < 0.01);

    // Servo from a 30% offset, with deliberately wrong gains (x1.6) -> secant correction
    FovModel wrong({FovSample{0.0, fov.panGain(0.0) * 1.6, fov.tiltGain(0.0) * 0.7}});
    rig.scene.ledOn = true;
    rig.scene.led = V3{0.8, 0.5, 5.0};
    double tp, tt;
    rig.ptz.anglesToCenter(rig.scene.led, tp, tt);
    rig.ptz.state = PtzPose{tp + 0.3 * fov.hfovUnits(0), tt - 0.25 * fov.vfovUnits(0), 0.0, true};
    ServoParams sp;
    VisualServo servo(wrong, sp);
    DriveStats ss;
    const PtzStep r = runProcess(servo, rig.ptz, rig.scene, rig.rng, 200, &ss);
    CHECK(r.kind == PtzStep::Kind::Done);
    CHECK(servo.converged());
    const double err = std::hypot((servo.result().pan - tp) / fov.hfovUnits(0), (servo.result().tilt - tt) / fov.vfovUnits(0));
    std::printf("  servo with 60%% gain error: converged in %d moves, final error %.2f%% of FOV\n", servo.iterations(),
                err * 100.0);
    CHECK(err < 0.02);

    // Target outside the view -> clean failure, not an endless loop
    rig.ptz.state = PtzPose{tp + 1.5 * fov.hfovUnits(0), tt, 0.0, true};
    VisualServo lost(fov, sp);
    const PtzStep r2 = runProcess(lost, rig.ptz, rig.scene, rig.rng, 200);
    CHECK(r2.kind == PtzStep::Kind::Failed);

    // Manual mode helper: click on the LED in the PTZ view centers it in one move
    rig.ptz.positionNoise = 0.0;
    rig.ptz.state = PtzPose{tp + 0.2 * fov.hfovUnits(0), tt + 0.1 * fov.vfovUnits(0), 0.0, true};
    const BlobResult b = detectBrightBlob(rig.ptz.capture(rig.scene, rig.rng), BlobParams());
    CHECK(b.found);
    rig.ptz.moveTo(centerOnImagePoint(rig.ptz.state, b.x, b.y, fov), rig.rng);
    const BlobResult b2 = detectBrightBlob(rig.ptz.capture(rig.scene, rig.rng), BlobParams());
    CHECK(b2.found && std::abs(b2.x - 0.5) < 0.02 && std::abs(b2.y - 0.5) < 0.02);
}

void testCalibrationEndToEnd()
{
    Rig rig;
    const FovModel fov = runFovCalibration(rig);
    CHECK(fov.isValid());

    // 12 LED positions at 5 m, spread over the reference image
    const std::vector<Vec2> targets = gridTargets(4, 3, 0.10, 0.90, rig.rng);
    int servoFails = 0;
    double maxServoErr = 0.0;
    const std::vector<CalPoint> pts = collectPoints(rig, fov, targets, 5.0, 0, &servoFails, &maxServoErr);
    CHECK(servoFails == 0);
    CHECK(pts.size() == targets.size());
    std::printf("  calibration: %zu points collected, worst servo error %.2f%% of FOV\n", pts.size(), maxServoErr * 100.0);

    PairCalibration cal;
    cal.points = pts;
    RefPtzMapping map;
    CHECK(map.fit(cal, &fov));
    const FitReport &rep = map.report(0);
    CHECK(rep.ok);
    CHECK(rep.inliers == static_cast<int>(pts.size()));

    const ErrStats at5 = evalMapping(rig, map, fov, 5.0, 0.12, 0.88);
    const ErrStats at3 = evalMapping(rig, map, fov, 3.0, 0.12, 0.88);
    const ErrStats at9 = evalMapping(rig, map, fov, 8.5, 0.12, 0.88);
    std::printf("  model %s: LOO rms %.2f%%; click error at calibrated depth 5 m: rms %.2f%% max %.2f%% of FOV\n",
                modelKindName(rep.kind), rep.looRms * 100.0, at5.rms * 100.0, at5.max * 100.0);
    std::printf("  parallax: same model at 3 m rms %.2f%% max %.2f%%, at 8.5 m rms %.2f%% max %.2f%% of FOV\n",
                at3.rms * 100.0, at3.max * 100.0, at9.rms * 100.0, at9.max * 100.0);
    CHECK(at5.rms < 0.02);
    CHECK(at5.max < 0.04);
    CHECK(at3.rms > at5.rms); // parallax is real and documented

    // Inverse mapping round trip and agreement with the truth projection
    double worstInv = 0.0;
    for (int i = 0; i < 20; ++i) {
        const double u = 0.15 + 0.7 * ((i * 7) % 20) / 19.0;
        const double v = 0.15 + 0.7 * ((i * 13) % 20) / 19.0;
        double p, t, u2, v2;
        CHECK(map.refToPtz(u, v, 0.0, p, t));
        CHECK(map.ptzToRef(p, t, 0.0, u2, v2));
        worstInv = std::max(worstInv, std::hypot(u2 - u, v2 - v));
    }
    CHECK(worstInv < 1e-4);

    // Aim overlay: center of the polygon ~ where the PTZ optical axis hits the 5 m plane
    double tp, tt;
    rig.truth(0.6, 0.4, 5.0, tp, tt);
    const PtzPose pose{tp, tt, 0.5, true};
    const std::vector<Vec2> poly = map.aimPolygon(pose, fov, 0.0, 4);
    CHECK(poly.size() == 16);
    double cu = 0.0, cv = 0.0;
    for (const Vec2 &q : poly) {
        cu += q.x / poly.size();
        cv += q.y / poly.size();
    }
    CHECK(std::abs(cu - 0.6) < 0.02 && std::abs(cv - 0.4) < 0.02);
    // Its width in the reference image matches the true PTZ view footprint at 5 m
    {
        const Pinhole cam = rig.ptz.cameraAt(pose);
        const V3 left = cam.pos + cam.rayDir(0.0, cam.height * 0.5) * (5.0 - cam.pos.z) * (1.0 / cam.rayDir(0.0, cam.height * 0.5).z);
        const V3 right = cam.pos + cam.rayDir(cam.width, cam.height * 0.5) * (5.0 - cam.pos.z) * (1.0 / cam.rayDir(cam.width, cam.height * 0.5).z);
        double lx, ly, rx, ry;
        rig.ref.project(left, lx, ly);
        rig.ref.project(right, rx, ry);
        const double trueW = (rx - lx) / rig.ref.width;
        double minU = 1e9, maxU = -1e9;
        for (const Vec2 &q : poly) {
            minU = std::min(minU, q.x);
            maxU = std::max(maxU, q.x);
        }
        const double polyW = maxU - minU;
        std::printf("  aim overlay at zoom 0.5: width %.3f vs true %.3f of the reference image\n", polyW, trueW);
        CHECK(std::abs(polyW / trueW - 1.0) < 0.08);
    }

    // Box -> zoom: a box equal to the PTZ footprint at zoom z should give zoom ~ z
    for (double zTrue : {0.3, 0.6, 0.9}) {
        const Pinhole cam = rig.ptz.cameraAt(PtzPose{tp, tt, zTrue, true});
        double minU = 1e9, maxU = -1e9, minV = 1e9, maxV = -1e9;
        for (int k = 0; k <= 8; ++k) {
            const double fx = cam.width * k / 8.0;
            const double fy = cam.height * k / 8.0;
            const double xs[4] = {fx, fx, 0.0, static_cast<double>(cam.width)};
            const double ys[4] = {0.0, static_cast<double>(cam.height), fy, fy};
            for (int e = 0; e < 4; ++e) {
                const V3 d = cam.rayDir(xs[e], ys[e]);
                const V3 w = cam.pos + d * ((5.0 - cam.pos.z) / d.z);
                double px, py;
                rig.ref.project(w, px, py);
                minU = std::min(minU, px / rig.ref.width);
                maxU = std::max(maxU, px / rig.ref.width);
                minV = std::min(minV, py / rig.ref.height);
                maxV = std::max(maxV, py / rig.ref.height);
            }
        }
        PtzPose out;
        bool zoomValid = false;
        CHECK(map.boxToPtz(Vec2{minU, minV}, Vec2{maxU, maxV}, &fov, 0.0, 0.0, 0.0, 1.0, out, zoomValid));
        CHECK(zoomValid);
        const double magTrue = std::tan(rig.ptz.hfovDeg(0) * 3.14159265 / 360) / std::tan(rig.ptz.hfovDeg(zTrue) * 3.14159265 / 360);
        const double magOut = std::tan(rig.ptz.hfovDeg(0) * 3.14159265 / 360) / std::tan(rig.ptz.hfovDeg(out.zoom) * 3.14159265 / 360);
        std::printf("  box->zoom: true zoom %.2f -> %.3f (magnification %.2fx vs %.2fx), center error %.2f%% of FOV\n",
                    zTrue, out.zoom, magOut, magTrue,
                    100.0 * std::hypot((out.pan - tp) / fov.hfovUnits(0), (out.tilt - tt) / fov.vfovUnits(0)));
        CHECK(std::abs(magOut / magTrue - 1.0) < 0.12);
    }

    // Coverage
    const Coverage cov = computeCoverage(pts, 4);
    CHECK(cov.cellsCovered >= 10);
    CHECK(cov.hullArea > 0.5);
}

void testOutliersAndModels()
{
    Rig rig;
    rig.ptz.positionNoise = 0.0;
    FovModel fov({FovSample{0.0, rig.ptz.truePanGain(0.0), rig.ptz.trueTiltGain(0.0)},
                  FovSample{1.0, rig.ptz.truePanGain(1.0), rig.ptz.trueTiltGain(1.0)}});
    // Exact correspondences at 5 m (truth), 10 points
    PairCalibration cal;
    std::mt19937 rng(3);
    for (const Vec2 &t : gridTargets(5, 2, 0.1, 0.9, rng)) {
        CalPoint cp;
        cp.u = t.x;
        cp.v = t.y;
        rig.truth(t.x, t.y, 5.0, cp.pan, cp.tilt);
        cal.points.push_back(cp);
    }
    // One gross outlier (PTZ centered on a reflection)
    cal.points[3].pan += 0.6 * fov.hfovUnits(0.0);
    RefPtzMapping map;
    CHECK(map.fit(cal, &fov));
    const FitReport &rep = map.report(0);
    CHECK(rep.ok);
    int outliers = 0;
    for (const PointReport &p : rep.points) {
        if (!p.inlier) {
            ++outliers;
            CHECK(p.index == 3);
        }
    }
    CHECK(outliers == 1);
    std::printf("  outlier rejection: point #4 rejected (error %.0f%% of FOV), model %s, LOO rms %.2f%%\n",
                rep.points[3].residual * 100.0, modelKindName(rep.kind), rep.looRms * 100.0);
    // Disabling the bad point gives the same clean model
    cal.points[3].enabled = false;
    RefPtzMapping map2;
    CHECK(map2.fit(cal, &fov));
    CHECK(map2.report(0).inliers == 9);

    // Each explicit model kind fits (poly3 needs >= 11 points and falls back to poly2)
    for (ModelKind k : {ModelKind::Affine, ModelKind::Poly2, ModelKind::Poly3, ModelKind::ThinPlate}) {
        PairCalibration c2 = cal;
        c2.kind = k;
        RefPtzMapping m;
        CHECK(m.fit(c2, &fov));
        CHECK(m.report(0).ok);
    }
    CHECK(modelKindFromName(modelKindName(ModelKind::ThinPlate)) == ModelKind::ThinPlate);

    // Too few points
    PairCalibration few;
    few.points.assign(cal.points.begin(), cal.points.begin() + 2);
    RefPtzMapping m3;
    CHECK(!m3.fit(few, &fov));
}

void testTwoDepthLayers()
{
    Rig rig;
    rig.ptz.positionNoise = 0.0;
    FovModel fov({FovSample{0.0, rig.ptz.truePanGain(0.0), rig.ptz.trueTiltGain(0.0)}});
    PairCalibration cal;
    std::mt19937 rng(5);
    for (const Vec2 &t : gridTargets(3, 3, 0.15, 0.85, rng)) {
        CalPoint near;
        near.u = t.x;
        near.v = t.y;
        near.layer = 1;
        rig.truth(t.x, t.y, 3.0, near.pan, near.tilt);
        cal.points.push_back(near);
        CalPoint far = near;
        far.layer = 0;
        rig.truth(t.x, t.y, 7.0, far.pan, far.tilt);
        cal.points.push_back(far);
    }
    RefPtzMapping map;
    CHECK(map.fit(cal, &fov));
    CHECK(map.hasTwoLayers());
    const ErrStats e7 = evalMapping(rig, map, fov, 7.0, 0.2, 0.8, 0.0);
    const ErrStats e3 = evalMapping(rig, map, fov, 3.0, 0.2, 0.8, 1.0);
    const ErrStats e3wrong = evalMapping(rig, map, fov, 3.0, 0.2, 0.8, 0.0);
    std::printf("  two layers: 7 m rms %.2f%%, 3 m rms %.2f%% (3 m with the 7 m layer: %.2f%%)\n", e7.rms * 100.0,
                e3.rms * 100.0, e3wrong.rms * 100.0);
    CHECK(e7.rms < 0.02);
    CHECK(e3.rms < 0.02);
    CHECK(e3wrong.rms > 2.0 * e3.rms);
    double u, v, p, t;
    CHECK(map.refToPtz(0.4, 0.6, 0.5, p, t));
    CHECK(map.ptzToRef(p, t, 0.5, u, v));
    CHECK(std::abs(u - 0.4) < 1e-4 && std::abs(v - 0.6) < 1e-4);
}

void testPtzSelection()
{
    SelectionInput in;
    in.ptzs = {PtzCandidate{"a", {"srcA"}, true, true}, PtzCandidate{"b", {"srcB"}, true, true},
               PtzCandidate{"c", {"srcC", "ndiC"}, true, true}};
    in.selected = 0;

    SelectionResult r = choosePtzForClick(in);
    CHECK(r.index == 0 && !r.switched);

    // Avoid program: selected one is live -> preview one is chosen
    in.avoidProgram = true;
    in.programSources = {"srcA"};
    in.previewSources = {"ndiC"};
    r = choosePtzForClick(in);
    CHECK(r.index == 2 && r.switched && r.warning == SelectionWarning::SwitchedFromProgram);

    // Without preview info -> next in order not on program
    in.previewSources.clear();
    r = choosePtzForClick(in);
    CHECK(r.index == 1);

    // Selected not live -> unchanged
    in.selected = 1;
    r = choosePtzForClick(in);
    CHECK(r.index == 1 && !r.switched);

    // All live -> nothing moves, warning
    in.selected = 0;
    in.programSources = {"srcA", "srcB", "ndiC"};
    r = choosePtzForClick(in);
    CHECK(r.index == -1 && r.warning == SelectionWarning::AllOnProgram);

    // Forced (Shift+click) moves the selected one anyway
    in.force = true;
    r = choosePtzForClick(in);
    CHECK(r.index == 0);
    in.force = false;

    // Uncalibrated candidates are skipped; single PTZ live -> warn
    in.programSources = {"srcA"};
    in.ptzs[1].calibrated = false;
    in.ptzs[2].online = false;
    r = choosePtzForClick(in);
    CHECK(r.index == -1 && r.warning == SelectionWarning::AllOnProgram);

    in.avoidProgram = false;
    in.selected = 1;
    r = choosePtzForClick(in);
    CHECK(r.index == -1 && r.warning == SelectionWarning::NotCalibrated);

    in.selected = 7;
    CHECK(choosePtzForClick(in).warning == SelectionWarning::NoPtz);
}

void testLetterbox()
{
    // 16:9 image in a tall widget -> bars top/bottom
    ViewRect r = letterbox(400, 600, 1920, 1080);
    CHECK(std::abs(r.w - 400) < 1e-9 && std::abs(r.h - 225) < 1e-9);
    CHECK(std::abs(r.y - 187.5) < 1e-9);
    double u, v;
    CHECK(widgetToNorm(r, 200, 300, u, v));
    CHECK(std::abs(u - 0.5) < 1e-9 && std::abs(v - 0.5) < 1e-9);
    CHECK(!widgetToNorm(r, 200, 100, u, v)); // on the bar
    // 4:3 image in a wide widget -> pillarbox
    r = letterbox(1000, 300, 640, 480, 4.0);
    CHECK(std::abs(r.h - 292) < 1e-9 && std::abs(r.w - 292 * 4.0 / 3.0) < 1e-9);
    double wx, wy;
    normToWidget(r, 0.25, 0.75, wx, wy);
    CHECK(widgetToNorm(r, wx, wy, u, v));
    CHECK(std::abs(u - 0.25) < 1e-9 && std::abs(v - 0.75) < 1e-9);
    CHECK(!letterbox(0, 100, 10, 10).valid());
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "-v") {
            g_verbose = true;
        }
    }

    std::printf("[blob detection]\n");
    testBlobDetection();
    std::printf("[phase correlation]\n");
    testPhaseCorrelation();
    std::printf("[FOV calibration + servo]\n");
    testFovCalibrationAndServo();
    std::printf("[end-to-end calibration]\n");
    testCalibrationEndToEnd();
    std::printf("[outliers / models]\n");
    testOutliersAndModels();
    std::printf("[two depth layers]\n");
    testTwoDepthLayers();
    std::printf("[PTZ selection]\n");
    testPtzSelection();
    std::printf("[letterbox]\n");
    testLetterbox();
    std::printf("[extras]\n");
    g_failures += runExtraTests(g_verbose);

    if (g_failures > 0) {
        std::fprintf(stderr, "%d test check(s) FAILED.\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("All reference-camera tests passed.\n");
    return EXIT_SUCCESS;
}
