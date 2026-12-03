#pragma once

#include "facetrack/face-engine.hpp"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace netdev::facetrack {

// One analysis request: a frame (full resolution as captured, read-only copy) of one
// channel (the reference camera, or one PTZ).
struct FaceJob {
    int channel = 0;
    uint64_t seq = 0;
    double time = 0.0;        // capture time (caller's clock)
    RgbFrame frame;
    int detectWidth = 640;    // the detector runs on the frame resized to this width
    bool useRoi = false;      // look in `roi` first (faster), whole frame if nothing is found
    Box roi;
    int roiDetectWidth = 256;
    bool embeddings = false;  // also compute every face's embedding (on the full frame)
    double probeU = -1.0;     // >= 0: compute the embedding of the face under this point only
    double probeV = -1.0;
};

struct FaceJobResult {
    int channel = 0;
    uint64_t seq = 0;
    double time = 0.0;
    int frameWidth = 0;
    int frameHeight = 0;
    std::vector<FaceObservation> faces;
    bool usedRoi = false;
    double detectMs = 0.0;
    double embedMs = 0.0;
    std::string error;
};

// Runs detection / recognition on its own thread, never on the caller's (OBS UI / render)
// thread. Only the newest pending job of each channel is kept: if analysis is slower than
// capture, old frames are dropped instead of queuing latency.
class FaceWorker {
public:
    using EngineFactory = std::function<FaceEngine()>;
    using ResultCallback = std::function<void(FaceJobResult)>; // called on the worker thread

    FaceWorker(EngineFactory factory, ResultCallback callback);
    ~FaceWorker();
    FaceWorker(const FaceWorker &) = delete;
    FaceWorker &operator=(const FaceWorker &) = delete;

    void submit(FaceJob job);
    bool busy(int channel) const;
    // Engine status (empty error once loaded fine).
    std::string engineError() const;
    std::string engineInfo() const;
    bool engineReady() const;
    bool hasEmbedder() const;
    // Drops the engine; the next job loads it again with the factory (settings changed).
    void reloadEngine();

    // Synchronous analysis (also used by the worker thread and the tests).
    static FaceJobResult analyze(FaceEngine &engine, const FaceJob &job);

private:
    void run();

    EngineFactory m_factory;
    ResultCallback m_callback;
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::map<int, FaceJob> m_pending;
    std::map<int, bool> m_running;
    bool m_stop = false;
    bool m_reload = true;
    std::string m_error;
    std::string m_info;
    bool m_ready = false;
    bool m_hasEmbedder = false;
    std::thread m_thread;
};

} // namespace netdev::facetrack
