#include "facetrack/face-worker.hpp"

#include "facetrack/face-image.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace netdev::facetrack {

namespace {

double msSince(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::vector<FaceDetection> detectScaled(IFaceDetector &det, const RgbFrame &frame, int width)
{
    if (width <= 0 || width >= frame.width) {
        return det.detect(frame);
    }
    const int h = std::max(1, static_cast<int>(std::lround(static_cast<double>(frame.height) * width / frame.width)));
    return det.detect(resizeRgb(frame, width, h));
}

} // namespace

FaceWorker::FaceWorker(EngineFactory factory, ResultCallback callback)
    : m_factory(std::move(factory)), m_callback(std::move(callback))
{
    m_thread = std::thread([this]() { run(); });
}

FaceWorker::~FaceWorker()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
        m_pending.clear();
    }
    m_cv.notify_all();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void FaceWorker::submit(FaceJob job)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pending[job.channel] = std::move(job); // newest wins
    }
    m_cv.notify_one();
}

bool FaceWorker::busy(int channel) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_running.find(channel);
    return (it != m_running.end() && it->second) || m_pending.count(channel) > 0;
}

std::string FaceWorker::engineError() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_error;
}

std::string FaceWorker::engineInfo() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_info;
}

bool FaceWorker::engineReady() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_ready;
}

bool FaceWorker::hasEmbedder() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_hasEmbedder;
}

void FaceWorker::reloadEngine()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_reload = true;
    }
    m_cv.notify_one();
}

FaceJobResult FaceWorker::analyze(FaceEngine &engine, const FaceJob &job)
{
    FaceJobResult r;
    r.channel = job.channel;
    r.seq = job.seq;
    r.time = job.time;
    r.frameWidth = job.frame.width;
    r.frameHeight = job.frame.height;
    if (!engine.detector) {
        r.error = engine.error.empty() ? "no face detector" : engine.error;
        return r;
    }
    if (job.frame.empty()) {
        r.error = "empty frame";
        return r;
    }
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<FaceDetection> dets;
    try {
        if (job.useRoi && job.roi.w > 0.0 && job.roi.h > 0.0) {
            const int x = static_cast<int>(std::floor(job.roi.x * job.frame.width));
            const int y = static_cast<int>(std::floor(job.roi.y * job.frame.height));
            const int w = std::max(8, static_cast<int>(std::ceil(job.roi.w * job.frame.width)));
            const int h = std::max(8, static_cast<int>(std::ceil(job.roi.h * job.frame.height)));
            const RgbFrame crop = cropRgb(job.frame, x, y, w, h);
            for (FaceDetection d : detectScaled(*engine.detector, crop, job.roiDetectWidth)) {
                const auto mapX = [&](double v) { return (x + v * w) / job.frame.width; };
                const auto mapY = [&](double v) { return (y + v * h) / job.frame.height; };
                d.box = Box{mapX(d.box.x), mapY(d.box.y), d.box.w * w / job.frame.width, d.box.h * h / job.frame.height};
                for (Vec2 &l : d.landmarks) {
                    l = Vec2{mapX(l.x), mapY(l.y)};
                }
                dets.push_back(d);
            }
            r.usedRoi = !dets.empty();
        }
        if (dets.empty()) {
            dets = detectScaled(*engine.detector, job.frame, job.detectWidth);
        }
    } catch (const std::exception &e) {
        r.error = e.what();
        return r;
    }
    r.detectMs = msSince(t0);
    const auto t1 = std::chrono::steady_clock::now();
    int probe = -1;
    if (job.probeU >= 0.0) {
        double best = 1e9;
        for (int i = 0; i < static_cast<int>(dets.size()); ++i) {
            const Box &b = dets[static_cast<size_t>(i)].box;
            const double d = std::hypot(b.cx() - job.probeU, b.cy() - job.probeV) / std::max(1e-3, b.h);
            if ((b.contains(job.probeU, job.probeV) || d < 1.0) && d < best) {
                best = d;
                probe = i;
            }
        }
    }
    for (int i = 0; i < static_cast<int>(dets.size()); ++i) {
        FaceObservation o;
        o.det = dets[static_cast<size_t>(i)];
        if (engine.embedder && (job.embeddings || i == probe)) {
            try {
                engine.embedder->embed(job.frame, o.det, o.embedding);
            } catch (const std::exception &e) {
                r.error = e.what();
            }
        }
        r.faces.push_back(std::move(o));
    }
    r.embedMs = msSince(t1);
    return r;
}

void FaceWorker::run()
{
    FaceEngine engine;
    for (;;) {
        FaceJob job;
        bool reload = false;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this]() { return m_stop || !m_pending.empty(); });
            if (m_stop) {
                return;
            }
            // Round-robin over channels: take the oldest-sequence pending job.
            auto it = std::min_element(m_pending.begin(), m_pending.end(),
                                       [](const auto &a, const auto &b) { return a.second.seq < b.second.seq; });
            job = std::move(it->second);
            m_pending.erase(it);
            m_running[job.channel] = true;
            reload = m_reload;
            m_reload = false;
        }
        if (reload || (!engine.ok() && engine.error.empty())) {
            engine = FaceEngine();
            engine = m_factory ? m_factory() : FaceEngine();
            std::lock_guard<std::mutex> lock(m_mutex);
            m_error = engine.error;
            m_info = engine.info;
            m_ready = engine.ok();
            m_hasEmbedder = engine.embedder != nullptr;
        }
        FaceJobResult r = analyze(engine, job);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_running[job.channel] = false;
        }
        if (m_callback) {
            m_callback(std::move(r));
        }
    }
}

} // namespace netdev::facetrack
