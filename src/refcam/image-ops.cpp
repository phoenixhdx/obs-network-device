#include "refcam/image-ops.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace netdev::refcam {

namespace {

constexpr double kPi = 3.14159265358979323846;

int nextPow2(int v)
{
    int p = 1;
    while (p < v) {
        p <<= 1;
    }
    return p;
}

using Cplx = std::complex<double>;

// In-place iterative radix-2 FFT. n must be a power of two.
void fft1d(Cplx *data, int n, int stride, bool inverse)
{
    // Bit reversal permutation
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(data[static_cast<size_t>(i) * stride], data[static_cast<size_t>(j) * stride]);
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const double ang = 2.0 * kPi / static_cast<double>(len) * (inverse ? 1.0 : -1.0);
        const Cplx wlen(std::cos(ang), std::sin(ang));
        for (int i = 0; i < n; i += len) {
            Cplx w(1.0, 0.0);
            for (int k = 0; k < len / 2; ++k) {
                Cplx &a = data[static_cast<size_t>(i + k) * stride];
                Cplx &b = data[static_cast<size_t>(i + k + len / 2) * stride];
                const Cplx u = a;
                const Cplx v = b * w;
                a = u + v;
                b = u - v;
                w *= wlen;
            }
        }
    }
}

void fft2d(std::vector<Cplx> &buf, int w, int h, bool inverse)
{
    for (int y = 0; y < h; ++y) {
        fft1d(&buf[static_cast<size_t>(y) * w], w, 1, inverse);
    }
    for (int x = 0; x < w; ++x) {
        fft1d(&buf[static_cast<size_t>(x)], h, w, inverse);
    }
}

std::vector<Cplx> windowedSpectrum(const GrayFrame &f, int w, int h)
{
    const GrayFrame r = resizeGray(f, w, h);
    double mean = 0.0;
    for (uint8_t v : r.data) {
        mean += v;
    }
    mean /= static_cast<double>(std::max<size_t>(1, r.data.size()));

    std::vector<double> wx(static_cast<size_t>(w));
    std::vector<double> wy(static_cast<size_t>(h));
    for (int x = 0; x < w; ++x) {
        wx[static_cast<size_t>(x)] = 0.5 - 0.5 * std::cos(2.0 * kPi * (x + 0.5) / w);
    }
    for (int y = 0; y < h; ++y) {
        wy[static_cast<size_t>(y)] = 0.5 - 0.5 * std::cos(2.0 * kPi * (y + 0.5) / h);
    }

    std::vector<Cplx> buf(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double v = (static_cast<double>(r.at(x, y)) - mean) * wx[static_cast<size_t>(x)] *
                             wy[static_cast<size_t>(y)];
            buf[static_cast<size_t>(y) * w + x] = Cplx(v, 0.0);
        }
    }
    fft2d(buf, w, h, false);
    return buf;
}

double parabolicOffset(double ym, double y0, double yp)
{
    const double denom = ym - 2.0 * y0 + yp;
    if (std::abs(denom) < 1e-12) {
        return 0.0;
    }
    return std::clamp(0.5 * (ym - yp) / denom, -0.5, 0.5);
}

} // namespace

GrayFrame resizeGray(const GrayFrame &src, int dstW, int dstH)
{
    GrayFrame out(std::max(1, dstW), std::max(1, dstH));
    if (src.empty()) {
        return out;
    }
    const double sx = static_cast<double>(src.width) / out.width;
    const double sy = static_cast<double>(src.height) / out.height;

    if (sx <= 1.0 && sy <= 1.0) {
        // Upscale / same size: bilinear
        for (int y = 0; y < out.height; ++y) {
            const double fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, src.height - 1.0);
            const int y0 = static_cast<int>(fy);
            const int y1 = std::min(src.height - 1, y0 + 1);
            const double ty = fy - y0;
            for (int x = 0; x < out.width; ++x) {
                const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, src.width - 1.0);
                const int x0 = static_cast<int>(fx);
                const int x1 = std::min(src.width - 1, x0 + 1);
                const double tx = fx - x0;
                const double top = src.at(x0, y0) * (1.0 - tx) + src.at(x1, y0) * tx;
                const double bot = src.at(x0, y1) * (1.0 - tx) + src.at(x1, y1) * tx;
                out.at(x, y) = static_cast<uint8_t>(std::lround(std::clamp(top * (1.0 - ty) + bot * ty, 0.0, 255.0)));
            }
        }
        return out;
    }

    for (int y = 0; y < out.height; ++y) {
        const int y0 = static_cast<int>(std::floor(y * sy));
        const int y1 = std::max(y0 + 1, std::min(src.height, static_cast<int>(std::floor((y + 1) * sy))));
        for (int x = 0; x < out.width; ++x) {
            const int x0 = static_cast<int>(std::floor(x * sx));
            const int x1 = std::max(x0 + 1, std::min(src.width, static_cast<int>(std::floor((x + 1) * sx))));
            unsigned sum = 0;
            unsigned cnt = 0;
            for (int yy = y0; yy < y1 && yy < src.height; ++yy) {
                const uint8_t *row = &src.data[static_cast<size_t>(yy) * src.width];
                for (int xx = x0; xx < x1 && xx < src.width; ++xx) {
                    sum += row[xx];
                    ++cnt;
                }
            }
            out.at(x, y) = static_cast<uint8_t>(cnt ? (sum + cnt / 2) / cnt : 0);
        }
    }
    return out;
}

BlobResult detectBrightBlob(const GrayFrame &frame, const BlobParams &params, const GrayFrame *background)
{
    BlobResult res;
    if (frame.empty()) {
        res.reason = "no image";
        return res;
    }
    const bool useBg = background && !background->empty() && background->width == frame.width &&
                       background->height == frame.height;

    const int w = frame.width;
    const int h = frame.height;
    const size_t n = static_cast<size_t>(w) * h;
    std::vector<uint8_t> work;
    const uint8_t *px = frame.data.data();
    if (useBg) {
        work.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const int d = static_cast<int>(frame.data[i]) - static_cast<int>(background->data[i]);
            work[i] = static_cast<uint8_t>(std::clamp(d, 0, 255));
        }
        px = work.data();
    }

    // Global statistics (subsampled)
    double sum = 0.0;
    double sumSq = 0.0;
    size_t cnt = 0;
    for (size_t i = 0; i < n; i += 3) {
        const double v = px[i];
        sum += v;
        sumSq += v * v;
        ++cnt;
    }
    const double mean = sum / std::max<size_t>(1, cnt);
    const double stdDev = std::sqrt(std::max(0.0, sumSq / std::max<size_t>(1, cnt) - mean * mean));
    const double floorThr = useBg ? std::max(25.0, params.minPeak * 0.35) : params.minPeak;
    double thr = std::max(floorThr, mean + params.kSigma * stdDev);
    thr = std::min(thr, 250.0);
    res.threshold = thr;

    const int maxArea = std::max(params.minAreaPx, static_cast<int>(params.maxAreaFraction * static_cast<double>(n)));

    struct Comp {
        double area = 0.0;
        double sw = 0.0;
        double sx = 0.0;
        double sy = 0.0;
        double peak = 0.0;
        int minX = 0, maxX = 0, minY = 0, maxY = 0;
        bool overflow = false;
        double score = 0.0;
    };

    std::vector<uint8_t> visited(n, 0);
    std::vector<int> stack;
    std::vector<Comp> accepted;
    int rawComponents = 0;
    int rejectedLarge = 0;
    int rejectedShape = 0;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = static_cast<size_t>(y) * w + x;
            if (visited[idx] || px[idx] < thr) {
                continue;
            }
            ++rawComponents;
            Comp c;
            c.minX = c.maxX = x;
            c.minY = c.maxY = y;
            stack.clear();
            stack.push_back(static_cast<int>(idx));
            visited[idx] = 1;
            while (!stack.empty()) {
                const int cur = stack.back();
                stack.pop_back();
                const int cx = cur % w;
                const int cy = cur / w;
                const double v = px[cur];
                const double wgt = v - thr + 1.0;
                c.area += 1.0;
                c.sw += wgt;
                c.sx += wgt * (cx + 0.5);
                c.sy += wgt * (cy + 0.5);
                c.peak = std::max(c.peak, v);
                c.minX = std::min(c.minX, cx);
                c.maxX = std::max(c.maxX, cx);
                c.minY = std::min(c.minY, cy);
                c.maxY = std::max(c.maxY, cy);
                const int nb[4][2] = {{cx - 1, cy}, {cx + 1, cy}, {cx, cy - 1}, {cx, cy + 1}};
                for (const auto &p : nb) {
                    if (p[0] < 0 || p[1] < 0 || p[0] >= w || p[1] >= h) {
                        continue;
                    }
                    const size_t ni = static_cast<size_t>(p[1]) * w + p[0];
                    if (!visited[ni] && px[ni] >= thr) {
                        visited[ni] = 1;
                        stack.push_back(static_cast<int>(ni));
                    }
                }
            }
            if (c.area > maxArea) {
                ++rejectedLarge;
                continue;
            }
            if (c.area < params.minAreaPx) {
                continue;
            }
            const double bw = c.maxX - c.minX + 1.0;
            const double bh = c.maxY - c.minY + 1.0;
            if (c.area >= 6.0) {
                const double elong = std::max(bw, bh) / std::min(bw, bh);
                const double fill = c.area / (bw * bh);
                if (elong > params.maxElongation || fill < params.minFillRatio) {
                    ++rejectedShape;
                    continue;
                }
            }
            c.score = (c.peak - thr + 1.0) * std::sqrt(c.area);
            accepted.push_back(c);
        }
    }

    res.candidates = static_cast<int>(accepted.size());
    if (accepted.empty()) {
        if (rawComponents == 0) {
            res.reason = "nothing brighter than the threshold";
        } else if (rejectedLarge > 0 && rejectedShape == 0) {
            res.reason = "only large bright areas (lamps/windows); try background subtraction";
        } else {
            res.reason = "bright areas rejected by size/shape";
        }
        return res;
    }

    std::sort(accepted.begin(), accepted.end(), [](const Comp &a, const Comp &b) { return a.score > b.score; });
    const Comp &best = accepted.front();
    res.found = true;
    res.x = (best.sx / best.sw) / w;
    res.y = (best.sy / best.sw) / h;
    res.areaPx = best.area;
    res.peak = best.peak;
    res.score = best.score;
    if (accepted.size() > 1 && accepted[1].score >= params.ambiguityRatio * best.score) {
        res.ambiguous = true;
        res.reason = "several bright points of similar strength";
    }
    return res;
}

void BlobStabilizer::push(const BlobResult &r)
{
    m_history.push_back(r);
    while (static_cast<int>(m_history.size()) > m_window) {
        m_history.pop_front();
    }
}

bool BlobStabilizer::isStable() const
{
    if (static_cast<int>(m_history.size()) < m_window) {
        return false;
    }
    for (const BlobResult &r : m_history) {
        if (!r.found || r.ambiguous) {
            return false;
        }
    }
    const Vec2 m = stablePosition();
    for (const BlobResult &r : m_history) {
        if (std::hypot(r.x - m.x, r.y - m.y) > m_tolerance) {
            return false;
        }
    }
    return true;
}

Vec2 BlobStabilizer::stablePosition() const
{
    Vec2 m;
    if (m_history.empty()) {
        return m;
    }
    for (const BlobResult &r : m_history) {
        m.x += r.x;
        m.y += r.y;
    }
    m.x /= static_cast<double>(m_history.size());
    m.y /= static_cast<double>(m_history.size());
    return m;
}

ShiftResult phaseCorrelate(const GrayFrame &a, const GrayFrame &b, int workWidth, double minResponse)
{
    ShiftResult res;
    if (a.empty() || b.empty() || a.width != b.width || a.height != b.height) {
        return res;
    }
    const int w = nextPow2(std::max(16, workWidth));
    const int h = nextPow2(std::max(16, static_cast<int>(std::lround(static_cast<double>(w) * a.height / a.width))));

    std::vector<Cplx> fa = windowedSpectrum(a, w, h);
    const std::vector<Cplx> fb = windowedSpectrum(b, w, h);
    for (size_t i = 0; i < fa.size(); ++i) {
        const Cplx c = std::conj(fa[i]) * fb[i];
        const double mag = std::abs(c);
        fa[i] = (mag > 1e-9) ? c / mag : Cplx(0.0, 0.0);
    }
    fft2d(fa, w, h, true);

    const double norm = 1.0 / (static_cast<double>(w) * h);
    int bx = 0;
    int by = 0;
    double best = -1e300;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double v = fa[static_cast<size_t>(y) * w + x].real() * norm;
            if (v > best) {
                best = v;
                bx = x;
                by = y;
            }
        }
    }
    const auto val = [&](int x, int y) {
        x = (x + w) % w;
        y = (y + h) % h;
        return fa[static_cast<size_t>(y) * w + x].real() * norm;
    };
    double fx = bx + parabolicOffset(val(bx - 1, by), best, val(bx + 1, by));
    double fy = by + parabolicOffset(val(bx, by - 1), best, val(bx, by + 1));
    if (fx > w / 2.0) {
        fx -= w;
    }
    if (fy > h / 2.0) {
        fy -= h;
    }
    res.response = best;
    res.dx = fx * static_cast<double>(a.width) / w;
    res.dy = fy * static_cast<double>(a.height) / h;
    res.ok = best >= minResponse;
    return res;
}

} // namespace netdev::refcam
