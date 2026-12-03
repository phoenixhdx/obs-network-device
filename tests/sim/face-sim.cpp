#include "sim/face-sim.hpp"

#include "facetrack/face-decoders.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

namespace netdev::sim {

namespace {

V3 cross(V3 a, V3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// Rows 1..15 of a 16x16 Sylvester-Hadamard matrix: zero mean, mutually orthogonal.
int identityBit(int identity, int cell)
{
    const int row = 1 + (identity % 15);
    int v = row & cell, parity = 0;
    while (v) {
        parity ^= (v & 1);
        v >>= 1;
    }
    return parity;
}

bool isFacePixel(const uint8_t *p)
{
    return p[0] > 150 && p[2] > 150 && p[0] - p[1] > 70;
}

} // namespace

bool Pillar::hits(V3 o, V3 d, double maxT) const
{
    if (!enabled) {
        return false;
    }
    // Slab test in x and z (infinite in y).
    double t0 = 0.0, t1 = maxT;
    const double lo[2] = {x0, z0}, hi[2] = {x1, z1};
    const double oo[2] = {o.x, o.z}, dd[2] = {d.x, d.z};
    for (int k = 0; k < 2; ++k) {
        if (std::abs(dd[k]) < 1e-12) {
            if (oo[k] < lo[k] || oo[k] > hi[k]) {
                return false;
            }
            continue;
        }
        double a = (lo[k] - oo[k]) / dd[k], b = (hi[k] - oo[k]) / dd[k];
        if (a > b) {
            std::swap(a, b);
        }
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
        if (t0 > t1) {
            return false;
        }
    }
    return true;
}

bool projectFace(const Pinhole &cam, const SimPerson &p, double t, facetrack::Box &box)
{
    const V3 c = p.head(t);
    double cx, cy;
    if (!cam.project(c, cx, cy)) {
        return false;
    }
    const double dist = norm(c - cam.pos);
    const double hw = 0.5 * p.faceWidth / dist * cam.fx();
    const double hh = 0.5 * p.faceHeight / dist * cam.fx();
    box = facetrack::Box{(cx - hw) / cam.width, (cy - hh) / cam.height, 2 * hw / cam.width, 2 * hh / cam.height};
    return true;
}

RgbFrame renderFaces(const Pinhole &cam, const FaceScene &scene, double t, std::mt19937 &rng, double noiseSigma)
{
    RgbFrame f(cam.width, cam.height);
    std::vector<double> lum(static_cast<size_t>(cam.width) * cam.height, 0.0);
    if (scene.texturedBackground) {
        std::mt19937 quiet(1);
        const GrayFrame g = render(cam, scene.room, quiet, 0.0, true);
        for (size_t i = 0; i < lum.size(); ++i) {
            lum[i] = g.data[i];
        }
    } else {
        for (int y = 0; y < cam.height; ++y) {
            for (int x = 0; x < cam.width; ++x) {
                lum[static_cast<size_t>(y) * cam.width + x] = 90.0 + 50.0 * y / cam.height + 15.0 * std::sin(x * 0.05);
            }
        }
    }
    // Pillar (dark) - drawn over the room.
    if (scene.pillar.enabled) {
        for (int y = 0; y < cam.height; ++y) {
            for (int x = 0; x < cam.width; ++x) {
                const V3 d = cam.rayDir(x + 0.5, y + 0.5);
                if (scene.pillar.hits(cam.pos, d, 1e3)) {
                    lum[static_cast<size_t>(y) * cam.width + x] = 45.0;
                }
            }
        }
    }
    std::normal_distribution<double> noise(0.0, std::max(1e-9, noiseSigma));
    for (size_t i = 0; i < lum.size(); ++i) {
        const double v = lum[i] + (noiseSigma > 0 ? noise(rng) : 0.0);
        const uint8_t g = static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
        f.data[i * 3] = f.data[i * 3 + 1] = f.data[i * 3 + 2] = g;
    }
    // Faces, far to near.
    std::vector<const SimPerson *> order;
    for (const SimPerson &p : scene.people) {
        if (p.visible) {
            order.push_back(&p);
        }
    }
    std::sort(order.begin(), order.end(), [&](const SimPerson *a, const SimPerson *b) {
        return norm(a->head(t) - cam.pos) > norm(b->head(t) - cam.pos);
    });
    std::uniform_real_distribution<double> jit(-6.0, 6.0);
    for (const SimPerson *p : order) {
        facetrack::Box b;
        if (!projectFace(cam, *p, t, b)) {
            continue;
        }
        const V3 c = p->head(t);
        const V3 n = normalize(cam.pos - c);
        const V3 r = normalize(cross(n, V3{0, 1, 0}));
        const V3 u = cross(r, n);
        const int x0 = std::max(0, static_cast<int>(std::floor(b.x * cam.width)) - 2);
        const int x1 = std::min(cam.width - 1, static_cast<int>(std::ceil(b.right() * cam.width)) + 2);
        const int y0 = std::max(0, static_cast<int>(std::floor(b.y * cam.height)) - 2);
        const int y1 = std::min(cam.height - 1, static_cast<int>(std::ceil(b.bottom() * cam.height)) + 2);
        const double hw = 0.5 * p->faceWidth, hh = 0.5 * p->faceHeight;
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const V3 d = cam.rayDir(x + 0.5, y + 0.5);
                const double den = dot(d, n);
                if (std::abs(den) < 1e-9) {
                    continue;
                }
                const double tt = dot(c - cam.pos, n) / den;
                if (tt <= 0.0) {
                    continue;
                }
                const V3 hit = cam.pos + d * tt;
                const double a = dot(hit - c, r), bb = dot(hit - c, u);
                if ((a / hw) * (a / hw) + (bb / hh) * (bb / hh) > 1.0) {
                    continue;
                }
                if (scene.pillar.hits(cam.pos, d, tt)) {
                    continue;
                }
                int g = 55;
                const double ga = (a + 0.3 * 2 * hw) / (0.6 * 2 * hw);  // 0..1 across the pattern
                const double gb = (0.3 * 2 * hh - bb) / (0.6 * 2 * hh); // 0..1 from the top
                if (ga >= 0.0 && ga < 1.0 && gb >= 0.0 && gb < 1.0) {
                    const int cell = static_cast<int>(gb * 4) * 4 + static_cast<int>(ga * 4);
                    g = identityBit(p->identity, cell) ? 95 : 15;
                }
                uint8_t *px = f.px(x, y);
                px[0] = static_cast<uint8_t>(std::clamp(225.0 + jit(rng), 0.0, 255.0));
                px[1] = static_cast<uint8_t>(std::clamp(g + jit(rng), 0.0, 255.0));
                px[2] = static_cast<uint8_t>(std::clamp(220.0 + jit(rng), 0.0, 255.0));
            }
        }
    }
    return f;
}

std::vector<facetrack::FaceDetection> SyntheticFaceDetector::detect(const RgbFrame &frame)
{
    std::vector<facetrack::FaceDetection> out;
    const int w = frame.width, h = frame.height;
    std::vector<int> label(static_cast<size_t>(w) * h, 0);
    std::vector<int> stack;
    int next = 1;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = static_cast<size_t>(y) * w + x;
            if (label[i] || !isFacePixel(frame.px(x, y))) {
                continue;
            }
            int bx0 = x, bx1 = x, by0 = y, by1 = y, area = 0;
            stack.assign(1, static_cast<int>(i));
            label[i] = next;
            while (!stack.empty()) {
                const int k = stack.back();
                stack.pop_back();
                const int kx = k % w, ky = k / w;
                ++area;
                bx0 = std::min(bx0, kx);
                bx1 = std::max(bx1, kx);
                by0 = std::min(by0, ky);
                by1 = std::max(by1, ky);
                const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                for (const auto &o : nb) {
                    const int nx = kx + o[0], ny = ky + o[1];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                        continue;
                    }
                    const size_t ni = static_cast<size_t>(ny) * w + nx;
                    if (!label[ni] && isFacePixel(frame.px(nx, ny))) {
                        label[ni] = next;
                        stack.push_back(static_cast<int>(ni));
                    }
                }
            }
            ++next;
            if (area < minAreaPx) {
                continue;
            }
            facetrack::FaceDetection d;
            d.box = facetrack::Box{static_cast<double>(bx0) / w, static_cast<double>(by0) / h,
                                   static_cast<double>(bx1 - bx0 + 1) / w, static_cast<double>(by1 - by0 + 1) / h};
            if (jitter > 0.0) {
                std::normal_distribution<double> n(0.0, jitter);
                const double cx = d.box.cx() + n(rng) * d.box.w, cy = d.box.cy() + n(rng) * d.box.h;
                const double k = 1.0 + n(rng);
                d.box = facetrack::Box::fromCenter(cx, cy, d.box.w * k, d.box.h * k);
            }
            d.score = std::min(1.0, area / (0.785 * (bx1 - bx0 + 1) * (by1 - by0 + 1)));
            facetrack::landmarksFromBox(d);
            out.push_back(d);
        }
    }
    return out;
}

bool SyntheticFaceEmbedder::embed(const RgbFrame &frame, const facetrack::FaceDetection &det, facetrack::Embedding &out)
{
    out.assign(16, 0.0f);
    double mean = 0.0;
    int used = 0;
    for (int cy = 0; cy < 4; ++cy) {
        for (int cx = 0; cx < 4; ++cx) {
            const double u0 = det.box.x + det.box.w * (0.2 + 0.15 * cx), u1 = u0 + det.box.w * 0.15;
            const double v0 = det.box.y + det.box.h * (0.2 + 0.15 * cy), v1 = v0 + det.box.h * 0.15;
            double s = 0.0;
            int n = 0;
            const int px0 = static_cast<int>(std::floor(u0 * frame.width + 0.35));
            const int px1 = static_cast<int>(std::ceil(u1 * frame.width - 0.35));
            const int py0 = static_cast<int>(std::floor(v0 * frame.height + 0.35));
            const int py1 = static_cast<int>(std::ceil(v1 * frame.height - 0.35));
            for (int y = std::max(0, py0); y < std::min(frame.height, std::max(py1, py0 + 1)); ++y) {
                for (int x = std::max(0, px0); x < std::min(frame.width, std::max(px1, px0 + 1)); ++x) {
                    const uint8_t *p = frame.px(x, y);
                    if (isFacePixel(p)) {
                        s += p[1];
                        ++n;
                    }
                }
            }
            const double v = n ? s / n : 55.0;
            out[static_cast<size_t>(cy * 4 + cx)] = static_cast<float>(v);
            mean += v;
            ++used;
        }
    }
    mean /= std::max(1, used);
    for (float &v : out) {
        v = static_cast<float>(v - mean);
    }
    facetrack::l2Normalize(out);
    return true;
}

facetrack::FaceEngine makeSyntheticEngine(bool withEmbedder)
{
    facetrack::FaceEngine e;
    e.detector = std::make_unique<SyntheticFaceDetector>();
    if (withEmbedder) {
        e.embedder = std::make_unique<SyntheticFaceEmbedder>();
    }
    e.info = "synthetic";
    return e;
}

void SimPtzMotor::continuous(double sp, double st, double sz)
{
    m_abs = false;
    m_cmdP = std::clamp(sp, -1.0, 1.0) * panSpeedAt1;
    m_cmdT = std::clamp(st, -1.0, 1.0) * tiltSpeedAt1;
    m_cmdZ = std::clamp(sz, -1.0, 1.0) * zoomSpeedAt1;
    ++commands;
}

void SimPtzMotor::absolute(const PtzPose &target, double speed)
{
    m_abs = true;
    m_target = target;
    m_absZoom = target.hasZoom;
    m_absSpeed = std::clamp(speed, 0.05, 1.0);
    ++commands;
}

void SimPtzMotor::stop()
{
    m_abs = false;
    m_cmdP = m_cmdT = m_cmdZ = 0.0;
    ++commands;
}

void SimPtzMotor::advance(double dt)
{
    PtzPose &s = m_ptz->state;
    double wantP = m_cmdP, wantT = m_cmdT, wantZ = m_cmdZ;
    if (m_abs) {
        const auto toward = [&](double cur, double tgt, double vmax, double a) {
            const double d = tgt - cur;
            const double v = std::min(vmax, std::sqrt(2.0 * a * std::abs(d)));
            return std::abs(d) < 1e-5 ? 0.0 : (d > 0 ? v : -v);
        };
        wantP = toward(s.pan, m_target.pan, m_absSpeed * panSpeedAt1, accel);
        wantT = toward(s.tilt, m_target.tilt, m_absSpeed * tiltSpeedAt1, accel);
        wantZ = m_absZoom ? toward(s.zoom, m_target.zoom, zoomSpeedAt1, zoomAccel) : 0.0;
    }
    const double a = accel * dt, az = zoomAccel * dt;
    m_vp += std::clamp(wantP - m_vp, -a, a);
    m_vt += std::clamp(wantT - m_vt, -a, a);
    m_vz += std::clamp(wantZ - m_vz, -az, az);
    s.pan = std::clamp(s.pan + m_vp * dt, -1.0, 1.0);
    s.tilt = std::clamp(s.tilt + m_vt * dt, -1.0, 1.0);
    s.zoom = std::clamp(s.zoom + m_vz * dt, 0.0, 1.0);
    s.hasZoom = true;
}

} // namespace netdev::sim
