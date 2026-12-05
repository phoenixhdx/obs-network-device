// Face selection + PTZ face tracking tests. The control loop runs against the simulator
// (tests/sim): people walking in a room are rendered into the reference camera and PTZ
// frames, a test-double engine finds them in the pixels, and the real tracker, framing,
// controller, velocity driver, session state machine and worker code drive a PTZ with
// speed/acceleration limits and stream delay. When the ONNX Runtime and the YuNet/SFace
// models are available (downloaded at configure time), they are also checked on real
// public-domain photos (tests/data/faces, see ATTRIBUTION.md).

#include "facetrack/face-decoders.hpp"
#include "facetrack/face-engine.hpp"
#include "facetrack/face-framing.hpp"
#include "facetrack/speaker-selector.hpp"
#include "facetrack/face-image.hpp"
#include "facetrack/face-track-session.hpp"
#include "facetrack/face-tracker.hpp"
#include "facetrack/face-worker.hpp"
#include "facetrack/qimage-rgb.hpp"
#include "refcam/mapping-model.hpp"
#include "sim/face-sim.hpp"

#include <QCoreApplication>
#include <QFileInfo>
#include <QImage>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace netdev;
using namespace netdev::facetrack;
using namespace netdev::sim;

namespace {

int g_failures = 0;
bool g_verbose = false;
bool g_dump = false;

void check(bool cond, const char *expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------------------
// Pure math: assignment, tracker, framing, decoders, alignment
// ---------------------------------------------------------------------------------------

void testAssignment()
{
    std::printf("[assignment] Hungarian solver\n");
    const std::vector<std::vector<double>> c = {{4, 1, 3}, {2, 0, 5}, {3, 2, 2}};
    const std::vector<int> a = solveAssignment(c, 100.0);
    CHECK(a.size() == 3);
    CHECK(a[0] == 1 && a[1] == 0 && a[2] == 2); // 1 + 2 + 2 = 5 (optimal)
    // Forbidden entries are never used; more rows than columns.
    const std::vector<std::vector<double>> c2 = {{1, 100}, {100, 100}, {0.5, 2}};
    const std::vector<int> b = solveAssignment(c2, 100.0);
    CHECK(b[1] == -1);
    CHECK((b[0] == 0 && b[2] == 1) || (b[0] == -1 && b[2] == 0));
    CHECK(b[0] == 0 && b[2] == 1); // 1 + 2 < 0.5 + nothing for row 0
}

Embedding identityEmbedding(int id, std::mt19937 &rng, double noise)
{
    Embedding e(16, 0.0f);
    std::normal_distribution<double> n(0.0, noise);
    for (int i = 0; i < 16; ++i) {
        int v = (1 + id) & i, parity = 0;
        while (v) {
            parity ^= v & 1;
            v >>= 1;
        }
        e[static_cast<size_t>(i)] = static_cast<float>((parity ? 1.0 : -1.0) + n(rng));
    }
    l2Normalize(e);
    return e;
}

// Two faces cross (same size, boxes overlap completely at the middle). With embeddings the
// tracker keeps each identity on its own track; the trajectories are also checked.
void testTrackerCrossing()
{
    std::printf("[tracker] two faces crossing, IoU + Kalman + embeddings\n");
    std::mt19937 rng(3);
    for (int withEmb = 0; withEmb < 2; ++withEmb) {
        FaceTracker tr;
        int idA = -1, idB = -1;
        int switches = 0;
        for (int k = 0; k <= 40; ++k) {
            const double t = k * 0.1;
            const double xa = 0.2 + 0.6 * k / 40.0, xb = 0.8 - 0.6 * k / 40.0;
            std::vector<FaceObservation> obs(2);
            obs[0].det.box = Box::fromCenter(xa, 0.5, 0.1, 0.14);
            obs[1].det.box = Box::fromCenter(xb, 0.5 + 0.01 * std::sin(k), 0.1, 0.14);
            // A is the one with a slightly lower box near the crossing (ambiguous geometry).
            if (withEmb) {
                obs[0].embedding = identityEmbedding(0, rng, 0.25);
                obs[1].embedding = identityEmbedding(1, rng, 0.25);
            }
            // Shuffle the order (detectors give no order guarantees).
            if (k % 2) {
                std::swap(obs[0], obs[1]);
            }
            const std::vector<int> ids = tr.update(t, obs);
            const int ia = (k % 2) ? ids[1] : ids[0];
            const int ib = (k % 2) ? ids[0] : ids[1];
            if (k == 0) {
                idA = ia;
                idB = ib;
            } else if (ia != idA || ib != idB) {
                ++switches;
                idA = ia;
                idB = ib;
            }
        }
        std::printf("    %s embeddings: identity switches = %d\n", withEmb ? "with" : "without", switches);
        if (withEmb) {
            CHECK(switches == 0);
        }
    }

    // A face that disappears for 0.5 s (occlusion) keeps its id when it comes back nearby.
    FaceTracker tr;
    int first = -1;
    std::vector<int> ids;
    for (int k = 0; k <= 30; ++k) {
        const double t = k * 0.1;
        std::vector<FaceObservation> obs;
        if (k < 10 || k > 14) {
            FaceObservation o;
            o.det.box = Box::fromCenter(0.3 + 0.01 * k, 0.5, 0.1, 0.14);
            obs.push_back(o);
        }
        ids = tr.update(t, obs);
        if (k == 0) {
            first = ids[0];
        }
    }
    CHECK(!ids.empty() && ids[0] == first);
    // A track not seen for longer than maxCoastSec is dropped.
    tr.update(10.0, {});
    CHECK(tr.tracks().empty());

    // Camera-motion compensation: the camera pans, the face is still in the world.
    FaceTracker tc;
    FaceObservation o;
    o.det.box = Box::fromCenter(0.5, 0.5, 0.1, 0.14);
    tc.update(0.0, {o});
    tc.applyCameraMotion(-0.3, 0.0, 1.0);
    o.det.box = Box::fromCenter(0.2, 0.5, 0.1, 0.14);
    const std::vector<int> ids2 = tc.update(0.1, {o});
    CHECK(tc.tracks().size() == 1 && ids2[0] == tc.tracks()[0].id);
}

void testFraming()
{
    std::printf("[framing] close-up / medium / group, headroom, zoom from the FOV table\n");
    const double aspect = 16.0 / 9.0;
    const Box face = Box::fromCenter(0.3, 0.4, 0.05, 0.08);
    const FramingParams fp;
    const FrameTarget cu = computeFraming(FramingMode::CloseUp, {face}, aspect, aspect, fp);
    CHECK(cu.valid);
    CHECK(std::abs(face.h / cu.h - fp.closeUpFaceHeight) < 1e-9);
    // Eyes on the upper third: eye line at closeUpEyeLine of the new frame from its top.
    const double eyeY = face.y + fp.eyesInBox * face.h;
    CHECK(std::abs((eyeY - (cu.cy - 0.5 * cu.h)) / cu.h - fp.closeUpEyeLine) < 1e-9);
    CHECK(std::abs(cu.cx - face.cx()) < 1e-12);
    const FrameTarget md = computeFraming(FramingMode::Medium, {face}, aspect, aspect, fp);
    CHECK(md.h > cu.h * 2.0); // wider shot
    CHECK(md.cy > cu.cy);     // more body below the face
    // Group: every face inside the frame with margins.
    const std::vector<Box> group = {face, Box::fromCenter(0.6, 0.45, 0.05, 0.08), Box::fromCenter(0.45, 0.42, 0.05, 0.08)};
    const FrameTarget gr = computeFraming(FramingMode::Group, group, aspect, aspect, fp);
    const Box gb = frameTargetBox(gr, aspect, aspect);
    for (const Box &b : group) {
        CHECK(b.x > gb.x && b.right() < gb.right() && b.y > gb.y && b.bottom() < gb.bottom());
        CHECK(b.x - gb.x > 0.5 * b.w || gb.right() - b.right() > 0.5 * b.w);
    }
    CHECK(group[0].y - gb.y > 0.5 * group[0].h); // headroom
    // Different frame/image aspects (reference 4:3 framing a 16:9 PTZ): width conversion.
    const FrameTarget g43 = computeFraming(FramingMode::Group, group, 4.0 / 3.0, 16.0 / 9.0, fp);
    const Box b43 = frameTargetBox(g43, 16.0 / 9.0, 4.0 / 3.0);
    CHECK(std::abs(b43.w / b43.h - (16.0 / 9.0) / (4.0 / 3.0)) < 1e-9);

    // Zoom from the FOV table: framing h = 0.5 of the view -> FOV halves.
    std::vector<refcam::FovSample> s;
    for (int i = 0; i <= 4; ++i) {
        const double z = i / 4.0;
        const double mag = 1.0 + 11.0 * z;
        s.push_back(refcam::FovSample{z, -3.0 * mag, 4.0 * mag});
    }
    const refcam::FovModel fov(s);
    FrameTarget half;
    half.h = 0.5;
    half.valid = true;
    const double z = zoomForFraming(half, 0.0, fov);
    CHECK(std::abs(fov.vfovUnits(z) / fov.vfovUnits(0.0) - 0.5) < 0.01);
    half.h = 3.0; // wider than the widest view: clamped
    CHECK(zoomForFraming(half, 0.0, fov) == 0.0);
}

void testDecoders()
{
    std::printf("[decoders] YuNet / SCRFD output decoding, NMS, alignment\n");
    // YuNet: a 64x32 input, one strong prior at stride 8, cell (r=1, c=3).
    const int W = 64, H = 32;
    std::vector<std::vector<float>> bufs;
    std::vector<TensorView> outs;
    const int strides[3] = {8, 16, 32};
    const char *kinds[4] = {"cls", "obj", "bbox", "kps"};
    const int dims[4] = {1, 1, 4, 10};
    for (int k = 0; k < 4; ++k) {
        for (int s : strides) {
            const int n = (W / s) * (H / s);
            bufs.emplace_back(static_cast<size_t>(n * dims[k]), 0.0f);
        }
    }
    const int cols8 = W / 8;
    const int idx = 1 * cols8 + 3;
    bufs[0][idx] = 0.9f;  // cls_8
    bufs[3][idx] = 0.81f; // obj_8 -> score sqrt(0.729) = 0.854
    float *bb = &bufs[6][static_cast<size_t>(idx) * 4];
    bb[0] = 0.5f;
    bb[1] = 0.25f;
    bb[2] = static_cast<float>(std::log(2.0));
    bb[3] = static_cast<float>(std::log(3.0));
    float *kp = &bufs[9][static_cast<size_t>(idx) * 10];
    for (int j = 0; j < 5; ++j) {
        kp[2 * j] = 0.1f * j;
        kp[2 * j + 1] = -0.1f * j;
    }
    int b = 0;
    for (int k = 0; k < 4; ++k) {
        for (int s : strides) {
            TensorView v;
            v.name = std::string(kinds[k]) + "_" + std::to_string(s);
            const int n = (W / s) * (H / s);
            v.shape = {1, n, dims[k]};
            v.data = bufs[static_cast<size_t>(b++)].data();
            outs.push_back(v);
        }
    }
    std::string err;
    PixelDetections d = decodeYuNet(outs, W, H, 0.5, &err);
    CHECK(err.empty());
    CHECK(d.size() == 1);
    if (d.size() == 1) {
        CHECK(std::abs(d[0].score - std::sqrt(0.9 * 0.81)) < 1e-6);
        CHECK(std::abs(d[0].box.cx() - (3 + 0.5) * 8) < 1e-4);
        CHECK(std::abs(d[0].box.cy() - (1 + 0.25) * 8) < 1e-4);
        CHECK(std::abs(d[0].box.w - 16.0) < 1e-4 && std::abs(d[0].box.h - 24.0) < 1e-4);
        CHECK(std::abs(d[0].landmarks[2].x - (0.2 + 3) * 8) < 1e-4);
    }
    // Unnamed outputs (same order) decode the same.
    for (TensorView &v : outs) {
        v.name.clear();
    }
    CHECK(decodeYuNet(outs, W, H, 0.5).size() == 1);

    // SCRFD: 2 anchors per cell; distances * stride from the anchor center.
    std::vector<std::vector<float>> sb;
    std::vector<TensorView> so;
    const int sdims[3] = {1, 4, 10};
    for (int k = 0; k < 3; ++k) {
        for (int s : strides) {
            const int n = (W / s) * (H / s) * 2;
            sb.emplace_back(static_cast<size_t>(n * sdims[k]), 0.0f);
        }
    }
    const int cell = 1 * (W / 16) + 2; // stride 16, row 1, col 2
    const int aidx = cell * 2 + 1;     // second anchor
    sb[1][aidx] = 0.95f;
    float *sbb = &sb[4][static_cast<size_t>(aidx) * 4];
    sbb[0] = 1.0f;
    sbb[1] = 0.5f;
    sbb[2] = 1.0f;
    sbb[3] = 1.5f;
    b = 0;
    for (int k = 0; k < 3; ++k) {
        for (int s : strides) {
            TensorView v;
            const int n = (W / s) * (H / s) * 2;
            v.shape = {n, sdims[k]};
            v.data = sb[static_cast<size_t>(b++)].data();
            so.push_back(v);
        }
    }
    PixelDetections sd = decodeScrfd(so, W, H, 0.5, &err);
    CHECK(sd.size() == 1);
    if (sd.size() == 1) {
        CHECK(std::abs(sd[0].box.x - (2 * 16 - 16)) < 1e-4);
        CHECK(std::abs(sd[0].box.y - (1 * 16 - 8)) < 1e-4);
        CHECK(std::abs(sd[0].box.w - 32) < 1e-4 && std::abs(sd[0].box.h - 32) < 1e-4);
    }

    // NMS keeps the best of overlapping boxes.
    PixelDetections many(3);
    many[0].box = Box{0, 0, 10, 10};
    many[0].score = 0.7;
    many[1].box = Box{1, 1, 10, 10};
    many[1].score = 0.9;
    many[2].box = Box{30, 30, 10, 10};
    many[2].score = 0.8;
    const PixelDetections kept = nonMaxSuppression(many, 0.3);
    CHECK(kept.size() == 2 && kept[0].score == 0.9 && kept[1].score == 0.8);

    // Similarity transform: recover a known rotation + scale + shift exactly.
    const Vec2 *dst = canonicalLandmarks112();
    Vec2 src[5];
    const double ang = 0.3, sc = 2.5;
    for (int i = 0; i < 5; ++i) {
        src[i] = Vec2{sc * (std::cos(ang) * dst[i].x - std::sin(ang) * dst[i].y) + 40.0,
                      sc * (std::sin(ang) * dst[i].x + std::cos(ang) * dst[i].y) + 7.0};
    }
    Affine2D m;
    CHECK(estimateSimilarity(src, dst, 5, m));
    double maxErr = 0.0;
    for (int i = 0; i < 5; ++i) {
        const Vec2 p = m.apply(src[i]);
        maxErr = std::max(maxErr, std::hypot(p.x - dst[i].x, p.y - dst[i].y));
    }
    CHECK(maxErr < 1e-6);
    // alignFace112 on a frame whose content is a known pattern: the left eye lands at the
    // template position (bright dot drawn there before the transform).
    RgbFrame f(400, 300, 0);
    FaceDetection det;
    for (int i = 0; i < 5; ++i) {
        det.landmarks[i] = Vec2{(100.0 + 1.7 * dst[i].x) / 400.0, (50.0 + 1.7 * dst[i].y) / 300.0};
    }
    det.box = Box{100.0 / 400, 50.0 / 300, 1.7 * 112 / 400, 1.7 * 112 / 300};
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            uint8_t *p = f.px(static_cast<int>(100 + 1.7 * dst[0].x) + x, static_cast<int>(50 + 1.7 * dst[0].y) + y);
            p[0] = p[1] = p[2] = 255;
        }
    }
    const RgbFrame crop = alignFace112(f, det);
    CHECK(crop.width == 112 && crop.height == 112);
    CHECK(crop.px(static_cast<int>(dst[0].x), static_cast<int>(dst[0].y))[0] > 150);
    CHECK(crop.px(static_cast<int>(dst[1].x), static_cast<int>(dst[1].y))[0] < 50);
}

// ---------------------------------------------------------------------------------------
// Simulator rig
// ---------------------------------------------------------------------------------------

struct FaceRig {
    FaceScene scene;
    Pinhole ref;
    SimPtz ptz;
    SimPtzMotor motor{&ptz};
    refcam::RefPtzMapping map;
    refcam::FovModel fov;
    std::mt19937 rng{2024};
    FaceEngine engine = makeSyntheticEngine(true);
    double depth = 4.5;

    FaceRig()
    {
        ref.width = 640;
        ref.height = 360;
        ref.hfovDeg = 70.0;
        ref.k1 = -0.05;
        ref.pos = V3{0.0, 0.0, 0.0};
        ref.R = yawDeg(-2.0) * pitchDeg(-3.0);
        ptz.width = 320;
        ptz.height = 180;
        ptz.positionNoise = 0.0;
        ptz.state = PtzPose{0.0, 0.0, 0.0, true};
        // FOV table (the measurement itself is covered by test_refcam).
        std::vector<refcam::FovSample> s;
        for (int i = 0; i <= 8; ++i) {
            const double z = i / 8.0;
            s.push_back(refcam::FovSample{z, ptz.truePanGain(z), ptz.trueTiltGain(z)});
        }
        fov.setSamples(s);
        // Calibration points at the people's distance (what the wizard would measure).
        refcam::PairCalibration cal;
        cal.refWidth = ref.width;
        cal.refHeight = ref.height;
        for (int gy = 0; gy < 4; ++gy) {
            for (int gx = 0; gx < 4; ++gx) {
                refcam::CalPoint p;
                p.u = 0.12 + 0.76 * gx / 3.0;
                p.v = 0.15 + 0.7 * gy / 3.0;
                ptz.anglesToCenter(pointOnRay(ref, p.u, p.v, depth), p.pan, p.tilt);
                cal.points.push_back(p);
            }
        }
        map.fit(cal, &fov);
    }

    // Selection in the reference image: the worker's probe at the face under the cursor.
    bool selectInReference(int identity, double t, FaceObservation &out)
    {
        const RgbFrame f = renderFaces(ref, scene, t, rng, 2.0);
        for (const SimPerson &p : scene.people) {
            if (p.identity != identity) {
                continue;
            }
            Box b;
            if (!projectFace(ref, p, t, b)) {
                return false;
            }
            FaceJob job;
            job.frame = f;
            job.probeU = b.cx();
            job.probeV = b.cy();
            const FaceJobResult r = FaceWorker::analyze(engine, job);
            for (const FaceObservation &o : r.faces) {
                if (o.hasEmbedding()) {
                    out = o;
                    return true;
                }
            }
        }
        return false;
    }
};

struct RunConfig {
    double duration = 20.0;
    double latency = 0.3;     // PTZ stream delay
    double ptzFps = 10.0;
    double refFps = 5.0;
    double poseHz = 5.0;
    int targetIdentity = 0;
    bool absoluteSteps = false;
    FramingMode framing = FramingMode::CloseUp;
    std::function<void(double t, FaceRig &rig, FaceTrackSession &s)> onStep;
};

struct RunStats {
    std::vector<double> t, errViews, faceH; // error of the target face vs the framing goal
    std::vector<TrackState> states;
    int panReversals = 0;
    int commands = 0;
    int commandsLast4s = 0;
    double maxErr = 0.0, rms = 0.0;
    int samples = 0;
    bool framedWrongPerson = false;
    double wrongPersonTime = 0.0;
    std::vector<std::pair<double, TrackState>> transitions;
    SessionStats session;
    double finalFaceH = 0.0;
    double finalErr = 1.0;
    double settleTime = -1.0;
    double maxSpeedSearching = 0.0; // |pan speed| while searching (after 0.8 s to decelerate)
};

// Error between where the target face is in the PTZ image (truth) and where the framing
// wants it, in fractions of the view; and the face height fraction.
bool framingError(const FaceRig &rig, int identity, double t, FramingMode mode, double &err, double &faceH)
{
    const Pinhole cam = rig.ptz.cameraAt(rig.ptz.state);
    for (const SimPerson &p : rig.scene.people) {
        if (p.identity != identity) {
            continue;
        }
        Box b;
        if (!projectFace(cam, p, t, b)) {
            return false;
        }
        const FrameTarget ft = computeFraming(mode, {b}, 16.0 / 9.0, 16.0 / 9.0);
        err = std::hypot(ft.cx - 0.5, ft.cy - 0.5);
        faceH = b.h;
        return true;
    }
    return false;
}

RunStats runTracking(FaceRig &rig, FaceTrackSession &s, const RunConfig &cfg, double t0)
{
    RunStats st;
    struct Pending {
        double due;
        double shot;
        RgbFrame frame;
    };
    std::deque<Pending> ptzQueue;
    const double dt = 0.01;
    double nextPtz = t0, nextRef = t0, nextPose = t0, nextTick = t0;
    double lastSp = 0.0;
    uint64_t seq = 0;
    TrackState prevState = s.state();
    st.transitions.emplace_back(t0, prevState);
    for (double t = t0; t < t0 + cfg.duration; t += dt) {
        rig.motor.advance(dt);
        if (cfg.onStep) {
            cfg.onStep(t, rig, s);
        }
        if (t >= nextPose) {
            nextPose += 1.0 / cfg.poseHz;
            s.onPose(t, rig.motor.pose());
        }
        if (t >= nextPtz) {
            nextPtz += 1.0 / cfg.ptzFps;
            const Pinhole cam = rig.ptz.cameraAt(rig.ptz.state);
            ptzQueue.push_back(Pending{t + cfg.latency, t, renderFaces(cam, rig.scene, t, rig.rng, 2.0)});
        }
        while (!ptzQueue.empty() && ptzQueue.front().due <= t) {
            FaceJob job;
            job.seq = ++seq;
            job.frame = std::move(ptzQueue.front().frame);
            job.time = ptzQueue.front().due;
            ptzQueue.pop_front();
            job.detectWidth = 320;
            job.embeddings = s.wantsPtzEmbeddings(t);
            Box roi;
            if (s.ptzRoi(roi)) {
                job.useRoi = true;
                job.roi = roi;
                job.roiDetectWidth = 0; // synthetic detector: keep resolution
            }
            const FaceJobResult r = FaceWorker::analyze(rig.engine, job);
            s.onPtzFaces(job.time, static_cast<double>(r.frameWidth) / r.frameHeight, r.faces);
        }
        if (t >= nextRef) {
            nextRef += 1.0 / cfg.refFps;
            FaceJob job;
            job.seq = ++seq;
            job.frame = renderFaces(rig.ref, rig.scene, t, rig.rng, 2.0);
            job.embeddings = s.wantsReferenceEmbeddings();
            const FaceJobResult r = FaceWorker::analyze(rig.engine, job);
            s.onReferenceFaces(t, static_cast<double>(r.frameWidth) / r.frameHeight, r.faces);
        }
        if (t >= nextTick) {
            nextTick += 0.05;
            const DriveCommand c = s.tick(t);
            switch (c.kind) {
            case DriveCommand::Kind::Continuous:
                rig.motor.continuous(c.pan, c.tilt, c.zoom);
                if (g_dump) {
                    std::printf("CMD %.2f cont %+.4f %+.4f %+.4f\n", t, c.pan, c.tilt, c.zoom);
                }
                ++st.commands;
                if (t > t0 + cfg.duration - 4.0) {
                    ++st.commandsLast4s;
                }
                if (lastSp != 0.0 && c.pan != 0.0 && (lastSp > 0) != (c.pan > 0)) {
                    ++st.panReversals;
                }
                if (c.pan != 0.0) {
                    lastSp = c.pan;
                }
                break;
            case DriveCommand::Kind::Absolute:
                rig.motor.absolute(c.target, c.speed);
                ++st.commands;
                if (t > t0 + cfg.duration - 4.0 && s.state() == TrackState::Tracking) {
                    ++st.commandsLast4s;
                }
                break;
            case DriveCommand::Kind::Stop:
                rig.motor.stop();
                ++st.commands;
                break;
            case DriveCommand::Kind::None:
                break;
            }
        }
        if (s.state() != prevState) {
            prevState = s.state();
            st.transitions.emplace_back(t, prevState);
            if (g_verbose) {
                std::printf("      t=%6.2f %-10s %s\n", t, trackStateName(prevState), s.message().c_str());
            }
        }
        // Wrong person framed?
        if (s.state() == TrackState::Tracking) {
            const Pinhole cam = rig.ptz.cameraAt(rig.ptz.state);
            for (const SimPerson &p : rig.scene.people) {
                Box b;
                if (p.identity != cfg.targetIdentity && p.visible && projectFace(cam, p, t, b) &&
                    std::hypot(b.cx() - 0.5, b.cy() - 0.45) < 0.12 && b.h > 0.1) {
                    Box bt;
                    bool targetNear = false;
                    for (const SimPerson &q : rig.scene.people) {
                        if (q.identity == cfg.targetIdentity && projectFace(cam, q, t, bt)) {
                            targetNear = std::hypot(bt.cx() - 0.5, bt.cy() - 0.45) < 0.2;
                        }
                    }
                    if (!targetNear) {
                        st.wrongPersonTime += dt;
                    }
                }
            }
        }
        double e, fh;
        if (s.state() == TrackState::Tracking && framingError(rig, cfg.targetIdentity, t, cfg.framing, e, fh)) {
            st.t.push_back(t);
            st.errViews.push_back(e);
            st.faceH.push_back(fh);
            if (st.settleTime < 0 && e < 0.06 && std::abs(fh - 0.28) < 0.06) {
                st.settleTime = t - t0;
            }
        }
        st.states.push_back(s.state());
        if (s.state() == TrackState::Searching && !st.transitions.empty() && t - st.transitions.back().first > 0.8) {
            st.maxSpeedSearching = std::max(st.maxSpeedSearching, std::abs(rig.motor.speedPan()));
        }
        if (g_dump && std::fmod(t - t0 + 1e-9, 0.05) < dt * 0.99) {
            const Pinhole cam = rig.ptz.cameraAt(rig.ptz.state);
            for (const SimPerson &p : rig.scene.people) {
                Box b;
                if (p.identity == cfg.targetIdentity && projectFace(cam, p, t, b)) {
                    const FrameTarget ft = computeFraming(cfg.framing, {b}, 16.0 / 9.0, 16.0 / 9.0);
                    double tp = 0, tt = 0;
                    rig.ptz.anglesToCenter(p.head(s.debugLastSceneTime()), tp, tt);
                    std::printf("MEAS %.2f scene %.2f measErr %+.4f\n", t, s.debugLastSceneTime(), s.debugLastPanTarget() - tp);
                    std::printf("DUMP %.2f %s ex %+.3f ey %+.3f fh %.3f pan %+.4f vp %+.4f zoom %.3f scale %.3f | e %+.3f hold %d vt %+.4f out %+.4f\n", t,
                                trackStateName(s.state()), ft.cx - 0.5, ft.cy - 0.5, b.h, rig.motor.pose().pan,
                                rig.motor.speedPan(), rig.motor.pose().zoom, s.driver().panScale(), s.controller().lastOutput().errPanViews, (int)s.controller().lastOutput().holding, s.controller().targetPanVelocity(), s.controller().lastOutput().vPan);
                }
            }
        }
    }
    st.framedWrongPerson = st.wrongPersonTime > 0.5;
    st.session = s.stats();
    double fh;
    framingError(rig, cfg.targetIdentity, t0 + cfg.duration, cfg.framing, st.finalErr, fh);
    st.finalFaceH = fh;
    return st;
}

void summarize(RunStats &st, double fromT)
{
    double sum = 0.0;
    st.maxErr = 0.0;
    st.samples = 0;
    for (size_t i = 0; i < st.t.size(); ++i) {
        if (st.t[i] < fromT) {
            continue;
        }
        sum += st.errViews[i] * st.errViews[i];
        st.maxErr = std::max(st.maxErr, st.errViews[i]);
        ++st.samples;
    }
    st.rms = st.samples ? std::sqrt(sum / st.samples) : 1.0;
}

SessionParams defaultParams(const RunConfig &cfg)
{
    SessionParams p;
    p.framing = cfg.framing;
    p.ptzVideoLatency = cfg.latency;
    p.drive.absoluteSteps = cfg.absoluteSteps;
    return p;
}

SimPerson standing(int id, V3 pos)
{
    SimPerson p;
    p.identity = id;
    p.head = [pos](double) { return pos; };
    return p;
}

SimPerson walking(int id, V3 center, double ampX, double period, double ampZ = 0.0)
{
    SimPerson p;
    p.identity = id;
    p.head = [=](double t) {
        const double ph = 2.0 * kPi * t / period;
        return V3{center.x + ampX * std::sin(ph), center.y + 0.03 * std::sin(2 * ph), center.z + ampZ * std::cos(ph)};
    };
    return p;
}

void printRun(const char *name, const RunStats &st)
{
    std::printf("    %-34s rms %.3f  max %.3f views  settle %.1fs  final face %.2f  cmds %d (last 4s %d)  "
                "pan reversals %d  reacq %d  switches %d\n",
                name, st.rms, st.maxErr, st.settleTime, st.finalFaceH, st.commands, st.commandsLast4s,
                st.panReversals, st.session.reacquisitions, st.session.identitySwitchesCorrected);
}

bool startOn(FaceRig &rig, FaceTrackSession &s, int identity, double t)
{
    FaceObservation sel;
    if (!rig.selectInReference(identity, t, sel)) {
        return false;
    }
    s.onPose(t, rig.motor.pose());
    std::string err;
    return s.start(t, sel, 16.0 / 9.0, 16.0 / 9.0, &err);
}

bool everIn(const RunStats &st, TrackState s)
{
    for (const auto &tr : st.transitions) {
        if (tr.second == s) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------------------
// Closed-loop scenarios
// ---------------------------------------------------------------------------------------

void testSelectionAndStillFace()
{
    std::printf("[sim] hold on a face in the reference -> aim -> confirm identity -> close-up; still person\n");
    FaceRig rig;
    rig.scene.people.push_back(standing(0, V3{-0.9, 0.15, 4.5}));
    rig.scene.people.push_back(standing(1, V3{1.0, 0.1, 4.2})); // someone else in the room
    FaceTrackSession s(defaultParams(RunConfig()), &rig.map, 0.0, rig.fov);
    CHECK(startOn(rig, s, 0, 0.0));
    CHECK(s.state() == TrackState::Aiming);
    RunConfig cfg;
    cfg.duration = 14.0;
    RunStats st = runTracking(rig, s, cfg, 0.0);
    summarize(st, 8.0);
    printRun("still, latency 0.3 s", st);
    CHECK(s.state() == TrackState::Tracking);
    CHECK(st.rms < 0.04);
    CHECK(std::abs(st.finalFaceH - 0.28) < 0.05);
    CHECK(st.settleTime > 0.0 && st.settleTime < 8.0);
    CHECK(st.commandsLast4s == 0); // at rest: no hunting around the center
    CHECK(!st.framedWrongPerson);
    CHECK(s.lastIdentitySimilarity() > 0.6);

    // Medium shot of the same person: face smaller in the frame.
    s.setFraming(14.0, FramingMode::Medium);
    RunConfig cfg2;
    cfg2.duration = 10.0;
    cfg2.framing = FramingMode::Medium;
    RunStats st2 = runTracking(rig, s, cfg2, 14.0);
    summarize(st2, 20.0);
    printRun("switch to medium shot", st2);
    CHECK(std::abs(st2.finalFaceH - 0.12) < 0.03);
    CHECK(st2.rms < 0.05);
}

void testWalkingFace()
{
    std::printf("[sim] walking person: smooth closed loop, no oscillation\n");
    const double latencies[3] = {0.15, 0.3, 0.6};
    // Limits leave room for MSVC: std::normal_distribution is implementation-defined, so the
    // simulated noise (and the error it causes) differs between MSVC, libc++ and libstdc++.
    const double maxRms[3] = {0.08, 0.09, 0.13};
    for (int li = 0; li < 3; ++li) {
        const double lat = latencies[li];
        FaceRig rig;
        rig.scene.people.push_back(walking(0, V3{0.0, 0.1, 4.5}, 1.4, 14.0, 0.4));
        FaceTrackSession s(defaultParams(RunConfig()), &rig.map, 0.0, rig.fov);
        s.params().ptzVideoLatency = lat;
        CHECK(startOn(rig, s, 0, 0.0));
        RunConfig cfg;
        cfg.duration = 30.0;
        cfg.latency = lat;
        RunStats st = runTracking(rig, s, cfg, 0.0);
        summarize(st, 8.0);
        char name[64];
        std::snprintf(name, sizeof(name), "walking 0.6 m/s, latency %.2f s", lat);
        printRun(name, st);
        CHECK(s.state() == TrackState::Tracking);
        CHECK(st.rms < maxRms[li]);
        CHECK(st.maxErr < 0.28);
        // About 2 direction changes per 14 s walking period; anything far above that is hunting.
        CHECK(st.panReversals <= 8);
        CHECK(st.session.searches == 0);
    }
    // AbsoluteMove steps instead of ContinuousMove.
    FaceRig rig;
    rig.scene.people.push_back(walking(0, V3{0.0, 0.1, 4.5}, 1.4, 14.0, 0.4));
    RunConfig cfg;
    cfg.duration = 30.0;
    cfg.absoluteSteps = true;
    FaceTrackSession s(defaultParams(cfg), &rig.map, 0.0, rig.fov);
    CHECK(startOn(rig, s, 0, 0.0));
    RunStats st = runTracking(rig, s, cfg, 0.0);
    summarize(st, 8.0);
    printRun("walking, AbsoluteMove steps", st);
    CHECK(s.state() == TrackState::Tracking);
    CHECK(st.rms < 0.09);
    CHECK(st.maxErr < 0.22);
}

void testReacquireThroughReference()
{
    std::printf("[sim] lost in the PTZ (pillar), found again in the reference by embedding\n");
    FaceRig rig;
    // Target walks right; a pillar near the PTZ hides it from the PTZ only. Meanwhile it
    // keeps walking, so when it reappears it is out of the PTZ view: the reference finds it.
    SimPerson target;
    target.identity = 0;
    target.head = [](double t) {
        const double x = t < 6.0 ? -1.2 : (t < 9.0 ? -1.2 + (t - 6.0) * 0.9 : 1.5);
        return V3{x, 0.1, 4.5};
    };
    rig.scene.people.push_back(target);
    rig.scene.people.push_back(standing(3, V3{0.4, 0.12, 4.0})); // distractor close to the path
    FaceTrackSession s(defaultParams(RunConfig()), &rig.map, 0.0, rig.fov);
    CHECK(startOn(rig, s, 0, 0.0));
    RunConfig cfg;
    cfg.duration = 26.0;
    cfg.onStep = [](double t, FaceRig &r, FaceTrackSession &) {
        // Pillar between the PTZ and the path from t = 7 s to 12 s.
        r.scene.pillar.enabled = t > 7.0 && t < 12.0;
        r.scene.pillar.x0 = 0.6;
        r.scene.pillar.x1 = 1.6;
        r.scene.pillar.z0 = 0.4;
        r.scene.pillar.z1 = 0.6;
    };
    // The pillar must not hide the target from the reference camera (it stands in front of
    // the PTZ, which is 1.2 m to the right): checked below by the reacquisition itself.
    RunStats st = runTracking(rig, s, cfg, 0.0);
    summarize(st, 20.0);
    printRun("occlusion + walk away", st);
    CHECK(everIn(st, TrackState::Searching));
    CHECK(st.session.reacquisitions >= 1);
    CHECK(s.state() == TrackState::Tracking);
    CHECK(st.finalErr < 0.06);
    CHECK(!st.framedWrongPerson);
    // While searching, the PTZ holds still.
    std::printf("    max pan speed while searching: %.5f units/s\n", st.maxSpeedSearching);
    CHECK(st.maxSpeedSearching < 1e-4);
}

void testGiveUp()
{
    std::printf("[sim] person leaves the room: give up after the timeout\n");
    FaceRig rig;
    SimPerson target;
    target.identity = 0;
    target.head = [](double t) { return t < 6.0 ? V3{0.0, 0.1, 4.5} : V3{0.0, 0.1, -50.0}; }; // behind the cameras
    rig.scene.people.push_back(target);
    SessionParams p = defaultParams(RunConfig());
    p.searchTimeout = 5.0;
    FaceTrackSession s(p, &rig.map, 0.0, rig.fov);
    CHECK(startOn(rig, s, 0, 0.0));
    RunConfig cfg;
    cfg.duration = 16.0;
    double searchStart = -1.0, lostAt = -1.0;
    RunStats st = runTracking(rig, s, cfg, 0.0);
    for (const auto &tr : st.transitions) {
        if (tr.second == TrackState::Searching && searchStart < 0) {
            searchStart = tr.first;
        }
        if (tr.second == TrackState::Lost) {
            lostAt = tr.first;
        }
    }
    std::printf("    searching at %.2f s, lost at %.2f s (timeout 5 s)\n", searchStart, lostAt);
    CHECK(searchStart > 6.0 && searchStart < 8.0);
    CHECK(lostAt > searchStart + 4.9 && lostAt < searchStart + 5.2);
    CHECK(s.state() == TrackState::Lost);
    CHECK(!s.message().empty());
    CHECK(st.maxSpeedSearching < 1e-4); // held still while searching
}

void testCrossingInPtzView()
{
    std::printf("[sim] another person crosses in front of the tracked one\n");
    FaceRig rig;
    rig.scene.people.push_back(standing(0, V3{0.0, 0.1, 4.6}));
    SimPerson other;
    other.identity = 5;
    other.head = [](double t) { return V3{-2.0 + 0.4 * std::max(0.0, t - 8.0), 0.12, 4.1}; }; // passes at t ~ 13 s
    rig.scene.people.push_back(other);
    FaceTrackSession s(defaultParams(RunConfig()), &rig.map, 0.0, rig.fov);
    CHECK(startOn(rig, s, 0, 0.0));
    RunConfig cfg;
    cfg.duration = 24.0;
    RunStats st = runTracking(rig, s, cfg, 0.0);
    summarize(st, 19.0);
    printRun("crossing (B occludes A briefly)", st);
    std::printf("    time the PTZ framed the other person: %.2f s\n", st.wrongPersonTime);
    CHECK(st.wrongPersonTime < 0.3);
    CHECK(s.state() == TrackState::Tracking);
    CHECK(st.finalErr < 0.06);
}

void testMultiplePtzs()
{
    std::printf("[sim] two PTZs, each tracking a different face\n");
    FaceRig rigA;
    rigA.scene.people.push_back(walking(0, V3{-0.8, 0.1, 4.5}, 0.6, 12.0));
    rigA.scene.people.push_back(walking(1, V3{0.9, 0.12, 4.3}, 0.5, 10.0));
    FaceRig rigB; // same room, a second PTZ (shares the scene through a copy each step)
    rigB.scene = rigA.scene;
    FaceTrackSession sA(defaultParams(RunConfig()), &rigA.map, 0.0, rigA.fov);
    FaceTrackSession sB(defaultParams(RunConfig()), &rigB.map, 0.0, rigB.fov);
    CHECK(startOn(rigA, sA, 0, 0.0));
    CHECK(startOn(rigB, sB, 1, 0.0));
    RunConfig cA;
    cA.duration = 16.0;
    cA.targetIdentity = 0;
    RunConfig cB = cA;
    cB.targetIdentity = 1;
    RunStats a = runTracking(rigA, sA, cA, 0.0);
    RunStats b = runTracking(rigB, sB, cB, 0.0);
    summarize(a, 8.0);
    summarize(b, 8.0);
    printRun("PTZ 1 -> person 0", a);
    printRun("PTZ 2 -> person 1", b);
    CHECK(a.rms < 0.12 && b.rms < 0.12); // margin for MSVC's different normal_distribution noise
    CHECK(!a.framedWrongPerson && !b.framedWrongPerson);
}

void testPausedOnProgram()
{
    std::printf("[sim] paused while the camera is on Program\n");
    FaceRig rig;
    rig.scene.people.push_back(walking(0, V3{0.0, 0.1, 4.5}, 1.0, 12.0));
    FaceTrackSession s(defaultParams(RunConfig()), &rig.map, 0.0, rig.fov);
    CHECK(startOn(rig, s, 0, 0.0));
    RunConfig cfg;
    cfg.duration = 10.0;
    runTracking(rig, s, cfg, 0.0);
    CHECK(s.state() == TrackState::Tracking);
    s.setPaused(10.0, true);
    const refcam::PtzPose before = rig.motor.pose();
    RunConfig c2;
    c2.duration = 4.0;
    RunStats st = runTracking(rig, s, c2, 10.0);
    const refcam::PtzPose after = rig.motor.pose();
    std::printf("    paused 4 s: pan moved %.4f units (only the deceleration)\n", std::abs(after.pan - before.pan));
    CHECK(s.state() == TrackState::Paused);
    CHECK(std::abs(after.pan - before.pan) < 0.02);
    s.setPaused(14.0, false);
    RunConfig c3;
    c3.duration = 10.0;
    RunStats st3 = runTracking(rig, s, c3, 14.0);
    summarize(st3, 19.0);
    CHECK(s.state() == TrackState::Tracking);
    (void)st;
}

// ---------------------------------------------------------------------------------------
// Worker thread and "not drawn in the output" guarantee
// ---------------------------------------------------------------------------------------

void testWorkerThread()
{
    std::printf("[worker] runs off the caller thread, newest frame wins, input frames untouched\n");
    FaceRig rig;
    rig.scene.people.push_back(standing(0, V3{0.0, 0.1, 4.5}));
    std::atomic<int> results{0};
    std::atomic<bool> otherThread{true};
    const std::thread::id caller = std::this_thread::get_id();
    std::vector<uint64_t> seqs;
    std::mutex mx;
    FaceWorker w([]() { return makeSyntheticEngine(true); },
                 [&](FaceJobResult r) {
                     if (std::this_thread::get_id() == caller) {
                         otherThread = false;
                     }
                     std::lock_guard<std::mutex> l(mx);
                     seqs.push_back(r.seq);
                     ++results;
                 });
    const RgbFrame f = renderFaces(rig.ref, rig.scene, 0.0, rig.rng, 2.0);
    const std::vector<uint8_t> copy = f.data;
    for (int i = 1; i <= 50; ++i) {
        FaceJob j;
        j.channel = 7;
        j.seq = static_cast<uint64_t>(i);
        j.frame = f;
        j.embeddings = true;
        w.submit(std::move(j));
    }
    for (int i = 0; i < 400 && (results.load() == 0 || w.busy(7)); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::lock_guard<std::mutex> l(mx);
    std::printf("    50 submitted, %d analysed (older pending frames dropped)\n", results.load());
    CHECK(results.load() >= 1 && results.load() < 50);
    CHECK(!seqs.empty() && seqs.back() == 50);
    CHECK(otherThread.load());
    CHECK(f.data == copy);
}

void testNotDrawnInOutput()
{
    std::printf("[overlay] analysis never writes into the captured frame (QImage shared with OBS)\n");
    QImage img(320, 180, QImage::Format_RGBX8888);
    img.fill(QColor(120, 120, 120));
    FaceRig rig;
    rig.scene.people.push_back(standing(0, V3{0.0, 0.1, 4.5}));
    const RgbFrame f = renderFaces(rig.ref, rig.scene, 0.0, rig.rng, 2.0);
    const QImage rendered = toQImage(f).convertToFormat(QImage::Format_RGBX8888);
    const QImage original = rendered.copy();
    const RgbFrame back = toRgbFrame(rendered, 0);
    FaceJob j;
    j.frame = back;
    j.embeddings = true;
    const FaceJobResult r = FaceWorker::analyze(rig.engine, j);
    CHECK(r.faces.size() == 1);
    CHECK(rendered == original);                         // pixels unchanged
    CHECK(rendered.constBits() != original.constBits()); // (and not because it is the same buffer)
    (void)img;
}

// ---------------------------------------------------------------------------------------
// Real models on real photos (optional)
// ---------------------------------------------------------------------------------------

#ifndef NETDEV_TEST_DATA_DIR
#define NETDEV_TEST_DATA_DIR ""
#endif
#ifndef NETDEV_TEST_MODELS_DIR
#define NETDEV_TEST_MODELS_DIR ""
#endif
#ifndef NETDEV_TEST_ORT_LIB
#define NETDEV_TEST_ORT_LIB ""
#endif

void testRealModels()
{
    const std::string models = NETDEV_TEST_MODELS_DIR, data = NETDEV_TEST_DATA_DIR, lib = NETDEV_TEST_ORT_LIB;
    const std::string det = models + "/face_detection_yunet_2026may.onnx";
    const std::string rec = models + "/face_recognition_sface_2021dec.onnx";
    if (!onnxRuntimeCompiledIn() || models.empty() || !QFileInfo::exists(QString::fromStdString(det)) ||
        !QFileInfo::exists(QString::fromStdString(rec))) {
        std::printf("[real] SKIPPED: ONNX Runtime or YuNet/SFace models not available in this build\n");
        return;
    }
    std::printf("[real] YuNet + SFace (ONNX Runtime) on public-domain photos\n");
    FaceEngineConfig cfg;
    cfg.runtimeLibrary = lib;
    cfg.detectorModel = det;
    cfg.embedderModel = rec;
    FaceEngine e = createOnnxFaceEngine(cfg);
    std::printf("    %s %s\n", e.info.c_str(), e.error.c_str());
    CHECK(e.ok() && e.embedder);
    if (!e.ok() || !e.embedder) {
        return;
    }
    struct Photo {
        const char *file;
        int faces;
        const char *person; // largest face
    };
    const Photo photos[] = {{"obama.jpg", 1, "obama"},           {"biden.jpg", 1, "biden"},
                            {"biden_2013.jpg", 1, "biden"},      {"harris.jpg", 1, "harris"},
                            {"harris_ag.jpg", 1, "harris"},      {"obama_biden.jpg", 2, "obama"}};
    std::vector<std::pair<std::string, Embedding>> embs;
    for (const Photo &p : photos) {
        const QImage q(QString::fromStdString(data + "/" + p.file));
        CHECK(!q.isNull());
        const RgbFrame f = toRgbFrame(q);
        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<FaceDetection> d = e.detector->detect(f);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("    %-16s %dx%d  %zu face(s)  %.1f ms\n", p.file, f.width, f.height, d.size(), ms);
        CHECK(static_cast<int>(d.size()) == p.faces);
        for (const FaceDetection &x : d) {
            CHECK(x.score > 0.8);
            // Landmarks inside the box, right eye (image left) left of the left eye.
            CHECK(x.box.contains(x.landmarks[2].x, x.landmarks[2].y));
            CHECK(x.landmarks[0].x < x.landmarks[1].x);
        }
        if (d.empty()) {
            continue;
        }
        // obama_biden: Obama is the face on the left; both are near profile (excluded).
        size_t pick = 0;
        for (size_t i = 1; i < d.size(); ++i) {
            if (d[i].box.cx() < d[pick].box.cx()) {
                pick = i;
            }
        }
        Embedding em;
        CHECK(e.embedder->embed(f, d[pick], em));
        CHECK(em.size() == 128);
        embs.emplace_back(p.person, em);
    }
    double minSame = 1.0, maxDiff = -1.0;
    for (size_t i = 0; i < embs.size(); ++i) {
        for (size_t j = i + 1; j < embs.size(); ++j) {
            const double s = cosineSimilarity(embs[i].second, embs[j].second);
            if (embs[i].first == embs[j].first) {
                minSame = std::min(minSame, s);
            } else {
                maxDiff = std::max(maxDiff, s);
            }
        }
    }
    const double thr = e.embedder->matchThreshold();
    std::printf("    same person: min similarity %.3f; different people: max %.3f; threshold %.3f\n", minSame, maxDiff,
                thr);
    CHECK(minSame >= thr);
    CHECK(maxDiff < thr);

    // Reduced resolution (a face seen small by a wide reference camera): still matches.
    const QImage big(QString::fromStdString(data + "/obama.jpg"));
    for (int w : {240, 160}) {
        const RgbFrame small = toRgbFrame(big, w);
        const std::vector<FaceDetection> d = e.detector->detect(small);
        CHECK(d.size() == 1);
        if (d.size() == 1) {
            Embedding em;
            e.embedder->embed(small, d[0], em);
            const double s = cosineSimilarity(em, embs[0].second);
            std::printf("    obama.jpg at %d px wide (face %.0f px): similarity to full size %.3f\n", w,
                        d[0].box.h * small.height, s);
            CHECK(s >= thr);
        }
    }
}

} // namespace

// Follow the speaker on a 360 reference: steady voice -> the face in that direction.
void testSpeakerSelector()
{
    CHECK(std::fabs(circularDistance(0.98, 0.02) - 0.04) < 1e-9); // across the seam
    CHECK(std::fabs(circularDistance(0.2, 0.7) - 0.5) < 1e-9);

    SpeakerParams p;
    p.holdSec = 0.8;
    p.cooldownSec = 4.0;
    p.toleranceDeg = 15.0;
    SpeakerSelector sel(p);
    // Three people around the table; the one at 0.99 sits on the seam.
    const std::vector<Box> faces = {Box::fromCenter(0.25, 0.5, 0.02, 0.06), Box::fromCenter(0.60, 0.5, 0.03, 0.08),
                                    Box::fromCenter(0.99, 0.5, 0.02, 0.06)};
    const std::vector<double> none;

    // A voice at 0.6 with a few degrees of jitter: nothing too soon, then face 1.
    int pick = -1;
    double t = 0.0;
    for (; t < 0.55; t += 0.1) {
        CHECK(sel.update(t, true, 0.6 + ((static_cast<int>(t * 10) % 2) ? 0.01 : -0.01), faces, none) < 0);
    }
    for (; t < 1.2 && pick < 0; t += 0.1) {
        pick = sel.update(t, true, 0.605, faces, none);
    }
    CHECK(pick == 1);
    CHECK(sel.seats().size() == 3);

    // Someone else talks right away: the cooldown holds the camera.
    for (double t2 = t; t2 < t + 2.0; t2 += 0.1) {
        CHECK(sel.update(t2, true, 0.25, faces, {0.6}) < 0);
    }
    // ... after it, the new speaker wins.
    pick = -1;
    for (double t3 = 5.5; t3 < 7.0 && pick < 0; t3 += 0.1) {
        pick = sel.update(t3, true, 0.25, faces, {0.6});
    }
    CHECK(pick == 0);

    // The tracked person keeps talking: no new start.
    for (double t4 = 12.0; t4 < 14.0; t4 += 0.1) {
        CHECK(sel.update(t4, true, 0.25, faces, {0.25}) < 0);
    }
    // A pause; a voice across the seam finds the face at 0.99.
    CHECK(sel.update(14.0, false, 0.0, faces, {0.25}) < 0);
    pick = -1;
    for (double t5 = 20.0; t5 < 21.5 && pick < 0; t5 += 0.1) {
        pick = sel.update(t5, true, 0.01, faces, {0.25});
    }
    CHECK(pick == 2);

    // Nobody in that direction (an off-camera voice, a reflection on the wall): nothing.
    SpeakerSelector empty(p);
    int got = -1;
    for (double t6 = 0.0; t6 < 3.0; t6 += 0.1) {
        got = std::max(got, empty.update(t6, true, 0.45, faces, none));
    }
    CHECK(got < 0);
    CHECK(empty.biasSamples() == 0); // too far from anyone to say anything about the DOA

    // Two faces in the same direction: the bigger (nearer) one.
    const std::vector<Box> stacked = {Box::fromCenter(0.40, 0.45, 0.015, 0.05), Box::fromCenter(0.41, 0.55, 0.04, 0.1)};
    SpeakerSelector near(p);
    pick = -1;
    for (double t7 = 0.0; t7 < 2.0 && pick < 0; t7 += 0.1) {
        pick = near.update(t7, true, 0.405, stacked, none);
    }
    CHECK(pick == 1);
    CHECK(near.seats().size() == 2);
}

// The faces help the DOA: a learned offset, neighbors, a lost detection, reflections.
void testSpeakerSelectorFacesAssist()
{
    SpeakerParams p;
    const std::vector<Box> faces = {Box::fromCenter(0.10, 0.5, 0.02, 0.06), Box::fromCenter(0.35, 0.5, 0.02, 0.06),
                                    Box::fromCenter(0.60, 0.5, 0.02, 0.06), Box::fromCenter(0.85, 0.5, 0.02, 0.06)};

    // The DOA reads 20 degrees off (Yaw vs the Kandao's zero): more than the tolerance, so
    // without help nobody would ever be "there". It is learned and every speaker is found.
    SpeakerSelector sel(p);
    const double offset = 20.0 / 360.0;
    const int order[] = {1, 2, 3, 0, 2};
    std::vector<double> tracked;
    std::vector<int> picks;
    double t = 0.0;
    unsigned noise = 1;
    for (int who : order) {
        int got = -1;
        for (double end = t + 8.0; t < end; t += 0.1) {
            noise = noise * 1103515245u + 12345u;
            const double jitter = ((noise >> 16) % 1000 / 1000.0 - 0.5) * (6.0 / 360.0);
            const int idx = sel.update(t, true, faces[static_cast<size_t>(who)].cx() + offset + jitter, faces, tracked);
            if (idx >= 0) {
                got = idx;
                tracked = {faces[static_cast<size_t>(idx)].cx()};
            }
        }
        picks.push_back(got);
    }
    CHECK((picks == std::vector<int>{1, 2, 3, 0, 2}));
    CHECK(sel.biasApplied());
    CHECK(std::fabs(sel.biasDeg() + 20.0) < 3.0);
    if (g_verbose) {
        std::printf("  learned DOA offset %.1f deg (spread %.1f, %d samples)\n", sel.biasDeg(), sel.biasSpreadDeg(),
                    sel.biasSamples());
    }

    // Two neighbors 30 degrees apart and a DOA that wanders between them: the one who talks
    // more (70% of the samples near them) wins, the other never takes the camera.
    const std::vector<Box> pair = {Box::fromCenter(0.40, 0.5, 0.02, 0.06), Box::fromCenter(0.40 + 30.0 / 360.0, 0.5, 0.02, 0.06)};
    SpeakerSelector nb(p);
    std::vector<int> nbPicks;
    for (double t2 = 0.0; t2 < 12.0; t2 += 0.1) {
        const int step = static_cast<int>(std::lround(t2 * 10.0));
        const double u = (step % 10 < 7) ? pair[1].cx() + 0.01 : pair[0].cx() + 0.015;
        const int idx = nb.update(t2, true, u, pair, nbPicks.empty() ? std::vector<double>{} : std::vector<double>{pair[static_cast<size_t>(nbPicks.back())].cx()});
        if (idx >= 0) {
            nbPicks.push_back(idx);
        }
    }
    CHECK((nbPicks == std::vector<int>{1}));

    // The speaker's face is missed by the detector for a moment (turned head): the seat
    // keeps its evidence, and the start waits for the face instead of picking someone else.
    SpeakerSelector miss(p);
    int got = -1;
    double t3 = 0.0;
    for (; t3 < 0.6; t3 += 0.1) {
        got = std::max(got, miss.update(t3, true, 0.35, faces, {}));
    }
    std::vector<Box> without = faces;
    without.erase(without.begin() + 1);
    for (; t3 < 1.5; t3 += 0.1) {
        got = std::max(got, miss.update(t3, true, 0.35, without, {}));
    }
    CHECK(got < 0); // nobody else was chosen meanwhile
    got = miss.update(t3, true, 0.35, faces, {});
    CHECK(got == 1);

    // Reflections: short bursts toward an empty wall between people do not move anything.
    SpeakerSelector refl(p);
    int any = -1;
    for (double t4 = 0.0; t4 < 6.0; t4 += 0.1) {
        any = std::max(any, refl.update(t4, true, 0.225, faces, {}));
    }
    CHECK(any < 0);
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-v") == 0) {
            g_verbose = true;
        }
        if (std::strcmp(argv[i], "--dump") == 0) {
            g_dump = true;
        }
    }
    testSpeakerSelector();
    testSpeakerSelectorFacesAssist();
    testAssignment();
    testTrackerCrossing();
    testFraming();
    testDecoders();
    testSelectionAndStillFace();
    testWalkingFace();
    testReacquireThroughReference();
    testGiveUp();
    testCrossingInPtzView();
    testMultiplePtzs();
    testPausedOnProgram();
    testWorkerThread();
    testNotDrawnInOutput();
    testRealModels();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All face tracking tests passed\n");
    return 0;
}
