#include "sim/ptz-sim.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace netdev::sim {

namespace {

constexpr double kPi = 3.14159265358979323846;
double rad(double deg)
{
    return deg * kPi / 180.0;
}

double hashLattice(int64_t ix, int64_t iy, int seed)
{
    uint64_t h = static_cast<uint64_t>(ix) * 0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(iy) * 0xC2B2AE3D27D4EB4Full ^
                 static_cast<uint64_t>(seed) * 0x165667B19E3779F9ull;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return static_cast<double>(h & 0xFFFFFF) / static_cast<double>(0xFFFFFF) * 2.0 - 1.0;
}

double valueNoise(double x, double y, int seed)
{
    const double fx = std::floor(x), fy = std::floor(y);
    const int64_t ix = static_cast<int64_t>(fx), iy = static_cast<int64_t>(fy);
    double tx = x - fx, ty = y - fy;
    tx = tx * tx * (3.0 - 2.0 * tx);
    ty = ty * ty * (3.0 - 2.0 * ty);
    const double a = hashLattice(ix, iy, seed), b = hashLattice(ix + 1, iy, seed);
    const double c = hashLattice(ix, iy + 1, seed), d = hashLattice(ix + 1, iy + 1, seed);
    return (a + (b - a) * tx) * (1.0 - ty) + (c + (d - c) * tx) * ty;
}

double texture(double a, double b, int seed)
{
    static const double scales[6] = {1.2, 0.5, 0.2, 0.08, 0.03, 0.012};
    static const double amps[6] = {0.45, 0.35, 0.3, 0.25, 0.22, 0.18};
    double s = 0.0;
    for (int k = 0; k < 6; ++k) {
        s += amps[k] * valueNoise(a / scales[k], b / scales[k], seed + 31 * k);
    }
    return s;
}

} // namespace

double dot(V3 a, V3 b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
double norm(V3 a)
{
    return std::sqrt(dot(a, a));
}
V3 normalize(V3 a)
{
    const double n = norm(a);
    return n > 0 ? a * (1.0 / n) : a;
}

V3 M3::operator*(V3 v) const
{
    return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z, m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
            m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
}

M3 M3::operator*(const M3 &o) const
{
    M3 r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r.m[i][j] = 0.0;
            for (int k = 0; k < 3; ++k) {
                r.m[i][j] += m[i][k] * o.m[k][j];
            }
        }
    }
    return r;
}

M3 M3::transposed() const
{
    M3 r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r.m[i][j] = m[j][i];
        }
    }
    return r;
}

M3 yawDeg(double deg)
{
    const double c = std::cos(rad(deg)), s = std::sin(rad(deg));
    M3 r;
    r.m[0][0] = c;
    r.m[0][2] = s;
    r.m[2][0] = -s;
    r.m[2][2] = c;
    return r;
}

M3 pitchDeg(double deg)
{
    const double c = std::cos(rad(deg)), s = std::sin(rad(deg));
    M3 r;
    r.m[1][1] = c;
    r.m[1][2] = s;
    r.m[2][1] = -s;
    r.m[2][2] = c;
    return r;
}

M3 rollDeg(double deg)
{
    const double c = std::cos(rad(deg)), s = std::sin(rad(deg));
    M3 r;
    r.m[0][0] = c;
    r.m[0][1] = -s;
    r.m[1][0] = s;
    r.m[1][1] = c;
    return r;
}

V3 Scene::hit(V3 o, V3 d) const
{
    double tBest = 1e30;
    const auto tryT = [&](double t) {
        if (t > 1e-6 && t < tBest) {
            tBest = t;
        }
    };
    if (std::abs(d.x) > 1e-12) {
        tryT((minX - o.x) / d.x);
        tryT((maxX - o.x) / d.x);
    }
    if (std::abs(d.y) > 1e-12) {
        tryT((floorY - o.y) / d.y);
        tryT((ceilY - o.y) / d.y);
    }
    if (std::abs(d.z) > 1e-12) {
        tryT((backZ - o.z) / d.z);
        tryT((frontZ - o.z) / d.z);
    }
    return o + d * tBest;
}

double Scene::shade(V3 o, V3 d) const
{
    double tBest = 1e30;
    int face = -1;
    const auto tryT = [&](double t, int f) {
        if (t > 1e-6 && t < tBest) {
            tBest = t;
            face = f;
        }
    };
    if (std::abs(d.x) > 1e-12) {
        tryT((minX - o.x) / d.x, 0);
        tryT((maxX - o.x) / d.x, 1);
    }
    if (std::abs(d.y) > 1e-12) {
        tryT((floorY - o.y) / d.y, 2);
        tryT((ceilY - o.y) / d.y, 3);
    }
    if (std::abs(d.z) > 1e-12) {
        tryT((backZ - o.z) / d.z, 4);
        tryT((frontZ - o.z) / d.z, 5);
    }
    if (face < 0) {
        return 0.0;
    }
    const V3 p = o + d * tBest;
    double a = 0.0, b = 0.0;
    double base = 120.0;
    switch (face) {
    case 0:
    case 1:
        a = p.z;
        b = p.y;
        base = 105.0;
        break;
    case 2:
        a = p.x;
        b = p.z;
        base = 80.0;
        break;
    case 3:
        a = p.x;
        b = p.z;
        base = 150.0;
        break;
    default:
        a = p.x;
        b = p.y;
        base = 125.0;
        break;
    }
    if (lampOn && norm(p - lamp) < lampRadius) {
        return 255.0;
    }
    const double v = base + 70.0 * texture(a, b, seed + face * 101);
    return std::clamp(v, 5.0, 235.0);
}

double Pinhole::fx() const
{
    return 0.5 * width / std::tan(rad(hfovDeg) * 0.5);
}

bool Pinhole::project(V3 world, double &px, double &py) const
{
    const V3 c = R.transposed() * (world - pos);
    if (c.z <= 1e-6) {
        return false;
    }
    const double xn = c.x / c.z, yn = c.y / c.z;
    const double r2 = xn * xn + yn * yn;
    const double f = 1.0 + k1 * r2;
    px = 0.5 * width + fx() * xn * f;
    py = 0.5 * height - fx() * yn * f;
    return true;
}

V3 Pinhole::rayDir(double px, double py) const
{
    const double xd = (px - 0.5 * width) / fx();
    const double yd = -(py - 0.5 * height) / fx();
    double xn = xd, yn = yd;
    for (int i = 0; i < 20 && k1 != 0.0; ++i) {
        const double r2 = xn * xn + yn * yn;
        xn = xd / (1.0 + k1 * r2);
        yn = yd / (1.0 + k1 * r2);
    }
    return normalize(R * V3{xn, yn, 1.0});
}

GrayFrame render(const Pinhole &cam, const Scene &scene, std::mt19937 &rng, double noiseSigma, bool seesIr)
{
    GrayFrame f(cam.width, cam.height);
    std::normal_distribution<double> noise(0.0, std::max(1e-9, noiseSigma));
    std::vector<double> buf(static_cast<size_t>(cam.width) * cam.height);
    for (int y = 0; y < cam.height; ++y) {
        for (int x = 0; x < cam.width; ++x) {
            buf[static_cast<size_t>(y) * cam.width + x] = scene.shade(cam.pos, cam.rayDir(x + 0.5, y + 0.5));
        }
    }
    if (scene.ledOn && (!scene.ledInfrared || seesIr)) {
        double lx, ly;
        if (cam.project(scene.led, lx, ly)) {
            const double dist = norm(scene.led - cam.pos);
            const double sigma = std::max(0.7, scene.ledRadius / dist * cam.fx());
            const int r = static_cast<int>(std::ceil(sigma * 9.0)) + 2;
            for (int y = static_cast<int>(ly) - r; y <= static_cast<int>(ly) + r; ++y) {
                for (int x = static_cast<int>(lx) - r; x <= static_cast<int>(lx) + r; ++x) {
                    if (x < 0 || y < 0 || x >= cam.width || y >= cam.height) {
                        continue;
                    }
                    const double dx = x + 0.5 - lx, dy = y + 0.5 - ly;
                    const double d2 = dx * dx + dy * dy;
                    const double core = 400.0 * scene.ledBrightness * std::exp(-d2 / (2.0 * sigma * sigma));
                    const double glow = 50.0 * scene.ledBrightness * std::exp(-d2 / (2.0 * 9.0 * sigma * sigma));
                    buf[static_cast<size_t>(y) * cam.width + x] += core + glow;
                }
            }
        }
    }
    for (size_t i = 0; i < buf.size(); ++i) {
        const double v = buf[i] + (noiseSigma > 0 ? noise(rng) : 0.0);
        f.data[i] = static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
    }
    return f;
}

M3 SimPtz::mount() const
{
    return yawDeg(mountYaw) * pitchDeg(mountPitch) * rollDeg(mountRoll);
}

double SimPtz::hfovDeg(double zoom) const
{
    const double f0 = 0.5 / std::tan(rad(hfovWideDeg) * 0.5);
    const double f = f0 * (1.0 + (maxMag - 1.0) * std::clamp(zoom, 0.0, 1.0));
    return 2.0 * std::atan(0.5 / f) * 180.0 / kPi;
}

Pinhole SimPtz::cameraAt(const PtzPose &p) const
{
    Pinhole c;
    c.width = width;
    c.height = height;
    c.hfovDeg = hfovDeg(p.zoom);
    c.pos = pos;
    c.R = mount() * yawDeg(panSign * p.pan * panDegPerUnit) * pitchDeg(tiltSign * p.tilt * tiltDegPerUnit);
    return c;
}

void SimPtz::moveTo(const PtzPose &cmd, std::mt19937 &rng)
{
    std::normal_distribution<double> n(0.0, std::max(1e-12, positionNoise));
    state.pan = std::clamp(cmd.pan + (positionNoise > 0 ? n(rng) : 0.0), -1.0, 1.0);
    state.tilt = std::clamp(cmd.tilt + (positionNoise > 0 ? n(rng) : 0.0), -1.0, 1.0);
    if (cmd.hasZoom) {
        state.zoom = std::clamp(cmd.zoom, 0.0, 1.0);
    }
    state.hasZoom = true;
}

GrayFrame SimPtz::capture(const Scene &scene, std::mt19937 &rng) const
{
    return render(cameraAt(state), scene, rng, noiseSigma, seesIr);
}

void SimPtz::anglesToCenter(V3 world, double &pan, double &tilt) const
{
    const V3 d = mount().transposed() * (world - pos);
    const double a = std::atan2(d.x, d.z) * 180.0 / kPi;
    const double b = std::atan2(d.y, std::hypot(d.x, d.z)) * 180.0 / kPi;
    pan = a / (panSign * panDegPerUnit);
    tilt = b / (tiltSign * tiltDegPerUnit);
}

double SimPtz::truePanGain(double zoom) const
{
    const double f = 0.5 / std::tan(rad(hfovDeg(zoom)) * 0.5); // focal in image widths
    return -panSign * f * rad(panDegPerUnit);
}

double SimPtz::trueTiltGain(double zoom) const
{
    const double fH = 0.5 / std::tan(rad(hfovDeg(zoom)) * 0.5) * width / height; // focal in image heights
    return tiltSign * fH * rad(tiltDegPerUnit);
}

refcam::PtzStep runProcess(refcam::PtzProcess &proc, SimPtz &ptz, const Scene &scene, std::mt19937 &rng,
                           int maxSteps, DriveStats *stats)
{
    using K = refcam::PtzStep::Kind;
    refcam::PtzStep st = proc.begin(ptz.reported());
    for (int i = 0; i < maxSteps; ++i) {
        if (st.kind == K::Move) {
            ptz.moveTo(st.target, rng);
            if (stats) {
                ++stats->moves;
            }
            st = proc.afterMove(ptz.reported());
        } else if (st.kind == K::Capture) {
            if (stats) {
                ++stats->captures;
            }
            st = proc.afterCapture(ptz.capture(scene, rng));
        } else {
            return st;
        }
    }
    return refcam::PtzStep::failed("simulator: step budget exhausted");
}

V3 pointOnRay(const Pinhole &cam, double u, double v, double depth)
{
    const V3 d = cam.rayDir(u * cam.width, v * cam.height);
    const double t = (depth - cam.pos.z) / d.z;
    return cam.pos + d * t;
}

} // namespace netdev::sim
