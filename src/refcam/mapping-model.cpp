#include "refcam/mapping-model.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace netdev::refcam {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// Dense Gaussian elimination with partial pivoting. A is n x n row-major; b is overwritten
// with the solution.
bool solveDense(std::vector<double> &A, std::vector<double> &b, int n)
{
    for (int col = 0; col < n; ++col) {
        int piv = col;
        double best = std::abs(A[static_cast<size_t>(col) * n + col]);
        for (int r = col + 1; r < n; ++r) {
            const double v = std::abs(A[static_cast<size_t>(r) * n + col]);
            if (v > best) {
                best = v;
                piv = r;
            }
        }
        if (best < 1e-14) {
            return false;
        }
        if (piv != col) {
            for (int c = 0; c < n; ++c) {
                std::swap(A[static_cast<size_t>(col) * n + c], A[static_cast<size_t>(piv) * n + c]);
            }
            std::swap(b[static_cast<size_t>(col)], b[static_cast<size_t>(piv)]);
        }
        const double d = A[static_cast<size_t>(col) * n + col];
        for (int r = col + 1; r < n; ++r) {
            const double f = A[static_cast<size_t>(r) * n + col] / d;
            if (f == 0.0) {
                continue;
            }
            for (int c = col; c < n; ++c) {
                A[static_cast<size_t>(r) * n + c] -= f * A[static_cast<size_t>(col) * n + c];
            }
            b[static_cast<size_t>(r)] -= f * b[static_cast<size_t>(col)];
        }
    }
    for (int r = n - 1; r >= 0; --r) {
        double s = b[static_cast<size_t>(r)];
        for (int c = r + 1; c < n; ++c) {
            s -= A[static_cast<size_t>(r) * n + c] * b[static_cast<size_t>(c)];
        }
        b[static_cast<size_t>(r)] = s / A[static_cast<size_t>(r) * n + r];
    }
    return true;
}

int termCount(ModelKind kind)
{
    switch (kind) {
    case ModelKind::Affine:
        return 3;
    case ModelKind::Poly2:
        return 6;
    case ModelKind::Poly3:
        return 10;
    default:
        return 3;
    }
}

void basis(ModelKind kind, double x, double y, double *out)
{
    out[0] = 1.0;
    out[1] = x;
    out[2] = y;
    if (kind == ModelKind::Poly2 || kind == ModelKind::Poly3) {
        out[3] = x * x;
        out[4] = x * y;
        out[5] = y * y;
    }
    if (kind == ModelKind::Poly3) {
        out[6] = x * x * x;
        out[7] = x * x * y;
        out[8] = x * y * y;
        out[9] = y * y * y;
    }
}

double tpsKernel(double r2)
{
    return r2 > 1e-20 ? 0.5 * r2 * std::log(r2) : 0.0; // r^2 log r = 0.5 r^2 log r^2
}

struct Candidate {
    ModelKind kind;
    double lambda;
};

std::vector<Candidate> candidatesFor(ModelKind requested, int n)
{
    std::vector<Candidate> out;
    const auto add = [&](ModelKind k, double l) { out.push_back(Candidate{k, l}); };
    switch (requested) {
    case ModelKind::Affine:
        add(ModelKind::Affine, 0.0);
        break;
    case ModelKind::Poly2:
        add(n >= 7 ? ModelKind::Poly2 : ModelKind::Affine, 0.0);
        break;
    case ModelKind::Poly3:
        add(n >= 11 ? ModelKind::Poly3 : (n >= 7 ? ModelKind::Poly2 : ModelKind::Affine), 0.0);
        break;
    case ModelKind::ThinPlate:
        if (n >= 5) {
            add(ModelKind::ThinPlate, 1e-3);
            add(ModelKind::ThinPlate, 1e-2);
            add(ModelKind::ThinPlate, 1e-1);
        } else {
            add(ModelKind::Affine, 0.0);
        }
        break;
    case ModelKind::Auto:
    default:
        add(ModelKind::Affine, 0.0);
        if (n >= 7) {
            add(ModelKind::Poly2, 0.0);
        }
        if (n >= 12) {
            add(ModelKind::Poly3, 0.0);
        }
        if (n >= 6) {
            add(ModelKind::ThinPlate, 1e-3);
            add(ModelKind::ThinPlate, 1e-2);
            add(ModelKind::ThinPlate, 1e-1);
        }
        break;
    }
    return out;
}

double median(std::vector<double> v)
{
    if (v.empty()) {
        return 0.0;
    }
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return (n % 2) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

} // namespace

const char *modelKindName(ModelKind kind)
{
    switch (kind) {
    case ModelKind::Auto:
        return "auto";
    case ModelKind::Affine:
        return "affine";
    case ModelKind::Poly2:
        return "poly2";
    case ModelKind::Poly3:
        return "poly3";
    case ModelKind::ThinPlate:
        return "tps";
    }
    return "auto";
}

ModelKind modelKindFromName(const std::string &name)
{
    if (name == "affine") {
        return ModelKind::Affine;
    }
    if (name == "poly2") {
        return ModelKind::Poly2;
    }
    if (name == "poly3") {
        return ModelKind::Poly3;
    }
    if (name == "tps") {
        return ModelKind::ThinPlate;
    }
    return ModelKind::Auto;
}

// ---------------------------------------------------------------------------
// ScalarField
// ---------------------------------------------------------------------------

bool ScalarField::fit(const std::vector<Vec2> &xy, const std::vector<double> &values, ModelKind kind, double lambda)
{
    m_valid = false;
    m_kind = (kind == ModelKind::Auto) ? ModelKind::Affine : kind;
    m_centers.clear();
    m_weights.clear();
    m_coef.clear();
    const int n = static_cast<int>(xy.size());
    if (n < 3 || values.size() != xy.size()) {
        return false;
    }

    m_mx = 0.0;
    m_my = 0.0;
    for (const Vec2 &p : xy) {
        m_mx += p.x;
        m_my += p.y;
    }
    m_mx /= n;
    m_my /= n;
    double ss = 0.0;
    for (const Vec2 &p : xy) {
        ss += (p.x - m_mx) * (p.x - m_mx) + (p.y - m_my) * (p.y - m_my);
    }
    m_scale = std::sqrt(ss / (2.0 * n));
    if (!(m_scale > 1e-12)) {
        return false;
    }

    std::vector<Vec2> np(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        np[static_cast<size_t>(i)] = Vec2{(xy[static_cast<size_t>(i)].x - m_mx) / m_scale,
                                          (xy[static_cast<size_t>(i)].y - m_my) / m_scale};
    }

    if (m_kind == ModelKind::ThinPlate) {
        const int m = n + 3;
        std::vector<double> A(static_cast<size_t>(m) * m, 0.0);
        std::vector<double> b(static_cast<size_t>(m), 0.0);
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                const double dx = np[static_cast<size_t>(i)].x - np[static_cast<size_t>(j)].x;
                const double dy = np[static_cast<size_t>(i)].y - np[static_cast<size_t>(j)].y;
                A[static_cast<size_t>(i) * m + j] = tpsKernel(dx * dx + dy * dy) + (i == j ? lambda : 0.0);
            }
            A[static_cast<size_t>(i) * m + n] = 1.0;
            A[static_cast<size_t>(i) * m + n + 1] = np[static_cast<size_t>(i)].x;
            A[static_cast<size_t>(i) * m + n + 2] = np[static_cast<size_t>(i)].y;
            A[static_cast<size_t>(n) * m + i] = 1.0;
            A[static_cast<size_t>(n + 1) * m + i] = np[static_cast<size_t>(i)].x;
            A[static_cast<size_t>(n + 2) * m + i] = np[static_cast<size_t>(i)].y;
            b[static_cast<size_t>(i)] = values[static_cast<size_t>(i)];
        }
        if (!solveDense(A, b, m)) {
            return false;
        }
        m_centers = np;
        m_weights.assign(b.begin(), b.begin() + n);
        m_coef.assign(b.begin() + n, b.end());
        m_valid = true;
        return true;
    }

    const int m = termCount(m_kind);
    if (n < m) {
        return false;
    }
    std::vector<double> AtA(static_cast<size_t>(m) * m, 0.0);
    std::vector<double> Atz(static_cast<size_t>(m), 0.0);
    double row[10];
    for (int i = 0; i < n; ++i) {
        basis(m_kind, np[static_cast<size_t>(i)].x, np[static_cast<size_t>(i)].y, row);
        for (int r = 0; r < m; ++r) {
            Atz[static_cast<size_t>(r)] += row[r] * values[static_cast<size_t>(i)];
            for (int c = 0; c < m; ++c) {
                AtA[static_cast<size_t>(r) * m + c] += row[r] * row[c];
            }
        }
    }
    double tr = 0.0;
    for (int r = 0; r < m; ++r) {
        tr += AtA[static_cast<size_t>(r) * m + r];
    }
    for (int r = 0; r < m; ++r) {
        AtA[static_cast<size_t>(r) * m + r] += 1e-10 * tr / m;
    }
    if (!solveDense(AtA, Atz, m)) {
        return false;
    }
    m_coef = Atz;
    m_valid = true;
    return true;
}

double ScalarField::eval(double x, double y) const
{
    if (!m_valid) {
        return 0.0;
    }
    const double nx = (x - m_mx) / m_scale;
    const double ny = (y - m_my) / m_scale;
    if (m_kind == ModelKind::ThinPlate) {
        double s = m_coef[0] + m_coef[1] * nx + m_coef[2] * ny;
        for (size_t i = 0; i < m_centers.size(); ++i) {
            const double dx = nx - m_centers[i].x;
            const double dy = ny - m_centers[i].y;
            s += m_weights[i] * tpsKernel(dx * dx + dy * dy);
        }
        return s;
    }
    double row[10];
    basis(m_kind, nx, ny, row);
    double s = 0.0;
    for (size_t i = 0; i < m_coef.size(); ++i) {
        s += row[i] * m_coef[i];
    }
    return s;
}

// ---------------------------------------------------------------------------
// DirectionalMap
// ---------------------------------------------------------------------------

bool DirectionalMap::fitFields(const std::vector<Vec2> &uv, const std::vector<Vec2> &pt, ModelKind kind, double lambda)
{
    std::vector<double> pans(pt.size()), tilts(pt.size()), us(uv.size()), vs(uv.size());
    for (size_t i = 0; i < pt.size(); ++i) {
        pans[i] = pt[i].x;
        tilts[i] = pt[i].y;
        us[i] = uv[i].x;
        vs[i] = uv[i].y;
    }
    if (!m_pan.fit(uv, pans, kind, lambda) || !m_tilt.fit(uv, tilts, kind, lambda)) {
        return false;
    }
    if (!m_u.fit(pt, us, kind, lambda) || !m_v.fit(pt, vs, kind, lambda)) {
        // The inverse is only a starting point for Newton: affine is enough.
        if (!m_u.fit(pt, us, ModelKind::Affine, 0.0) || !m_v.fit(pt, vs, ModelKind::Affine, 0.0)) {
            return false;
        }
    }
    return true;
}

FitReport DirectionalMap::fit(const std::vector<CalPoint> &points, const std::vector<int> &indices,
                              const FitOptions &opts)
{
    FitReport rep;
    m_valid = false;
    const int n = static_cast<int>(indices.size());
    rep.used = n;
    if (n < 3) {
        rep.message = "need at least 3 points";
        return rep;
    }
    const double ps = opts.panScale > 1e-9 ? opts.panScale : 1.0;
    const double ts = opts.tiltScale > 1e-9 ? opts.tiltScale : 1.0;
    const auto errOf = [ps, ts](double dp, double dt) { return std::hypot(dp / ps, dt / ts); };

    std::vector<Vec2> uvAll(static_cast<size_t>(n)), ptAll(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const CalPoint &c = points[static_cast<size_t>(indices[static_cast<size_t>(i)])];
        uvAll[static_cast<size_t>(i)] = Vec2{c.u, c.v};
        ptAll[static_cast<size_t>(i)] = Vec2{c.pan, c.tilt};
    }

    std::vector<char> inlier(static_cast<size_t>(n), 1);

    const auto subset = [&](const std::vector<char> &mask, int skip, std::vector<Vec2> &uv, std::vector<Vec2> &pt) {
        uv.clear();
        pt.clear();
        for (int i = 0; i < n; ++i) {
            if (mask[static_cast<size_t>(i)] && i != skip) {
                uv.push_back(uvAll[static_cast<size_t>(i)]);
                pt.push_back(ptAll[static_cast<size_t>(i)]);
            }
        }
    };

    // Leave-one-out errors for every inlier (others get kInf).
    const auto looErrors = [&](const Candidate &cand, const std::vector<char> &mask, std::vector<double> &out) {
        out.assign(static_cast<size_t>(n), kInf);
        std::vector<Vec2> uv, pt;
        for (int i = 0; i < n; ++i) {
            if (!mask[static_cast<size_t>(i)]) {
                continue;
            }
            subset(mask, i, uv, pt);
            ScalarField fp, ft;
            std::vector<double> pans(pt.size()), tilts(pt.size());
            for (size_t k = 0; k < pt.size(); ++k) {
                pans[k] = pt[k].x;
                tilts[k] = pt[k].y;
            }
            if (!fp.fit(uv, pans, cand.kind, cand.lambda) || !ft.fit(uv, tilts, cand.kind, cand.lambda)) {
                continue;
            }
            const Vec2 &q = uvAll[static_cast<size_t>(i)];
            out[static_cast<size_t>(i)] = errOf(fp.eval(q.x, q.y) - ptAll[static_cast<size_t>(i)].x,
                                                ft.eval(q.x, q.y) - ptAll[static_cast<size_t>(i)].y);
        }
    };
    const auto rmsOf = [&](const std::vector<double> &e, const std::vector<char> &mask) {
        double s = 0.0;
        int c = 0;
        for (int i = 0; i < n; ++i) {
            if (mask[static_cast<size_t>(i)]) {
                if (!std::isfinite(e[static_cast<size_t>(i)])) {
                    return kInf;
                }
                s += e[static_cast<size_t>(i)] * e[static_cast<size_t>(i)];
                ++c;
            }
        }
        return c ? std::sqrt(s / c) : kInf;
    };
    const auto countMask = [&](const std::vector<char> &mask) {
        return static_cast<int>(std::count(mask.begin(), mask.end(), 1));
    };

    // 1) RANSAC on affine 3-point samples to drop gross mismatches (wrong blob, PTZ that
    //    centered on a reflection...). Tolerance is generous because an affine model
    //    cannot follow lens distortion / perspective over a wide area.
    if (opts.rejectOutliers && n >= 6) {
        const double tol = 0.35;
        std::vector<char> bestMask;
        int bestCount = 0;
        double bestCost = kInf;
        int tried = 0;
        for (int a = 0; a < n && tried < 600; ++a) {
            for (int b = a + 1; b < n && tried < 600; ++b) {
                for (int c = b + 1; c < n && tried < 600; ++c, ++tried) {
                    std::vector<Vec2> uv{uvAll[static_cast<size_t>(a)], uvAll[static_cast<size_t>(b)], uvAll[static_cast<size_t>(c)]};
                    std::vector<double> pans{ptAll[static_cast<size_t>(a)].x, ptAll[static_cast<size_t>(b)].x, ptAll[static_cast<size_t>(c)].x};
                    std::vector<double> tilts{ptAll[static_cast<size_t>(a)].y, ptAll[static_cast<size_t>(b)].y, ptAll[static_cast<size_t>(c)].y};
                    ScalarField fp, ft;
                    if (!fp.fit(uv, pans, ModelKind::Affine, 0.0) || !ft.fit(uv, tilts, ModelKind::Affine, 0.0)) {
                        continue;
                    }
                    std::vector<char> mask(static_cast<size_t>(n), 0);
                    int cnt = 0;
                    double cost = 0.0;
                    for (int i = 0; i < n; ++i) {
                        const Vec2 &q = uvAll[static_cast<size_t>(i)];
                        const double e = errOf(fp.eval(q.x, q.y) - ptAll[static_cast<size_t>(i)].x,
                                               ft.eval(q.x, q.y) - ptAll[static_cast<size_t>(i)].y);
                        if (e <= tol) {
                            mask[static_cast<size_t>(i)] = 1;
                            ++cnt;
                            cost += e;
                        } else {
                            cost += tol;
                        }
                    }
                    if (cnt > bestCount || (cnt == bestCount && cost < bestCost)) {
                        bestCount = cnt;
                        bestCost = cost;
                        bestMask = mask;
                    }
                }
            }
        }
        if (bestCount >= std::max(5, (n * 6 + 9) / 10)) {
            inlier = bestMask;
        }
    }

    // 2) Model selection by leave-one-out error, then iterative rejection of points whose
    //    LOO error is far above the rest.
    const auto selectModel = [&](Candidate &chosen, double &chosenRms) {
        chosenRms = kInf;
        const int m = countMask(inlier);
        for (const Candidate &cand : candidatesFor(opts.kind, m)) {
            std::vector<double> e;
            looErrors(cand, inlier, e);
            double r = rmsOf(e, inlier);
            // Mild preference for simpler models (Occam): require a 5% gain per step.
            if (cand.kind == ModelKind::Poly3 || cand.kind == ModelKind::ThinPlate) {
                r *= 1.05;
            }
            if (r < chosenRms) {
                chosenRms = r;
                chosen = cand;
            }
        }
        return std::isfinite(chosenRms);
    };

    Candidate chosen{ModelKind::Affine, 0.0};
    double chosenRms = kInf;
    if (!selectModel(chosen, chosenRms)) {
        // Not enough points for any leave-one-out estimate: plain fit of the requested kind.
        chosen = Candidate{countMask(inlier) >= 3 ? ModelKind::Affine : ModelKind::Affine, 0.0};
    }

    if (opts.rejectOutliers) {
        for (int iter = 0; iter < n; ++iter) {
            const int m = countMask(inlier);
            if (m <= 5) {
                break;
            }
            std::vector<double> e;
            looErrors(chosen, inlier, e);
            std::vector<double> finite;
            int worst = -1;
            double worstErr = 0.0;
            for (int i = 0; i < n; ++i) {
                if (inlier[static_cast<size_t>(i)] && std::isfinite(e[static_cast<size_t>(i)])) {
                    finite.push_back(e[static_cast<size_t>(i)]);
                    if (e[static_cast<size_t>(i)] > worstErr) {
                        worstErr = e[static_cast<size_t>(i)];
                        worst = i;
                    }
                }
            }
            const double med = median(finite);
            if (worst < 0 || worstErr <= std::max(opts.outlierThreshold, 3.5 * med)) {
                break;
            }
            inlier[static_cast<size_t>(worst)] = 0;
            selectModel(chosen, chosenRms);
        }
    }

    // 3) Final fit on inliers.
    std::vector<Vec2> uv, pt;
    subset(inlier, -1, uv, pt);
    if (!fitFields(uv, pt, chosen.kind, chosen.lambda)) {
        if (!fitFields(uv, pt, ModelKind::Affine, 0.0)) {
            rep.message = "fit failed (points are collinear?)";
            return rep;
        }
        chosen = Candidate{ModelKind::Affine, 0.0};
    }
    m_valid = true;

    std::vector<double> loo;
    looErrors(chosen, inlier, loo);
    double ss = 0.0;
    int cnt = 0;
    for (int i = 0; i < n; ++i) {
        PointReport pr;
        pr.index = indices[static_cast<size_t>(i)];
        pr.inlier = inlier[static_cast<size_t>(i)] != 0;
        const Vec2 &q = uvAll[static_cast<size_t>(i)];
        pr.residual = errOf(m_pan.eval(q.x, q.y) - ptAll[static_cast<size_t>(i)].x,
                            m_tilt.eval(q.x, q.y) - ptAll[static_cast<size_t>(i)].y);
        pr.looResidual = pr.inlier ? loo[static_cast<size_t>(i)] : pr.residual;
        if (pr.inlier) {
            ss += pr.residual * pr.residual;
            ++cnt;
        }
        rep.points.push_back(pr);
    }
    rep.ok = true;
    rep.kind = chosen.kind;
    rep.lambda = chosen.lambda;
    rep.inliers = cnt;
    rep.rms = cnt ? std::sqrt(ss / cnt) : 0.0;
    const double looRms = rmsOf(loo, inlier);
    rep.looRms = std::isfinite(looRms) ? looRms : rep.rms;
    return rep;
}

bool DirectionalMap::forward(double u, double v, double &pan, double &tilt) const
{
    if (!m_valid) {
        return false;
    }
    pan = m_pan.eval(u, v);
    tilt = m_tilt.eval(u, v);
    return std::isfinite(pan) && std::isfinite(tilt);
}

bool DirectionalMap::inverse(double pan, double tilt, double &u, double &v) const
{
    if (!m_valid) {
        return false;
    }
    u = m_u.eval(pan, tilt);
    v = m_v.eval(pan, tilt);
    // Newton refinement on the forward model so that inverse(forward(x)) == x.
    for (int it = 0; it < 12; ++it) {
        double p0 = 0.0, t0 = 0.0;
        forward(u, v, p0, t0);
        const double fp = p0 - pan;
        const double ft = t0 - tilt;
        if (std::abs(fp) < 1e-9 && std::abs(ft) < 1e-9) {
            break;
        }
        const double h = 1e-5;
        double pu = 0.0, tu = 0.0, pv = 0.0, tv = 0.0;
        forward(u + h, v, pu, tu);
        forward(u, v + h, pv, tv);
        const double a = (pu - p0) / h, b = (pv - p0) / h;
        const double c = (tu - t0) / h, d = (tv - t0) / h;
        const double det = a * d - b * c;
        if (std::abs(det) < 1e-12) {
            break;
        }
        double du = (d * fp - b * ft) / det;
        double dv = (-c * fp + a * ft) / det;
        const double stepLen = std::hypot(du, dv);
        if (stepLen > 0.25) {
            du *= 0.25 / stepLen;
            dv *= 0.25 / stepLen;
        }
        u -= du;
        v -= dv;
    }
    return std::isfinite(u) && std::isfinite(v);
}

// ---------------------------------------------------------------------------
// Coverage
// ---------------------------------------------------------------------------

Coverage computeCoverage(const std::vector<CalPoint> &points, int grid)
{
    Coverage cov;
    grid = std::max(1, grid);
    cov.cellsTotal = grid * grid;
    std::vector<char> cells(static_cast<size_t>(cov.cellsTotal), 0);
    std::vector<Vec2> pts;
    for (const CalPoint &p : points) {
        if (!p.enabled) {
            continue;
        }
        const int cx = std::clamp(static_cast<int>(p.u * grid), 0, grid - 1);
        const int cy = std::clamp(static_cast<int>(p.v * grid), 0, grid - 1);
        cells[static_cast<size_t>(cy * grid + cx)] = 1;
        pts.push_back(Vec2{p.u, p.v});
    }
    cov.cellsCovered = static_cast<int>(std::count(cells.begin(), cells.end(), 1));
    if (pts.size() >= 3) {
        std::sort(pts.begin(), pts.end(), [](const Vec2 &a, const Vec2 &b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
        const auto cross = [](const Vec2 &o, const Vec2 &a, const Vec2 &b) {
            return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
        };
        std::vector<Vec2> hull(2 * pts.size());
        size_t k = 0;
        for (size_t i = 0; i < pts.size(); ++i) {
            while (k >= 2 && cross(hull[k - 2], hull[k - 1], pts[i]) <= 0) {
                --k;
            }
            hull[k++] = pts[i];
        }
        for (size_t i = pts.size() - 1, t = k + 1; i > 0; --i) {
            while (k >= t && cross(hull[k - 2], hull[k - 1], pts[i - 1]) <= 0) {
                --k;
            }
            hull[k++] = pts[i - 1];
        }
        hull.resize(k > 0 ? k - 1 : 0);
        double area = 0.0;
        for (size_t i = 0; i < hull.size(); ++i) {
            const Vec2 &a = hull[i];
            const Vec2 &b = hull[(i + 1) % hull.size()];
            area += a.x * b.y - b.x * a.y;
        }
        cov.hullArea = std::abs(area) * 0.5;
    }
    return cov;
}

bool canPredictFromPartial(const std::vector<CalPoint> &points)
{
    int n = 0;
    for (const CalPoint &p : points) {
        n += p.enabled ? 1 : 0;
    }
    return n >= 4 && computeCoverage(points, 4).hullArea >= 0.04;
}

// ---------------------------------------------------------------------------
// RefPtzMapping
// ---------------------------------------------------------------------------

bool RefPtzMapping::fit(const PairCalibration &cal, const FovModel *fov, const FitOptions &base)
{
    FitOptions opts = base;
    opts.kind = cal.kind;
    if (fov && fov->isValid()) {
        opts.panScale = fov->hfovUnits(0.0);
        opts.tiltScale = fov->vfovUnits(0.0);
    }
    for (int layer = 0; layer < 2; ++layer) {
        std::vector<int> idx;
        for (int i = 0; i < static_cast<int>(cal.points.size()); ++i) {
            const CalPoint &p = cal.points[static_cast<size_t>(i)];
            if (p.enabled && p.layer == layer) {
                idx.push_back(i);
            }
        }
        m_layers[layer] = DirectionalMap();
        m_reports[layer] = FitReport();
        if (idx.empty()) {
            m_reports[layer].message = "no points";
            continue;
        }
        m_reports[layer] = m_layers[layer].fit(cal.points, idx, opts);
    }
    return isValid();
}

bool RefPtzMapping::refToPtz(double u, double v, double depthBlend, double &pan, double &tilt) const
{
    if (hasTwoLayers()) {
        double p0, t0, p1, t1;
        if (!m_layers[0].forward(u, v, p0, t0) || !m_layers[1].forward(u, v, p1, t1)) {
            return false;
        }
        const double s = std::clamp(depthBlend, 0.0, 1.0);
        pan = p0 + (p1 - p0) * s;
        tilt = t0 + (t1 - t0) * s;
        return true;
    }
    const int layer = hasLayer(0) ? 0 : 1;
    return m_layers[layer].forward(u, v, pan, tilt);
}

bool RefPtzMapping::ptzToRef(double pan, double tilt, double depthBlend, double &u, double &v) const
{
    const int layer = hasLayer(0) ? 0 : 1;
    if (!m_layers[layer].inverse(pan, tilt, u, v)) {
        return false;
    }
    if (!hasTwoLayers()) {
        return true;
    }
    for (int it = 0; it < 12; ++it) {
        double p0, t0;
        if (!refToPtz(u, v, depthBlend, p0, t0)) {
            return false;
        }
        const double fp = p0 - pan;
        const double ft = t0 - tilt;
        if (std::abs(fp) < 1e-9 && std::abs(ft) < 1e-9) {
            break;
        }
        const double h = 1e-5;
        double pu, tu, pv, tv;
        refToPtz(u + h, v, depthBlend, pu, tu);
        refToPtz(u, v + h, depthBlend, pv, tv);
        const double a = (pu - p0) / h, b = (pv - p0) / h;
        const double c = (tu - t0) / h, d = (tv - t0) / h;
        const double det = a * d - b * c;
        if (std::abs(det) < 1e-12) {
            break;
        }
        u -= (d * fp - b * ft) / det;
        v -= (-c * fp + a * ft) / det;
    }
    return std::isfinite(u) && std::isfinite(v);
}

std::vector<Vec2> RefPtzMapping::aimPolygon(const PtzPose &pose, const FovModel &fov, double depthBlend,
                                            int perEdge) const
{
    std::vector<Vec2> out;
    if (!isValid() || !fov.isValid()) {
        return out;
    }
    perEdge = std::max(1, perEdge);
    const double hw = 0.5 * fov.hfovUnits(pose.zoom);
    const double hh = 0.5 * fov.vfovUnits(pose.zoom);
    // Corners in pan/tilt space, walked as a closed loop.
    const double cs[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int side = 0; side < 4; ++side) {
        const double *a = cs[side];
        const double *b = cs[(side + 1) % 4];
        for (int k = 0; k < perEdge; ++k) {
            const double t = static_cast<double>(k) / perEdge;
            const double sx = a[0] + (b[0] - a[0]) * t;
            const double sy = a[1] + (b[1] - a[1]) * t;
            double u, v;
            if (ptzToRef(pose.pan + sx * hw, pose.tilt + sy * hh, depthBlend, u, v)) {
                out.push_back(Vec2{u, v});
            }
        }
    }
    return out;
}

bool RefPtzMapping::boxToPtz(const Vec2 &a, const Vec2 &b, const FovModel *fov, double depthBlend,
                             double currentZoom, double zoomMin, double zoomMax, PtzPose &out,
                             bool &zoomValid) const
{
    zoomValid = false;
    if (!isValid()) {
        return false;
    }
    const double u0 = std::min(a.x, b.x), u1 = std::max(a.x, b.x);
    const double v0 = std::min(a.y, b.y), v1 = std::max(a.y, b.y);
    if (!refToPtz(0.5 * (u0 + u1), 0.5 * (v0 + v1), depthBlend, out.pan, out.tilt)) {
        return false;
    }
    out.zoom = currentZoom;
    out.hasZoom = false;
    if (!fov || !fov->isValid() || (u1 - u0) <= 1e-6 || (v1 - v0) <= 1e-6) {
        return true;
    }
    double pMin = 1e300, pMax = -1e300, tMin = 1e300, tMax = -1e300;
    const double us[3] = {u0, 0.5 * (u0 + u1), u1};
    const double vs[3] = {v0, 0.5 * (v0 + v1), v1};
    for (double uu : us) {
        for (double vv : vs) {
            double p, t;
            if (!refToPtz(uu, vv, depthBlend, p, t)) {
                return true;
            }
            pMin = std::min(pMin, p);
            pMax = std::max(pMax, p);
            tMin = std::min(tMin, t);
            tMax = std::max(tMax, t);
        }
    }
    out.zoom = fov->zoomForSpan(pMax - pMin, tMax - tMin, zoomMin, zoomMax);
    out.hasZoom = true;
    zoomValid = true;
    return true;
}

} // namespace netdev::refcam
