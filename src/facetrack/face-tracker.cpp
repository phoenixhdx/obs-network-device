#include "facetrack/face-tracker.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace netdev::facetrack {

void Kalman1D::init(double pos, double posVar, double velVar)
{
    x = pos;
    v = 0.0;
    p00 = posVar;
    p01 = 0.0;
    p11 = velVar;
}

void Kalman1D::predict(double dt, double accelNoise)
{
    if (dt <= 0.0) {
        return;
    }
    x += v * dt;
    // P = F P F' + Q, F = [1 dt; 0 1], Q from white acceleration noise.
    const double q = accelNoise * accelNoise;
    const double n00 = p00 + 2.0 * dt * p01 + dt * dt * p11 + q * dt * dt * dt * dt / 4.0;
    const double n01 = p01 + dt * p11 + q * dt * dt * dt / 2.0;
    const double n11 = p11 + q * dt * dt;
    p00 = n00;
    p01 = n01;
    p11 = n11;
}

void Kalman1D::update(double z, double measVar)
{
    const double s = p00 + measVar;
    if (s <= 0.0) {
        return;
    }
    const double k0 = p00 / s, k1 = p01 / s;
    const double r = z - x;
    x += k0 * r;
    v += k1 * r;
    const double n00 = (1.0 - k0) * p00;
    const double n01 = (1.0 - k0) * p01;
    const double n11 = p11 - k1 * p01;
    p00 = n00;
    p01 = n01;
    p11 = n11;
}

std::vector<int> solveAssignment(const std::vector<std::vector<double>> &cost, double forbidden)
{
    const int rows = static_cast<int>(cost.size());
    const int cols = rows ? static_cast<int>(cost[0].size()) : 0;
    std::vector<int> result(static_cast<size_t>(rows), -1);
    if (rows == 0 || cols == 0) {
        return result;
    }
    const int n = std::max(rows, cols);
    const double big = forbidden * 4.0 + 1e6;
    // a[i][j], 1-based, square n x n
    std::vector<std::vector<double>> a(static_cast<size_t>(n + 1), std::vector<double>(static_cast<size_t>(n + 1), 0.0));
    for (int i = 1; i <= n; ++i) {
        for (int j = 1; j <= n; ++j) {
            double c = forbidden; // padding: neutral
            if (i <= rows && j <= cols) {
                c = cost[i - 1][j - 1];
                if (!(c < forbidden)) {
                    c = big;
                }
            }
            a[i][j] = c;
        }
    }
    const double inf = std::numeric_limits<double>::infinity();
    std::vector<double> u(static_cast<size_t>(n + 1), 0.0), v(static_cast<size_t>(n + 1), 0.0);
    std::vector<int> p(static_cast<size_t>(n + 1), 0), way(static_cast<size_t>(n + 1), 0);
    for (int i = 1; i <= n; ++i) {
        p[0] = i;
        int j0 = 0;
        std::vector<double> minv(static_cast<size_t>(n + 1), inf);
        std::vector<char> used(static_cast<size_t>(n + 1), 0);
        do {
            used[j0] = 1;
            const int i0 = p[j0];
            double delta = inf;
            int j1 = 0;
            for (int j = 1; j <= n; ++j) {
                if (used[j]) {
                    continue;
                }
                const double cur = a[i0][j] - u[i0] - v[j];
                if (cur < minv[j]) {
                    minv[j] = cur;
                    way[j] = j0;
                }
                if (minv[j] < delta) {
                    delta = minv[j];
                    j1 = j;
                }
            }
            for (int j = 0; j <= n; ++j) {
                if (used[j]) {
                    u[p[j]] += delta;
                    v[j] -= delta;
                } else {
                    minv[j] -= delta;
                }
            }
            j0 = j1;
        } while (p[j0] != 0);
        do {
            const int j1 = way[j0];
            p[j0] = p[j1];
            j0 = j1;
        } while (j0);
    }
    for (int j = 1; j <= n; ++j) {
        const int i = p[j];
        if (i >= 1 && i <= rows && j <= cols && cost[i - 1][j - 1] < forbidden) {
            result[i - 1] = j - 1;
        }
    }
    return result;
}

void FaceTracker::reset()
{
    m_tracks.clear();
    m_hasTime = false;
}

const Track *FaceTracker::find(int id) const
{
    for (const Track &t : m_tracks) {
        if (t.id == id) {
            return &t;
        }
    }
    return nullptr;
}

Track *FaceTracker::find(int id)
{
    for (Track &t : m_tracks) {
        if (t.id == id) {
            return &t;
        }
    }
    return nullptr;
}

void FaceTracker::applyCameraMotion(double dx, double dy, double scale)
{
    if (!(scale > 0.0)) {
        scale = 1.0;
    }
    for (Track &t : m_tracks) {
        t.kx.x = 0.5 + (t.kx.x - 0.5) * scale + dx;
        t.ky.x = 0.5 + (t.ky.x - 0.5) * scale + dy;
        t.kx.v *= scale;
        t.ky.v *= scale;
        t.w *= scale;
        t.h *= scale;
    }
}

void FaceTracker::predictTo(double t)
{
    const double dt = m_hasTime ? std::max(0.0, t - m_time) : 0.0;
    for (Track &tr : m_tracks) {
        tr.kx.predict(dt, m_p.accelNoise);
        tr.ky.predict(dt, m_p.accelNoise);
        tr.updatedThisFrame = false;
    }
    m_time = t;
    m_hasTime = true;
}

std::vector<int> FaceTracker::update(double t, const std::vector<FaceObservation> &obs)
{
    predictTo(t);
    const size_t nt = m_tracks.size(), no = obs.size();
    const double forbidden = 1e3;
    std::vector<std::vector<double>> cost(nt, std::vector<double>(no, forbidden));
    for (size_t i = 0; i < nt; ++i) {
        const Track &tr = m_tracks[i];
        const Box pb = tr.box();
        const double size = std::max(1e-4, 0.5 * (tr.w + tr.h));
        for (size_t j = 0; j < no; ++j) {
            const Box &db = obs[j].det.box;
            const double ov = iou(pb, db);
            const double dist = std::hypot(db.cx() - pb.cx(), db.cy() - pb.cy()) / size;
            if (ov < m_p.minIou && dist > m_p.maxJump) {
                continue;
            }
            double c = m_p.iouWeight * (1.0 - ov) + m_p.distanceWeight * std::min(dist, 3.0);
            const Embedding &te = tr.embedding;
            if (!te.empty() && obs[j].hasEmbedding()) {
                const double sim = cosineSimilarity(te, obs[j].embedding);
                if (sim < m_p.minEmbeddingSimilarity) {
                    continue;
                }
                c += m_p.embeddingWeight * (1.0 - sim);
            }
            cost[i][j] = c;
        }
    }
    const std::vector<int> assign = solveAssignment(cost, forbidden);
    std::vector<int> obsTrack(no, -1);
    for (size_t i = 0; i < nt; ++i) {
        const int j = assign[i];
        Track &tr = m_tracks[i];
        if (j < 0) {
            ++tr.misses;
            continue;
        }
        const FaceObservation &o = obs[static_cast<size_t>(j)];
        const double mv = m_p.measNoise * m_p.measNoise * std::max(1.0, 0.5 * (o.det.box.w + o.det.box.h) / 0.1);
        tr.kx.update(o.det.box.cx(), mv);
        tr.ky.update(o.det.box.cy(), mv);
        tr.w = 0.6 * tr.w + 0.4 * o.det.box.w;
        tr.h = 0.6 * tr.h + 0.4 * o.det.box.h;
        tr.lastDet = o.det;
        tr.lastUpdate = t;
        tr.hits += 1;
        tr.misses = 0;
        tr.updatedThisFrame = true;
        if (o.hasEmbedding()) {
            tr.lastEmbedding = o.embedding;
            tr.lastEmbeddingTime = t;
            if (tr.embedding.empty()) {
                tr.embedding = o.embedding;
            } else {
                for (size_t k = 0; k < tr.embedding.size() && k < o.embedding.size(); ++k) {
                    tr.embedding[k] = static_cast<float>(m_p.embeddingMomentum * tr.embedding[k] +
                                                         (1.0 - m_p.embeddingMomentum) * o.embedding[k]);
                }
                l2Normalize(tr.embedding);
            }
        }
        obsTrack[static_cast<size_t>(j)] = tr.id;
    }
    for (size_t j = 0; j < no; ++j) {
        if (obsTrack[j] >= 0) {
            continue;
        }
        Track tr;
        tr.id = m_nextId++;
        const Box &b = obs[j].det.box;
        tr.kx.init(b.cx(), 1e-4, 0.05);
        tr.ky.init(b.cy(), 1e-4, 0.05);
        tr.w = b.w;
        tr.h = b.h;
        tr.lastDet = obs[j].det;
        tr.lastUpdate = t;
        tr.created = t;
        tr.hits = 1;
        tr.updatedThisFrame = true;
        if (obs[j].hasEmbedding()) {
            tr.embedding = obs[j].embedding;
            tr.lastEmbedding = obs[j].embedding;
            tr.lastEmbeddingTime = t;
        }
        obsTrack[j] = tr.id;
        m_tracks.push_back(std::move(tr));
    }
    m_tracks.erase(std::remove_if(m_tracks.begin(), m_tracks.end(),
                                  [&](const Track &tr) { return t - tr.lastUpdate > m_p.maxCoastSec; }),
                   m_tracks.end());
    return obsTrack;
}

} // namespace netdev::facetrack
