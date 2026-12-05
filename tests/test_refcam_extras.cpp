// Tests that need Qt types: panorama click regression (built from simulated tiles),
// persistence of reference-camera data, ONVIF Imaging (IR-cut filter) parsers.

#include "test-extras.hpp"

#include "core/panorama-builder.hpp"
#include "core/panorama-store.hpp"
#include "onvif/onvif-client.hpp"
#include "refcam/mapping-model.hpp"
#include "refcam/qimage-gray.hpp"
#include "refcam/reference-store.hpp"
#include "refcam/ptz-process.hpp"
#include "sim/ptz-sim.hpp"

#include <QDir>
#include <QImage>
#include <QTemporaryDir>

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


void testPersistence()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    ReferenceStore store(QDir(tmp.path()).filePath(QStringLiteral("reference")),
                         QDir(tmp.path()).filePath(QStringLiteral("cameras")));

    // References with two PTZs
    ReferenceCameraConfig ref;
    ref.id = ReferenceStore::newReferenceId();
    ref.name = QStringLiteral("Overview USB");
    ref.sourceUuid = QStringLiteral("2b8f0c8e-1111-2222-3333-444455556666");
    ref.sourceName = QStringLiteral("Webcam overview");
    ref.sourceKind = QStringLiteral("v4l2_input");
    ref.selectedPtz = 1;
    ref.avoidProgram = true;
    ref.depthBlend = 0.25;
    ReferencePtzLink a{QStringLiteral("serial_sony_srg_x400_123"), QStringLiteral("host_10_0_0_5_80"),
                       QStringLiteral("Stage left"), ReferenceStore::defaultColor(0), {QStringLiteral("ndi-uuid")}};
    ReferencePtzLink b{QStringLiteral("host_10_0_0_6_80_ptz2"), QString(), QStringLiteral("Stage right"),
                       ReferenceStore::defaultColor(1), {}};
    ref.ptzs = {a, b};
    CHECK(store.saveReferences({ref}));
    const QVector<ReferenceCameraConfig> loaded = store.loadReferences();
    CHECK(loaded.size() == 1);
    if (loaded.size() == 1) {
        const ReferenceCameraConfig &l = loaded.first();
        CHECK(l.id == ref.id && l.name == ref.name && l.sourceUuid == ref.sourceUuid);
        CHECK(l.sourceKind == ref.sourceKind && l.selectedPtz == 1 && l.avoidProgram);
        CHECK(std::abs(l.depthBlend - 0.25) < 1e-9);
        CHECK(l.ptzs.size() == 2);
        CHECK(l.ptzs.size() == 2 && l.ptzs[0].extraSourceUuids == QStringList{QStringLiteral("ndi-uuid")});
        CHECK(l.ptzs.size() == 2 && l.ptzs[1].color == ReferenceStore::defaultColor(1));
    }

    // FOV model per PTZ, found again through the fallback host key
    refcam::FovModel fov({refcam::FovSample{0.0, -2.6, 1.2}, refcam::FovSample{1.0, -30.0, 14.0}});
    CHECK(store.saveFovModel(a.fallbackHostKey, fov));
    refcam::FovModel fovBack;
    CHECK(store.loadFovModel(a.cameraKey, a.fallbackHostKey, fovBack));
    CHECK(fovBack.samples().size() == 2);
    CHECK(std::abs(fovBack.panGain(0.5) - fov.panGain(0.5)) < 1e-9);

    // Calibration of a (reference, PTZ) pair: points + flags survive, the re-fitted
    // mapping gives identical predictions
    refcam::PairCalibration cal;
    cal.referenceId = ref.id.toStdString();
    cal.ptzKey = a.cameraKey.toStdString();
    cal.refWidth = 1920;
    cal.refHeight = 1080;
    cal.kind = refcam::ModelKind::Poly2;
    for (int i = 0; i < 9; ++i) {
        refcam::CalPoint p;
        p.u = 0.1 + 0.1 * i;
        p.v = 0.2 + 0.07 * ((i * 5) % 9);
        p.pan = -0.4 + 0.09 * p.u + 0.02 * p.v * p.v;
        p.tilt = 0.3 - 0.2 * p.v + 0.01 * p.u * p.v;
        p.layer = (i == 8) ? 1 : 0;
        p.enabled = (i != 4);
        p.automatic = (i % 2) == 0;
        cal.points.push_back(p);
    }
    CHECK(store.saveCalibration(cal));
    refcam::PairCalibration back;
    CHECK(store.loadCalibration(ref.id, a.cameraKey, a.fallbackHostKey, back));
    CHECK(back.points.size() == cal.points.size());
    CHECK(back.kind == refcam::ModelKind::Poly2 && back.refWidth == 1920);
    bool same = back.points.size() == cal.points.size();
    for (size_t i = 0; same && i < cal.points.size(); ++i) {
        const refcam::CalPoint &x = cal.points[i];
        const refcam::CalPoint &y = back.points[i];
        same = std::abs(x.u - y.u) < 1e-12 && std::abs(x.pan - y.pan) < 1e-12 && x.layer == y.layer &&
               x.enabled == y.enabled && x.automatic == y.automatic;
    }
    CHECK(same);
    refcam::RefPtzMapping m1, m2;
    CHECK(m1.fit(cal, &fov) && m2.fit(back, &fov));
    double p1 = 0.0, t1 = 0.0, p2 = 0.0, t2 = 0.0;
    CHECK(m1.refToPtz(0.33, 0.44, 0.0, p1, t1) && m2.refToPtz(0.33, 0.44, 0.0, p2, t2));
    CHECK(std::abs(p1 - p2) < 1e-12 && std::abs(t1 - t2) < 1e-12);
    CHECK(!store.loadCalibration(QStringLiteral("other"), a.cameraKey, QString(), back));
    CHECK(store.removeCalibration(ref.id, a.cameraKey));
    CHECK(!store.loadCalibration(ref.id, a.cameraKey, QString(), back));

    // Panorama metadata keeps the measured scale
    PanoramaStore pstore(QDir(tmp.path()).filePath(QStringLiteral("cameras")));
    CameraPtzProfile prof;
    prof.cameraKey = QStringLiteral("pano_gain_test");
    PanoramaMeta meta;
    meta.width = 100;
    meta.height = 50;
    meta.cols = 1;
    meta.rows = 1;
    meta.panGain = -2.5;
    meta.tiltGain = 1.25;
    meta.rowPanGains = {2.5};
    meta.tiltRadPerUnit = 0.78;
    meta.tiltHorizon = 0.05;
    meta.scaleSource = QStringLiteral("measured");
    PanoramaTileMeta tm;
    tm.tileW = 100;
    tm.tileH = 50;
    tm.centerX = 50;
    tm.centerY = 25;
    meta.tiles.push_back(tm);
    QImage img(100, 50, QImage::Format_RGB32);
    img.fill(Qt::gray);
    CHECK(pstore.savePanorama(prof, img, meta));
    CameraPtzProfile lp;
    QImage li;
    CHECK(pstore.loadProfile(prof.cameraKey, QString(), lp, li));
    CHECK(std::abs(lp.panorama.panGain + 2.5) < 1e-9 && std::abs(lp.panorama.tiltGain - 1.25) < 1e-9);
    CHECK(lp.panorama.rowPanGains.size() == 1 && std::abs(lp.panorama.tiltRadPerUnit - 0.78) < 1e-9);
    CHECK(lp.panorama.scaleSource == QStringLiteral("measured"));

    // Gray conversions
    const refcam::GrayFrame g = refcam::toGrayFrame(img, 40);
    CHECK(g.width == 40 && g.height == 20);
    CHECK(refcam::toQImage(g).size() == QSize(40, 20));
}

void testImagingParsers()
{
    const QByteArray services = R"(<?xml version="1.0"?><s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope"
        xmlns:tds="http://www.onvif.org/ver10/device/wsdl"><s:Body><tds:GetServicesResponse>
        <tds:Service><tds:Namespace>http://www.onvif.org/ver10/media/wsdl</tds:Namespace><tds:XAddr>http://10.0.0.5/onvif/media</tds:XAddr></tds:Service>
        <tds:Service><tds:Namespace>http://www.onvif.org/ver20/imaging/wsdl</tds:Namespace><tds:XAddr>http://10.0.0.5/onvif/imaging</tds:XAddr></tds:Service>
        <tds:Service><tds:Namespace>http://www.onvif.org/ver20/ptz/wsdl</tds:Namespace><tds:XAddr>http://10.0.0.5/onvif/ptz</tds:XAddr></tds:Service>
        </tds:GetServicesResponse></s:Body></s:Envelope>)";
    CHECK(OnvifClient::parseImagingServiceUrl(services) == QStringLiteral("http://10.0.0.5/onvif/imaging"));
    CHECK(OnvifClient::parseMediaServiceUrlAny(services) == QStringLiteral("http://10.0.0.5/onvif/media"));

    const QByteArray caps = R"(<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tt="http://www.onvif.org/ver10/schema"><s:Body>
        <tds:GetCapabilitiesResponse xmlns:tds="http://www.onvif.org/ver10/device/wsdl"><tds:Capabilities>
        <tt:Imaging><tt:XAddr>http://10.0.0.7/onvif/Imaging</tt:XAddr></tt:Imaging>
        <tt:Media><tt:XAddr>http://10.0.0.7/onvif/Media</tt:XAddr></tt:Media>
        </tds:Capabilities></tds:GetCapabilitiesResponse></s:Body></s:Envelope>)";
    CHECK(OnvifClient::parseImagingServiceUrl(caps) == QStringLiteral("http://10.0.0.7/onvif/Imaging"));
    CHECK(OnvifClient::parseMediaServiceUrlAny(caps) == QStringLiteral("http://10.0.0.7/onvif/Media"));

    const QByteArray sources = R"(<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:trt="http://www.onvif.org/ver10/media/wsdl"><s:Body>
        <trt:GetVideoSourcesResponse><trt:VideoSources token="VideoSource_1"><tt:Framerate xmlns:tt="http://www.onvif.org/ver10/schema">30</tt:Framerate></trt:VideoSources>
        </trt:GetVideoSourcesResponse></s:Body></s:Envelope>)";
    CHECK(OnvifClient::parseVideoSourceTokens(sources) == QStringList{QStringLiteral("VideoSource_1")});

    const QByteArray settings = R"(<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tt="http://www.onvif.org/ver10/schema"><s:Body>
        <timg:GetImagingSettingsResponse xmlns:timg="http://www.onvif.org/ver20/imaging/wsdl"><timg:ImagingSettings>
        <tt:Brightness>50</tt:Brightness><tt:IrCutFilter>AUTO</tt:IrCutFilter></timg:ImagingSettings>
        </timg:GetImagingSettingsResponse></s:Body></s:Envelope>)";
    CHECK(OnvifClient::parseIrCutFilterMode(settings) == QStringLiteral("AUTO"));

    const QByteArray options = R"(<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:tt="http://www.onvif.org/ver10/schema"><s:Body>
        <timg:GetOptionsResponse xmlns:timg="http://www.onvif.org/ver20/imaging/wsdl"><timg:ImagingOptions>
        <tt:IrCutFilterModes>ON</tt:IrCutFilterModes><tt:IrCutFilterModes>OFF</tt:IrCutFilterModes><tt:IrCutFilterModes>AUTO</tt:IrCutFilterModes>
        </timg:ImagingOptions></timg:GetOptionsResponse></s:Body></s:Envelope>)";
    const QStringList modes = OnvifClient::parseIrCutFilterModes(options);
    CHECK(modes == (QStringList{QStringLiteral("ON"), QStringLiteral("OFF"), QStringLiteral("AUTO")}));

    IrCutInfo info;
    info.imagingUrl = QStringLiteral("http://x/imaging");
    info.videoSourceToken = QStringLiteral("VideoSource_1");
    info.modes = modes;
    CHECK(info.supported());
    info.modes = QStringList{QStringLiteral("AUTO")};
    CHECK(!info.supported());

    const QString body = OnvifClient::buildSetIrCutFilterBody(QStringLiteral("Src<1>"), QStringLiteral("off"));
    CHECK(body.contains(QStringLiteral("<tt:IrCutFilter>OFF</tt:IrCutFilter>")));
    CHECK(body.contains(QStringLiteral("<timg:VideoSourceToken>Src&lt;1&gt;</timg:VideoSourceToken>")));
    CHECK(body.contains(QStringLiteral("<timg:ForcePersistence>false</timg:ForcePersistence>")));
}

} // namespace

int runExtraTests(bool verbose)
{
    g_verb = verbose;
    g_fail = 0;
    std::printf("  [panorama click regression]\n");
    testPanoramaClickRegression();
    std::printf("  [persistence]\n");
    testPersistence();
    std::printf("  [ONVIF imaging parsers]\n");
    testImagingParsers();
    return g_fail;
}
