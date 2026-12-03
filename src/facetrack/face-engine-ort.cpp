// ONNX Runtime (MIT) implementation of the face detector / recognizer.
//
// The runtime is not linked: it is loaded at run time (LoadLibrary / dlopen) from next to
// the plugin binary or from a user-chosen path, and the C++ API is initialized manually
// (ORT_API_MANUAL_INIT). OBS therefore loads the plugin even when the runtime is missing,
// and Windows never picks up the unrelated System32\onnxruntime.dll by name.

#include "facetrack/face-engine.hpp"

#include "facetrack/face-decoders.hpp"
#include "facetrack/face-image.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>

#if defined(NETDEV_HAVE_ORT)

#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#endif

namespace netdev::facetrack {

double defaultMatchThreshold(EmbedderKind kind)
{
    // SFace: cosine 0.363 (OpenCV Zoo model card). ArcFace (w600k_r50 / glint360k):
    // ~0.28-0.32 is the usual operating point on IJB-style verification.
    return kind == EmbedderKind::SFace ? 0.363 : 0.30;
}

#if !defined(NETDEV_HAVE_ORT)

bool onnxRuntimeCompiledIn()
{
    return false;
}

FaceEngine createOnnxFaceEngine(const FaceEngineConfig &)
{
    FaceEngine e;
    e.error = "This build of the plugin has no ONNX Runtime face engine (built without the ONNX Runtime headers).";
    return e;
}

#else

bool onnxRuntimeCompiledIn()
{
    return true;
}

namespace {

#ifdef _WIN32
std::wstring widen(const std::string &s)
{
    if (s.empty()) {
        return std::wstring();
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring &w)
{
    if (w.empty()) {
        return std::string();
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
#endif

// Directory of the module (plugin .dll/.so/.dylib) that contains this code.
std::string thisModuleDir()
{
#ifdef _WIN32
    HMODULE h = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&thisModuleDir), &h)) {
        return std::string();
    }
    wchar_t buf[4096];
    const DWORD n = GetModuleFileNameW(h, buf, 4096);
    std::wstring p(buf, n);
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::string() : narrow(p.substr(0, slash));
#else
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void *>(&thisModuleDir), &info) || !info.dli_fname) {
        return std::string();
    }
    std::string p(info.dli_fname);
    const size_t slash = p.find_last_of('/');
    return slash == std::string::npos ? std::string() : p.substr(0, slash);
#endif
}

using GetApiBaseFn = const OrtApiBase *(ORT_API_CALL *)();

struct RuntimeState {
    std::mutex mutex;
    const OrtApi *api = nullptr;
    std::string loadedFrom;
    std::string version;
    // Intentionally leaked: destroying the environment from a static destructor, after the
    // runtime's own statics are gone, crashes at process exit.
    Ort::Env *env = nullptr;
};

RuntimeState &runtime()
{
    static RuntimeState s;
    return s;
}

std::vector<std::string> runtimeCandidates(const std::string &explicitPath)
{
    std::vector<std::string> c;
    if (!explicitPath.empty()) {
        c.push_back(explicitPath);
    }
    const std::string dir = thisModuleDir();
#ifdef _WIN32
    const char *names[] = {"onnxruntime.dll"};
    const char sep = '\\';
#elif defined(__APPLE__)
    const char *names[] = {"libonnxruntime.dylib", "libonnxruntime.1.dylib"};
    const char sep = '/';
#else
    const char *names[] = {"libonnxruntime.so.1", "libonnxruntime.so"};
    const char sep = '/';
#endif
    if (!dir.empty()) {
        for (const char *n : names) {
            c.push_back(dir + sep + n);
            c.push_back(dir + sep + "obs-network-device" + sep + n);
        }
    }
#ifndef _WIN32
    // System search path (never on Windows: System32 has an unrelated, older onnxruntime.dll).
    for (const char *n : names) {
        c.push_back(n);
    }
#endif
    return c;
}

const OrtApi *loadRuntime(const std::string &explicitPath, std::string &error)
{
    RuntimeState &rt = runtime();
    std::lock_guard<std::mutex> lock(rt.mutex);
    if (rt.api) {
        return rt.api;
    }
    std::string errors;
    for (const std::string &path : runtimeCandidates(explicitPath)) {
#ifdef _WIN32
        HMODULE h = LoadLibraryExW(widen(path).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!h) {
            continue;
        }
        auto fn = reinterpret_cast<GetApiBaseFn>(reinterpret_cast<void *>(GetProcAddress(h, "OrtGetApiBase")));
#else
        void *h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            continue;
        }
        auto fn = reinterpret_cast<GetApiBaseFn>(dlsym(h, "OrtGetApiBase"));
#endif
        if (!fn) {
            errors += path + ": not an ONNX Runtime library; ";
            continue;
        }
        const OrtApiBase *base = fn();
        const OrtApi *api = base ? base->GetApi(ORT_API_VERSION) : nullptr;
        if (!api) {
            errors += path + ": ONNX Runtime " + (base ? base->GetVersionString() : "?") + " is older than required (API " +
                      std::to_string(ORT_API_VERSION) + "); ";
            continue;
        }
        Ort::InitApi(api);
        try {
            rt.env = new Ort::Env(ORT_LOGGING_LEVEL_ERROR, "obs-network-device-face");
        } catch (const std::exception &e) {
            errors += path + ": " + e.what() + "; ";
            continue;
        }
        rt.api = api;
        rt.loadedFrom = path;
        rt.version = base->GetVersionString();
        return api;
    }
    error = "ONNX Runtime library not found" + (errors.empty() ? std::string() : " (" + errors + ")") +
            ". Install the plugin package that includes it, or set its path in the face tracking settings.";
    return nullptr;
}

std::basic_string<ORTCHAR_T> ortPath(const std::string &utf8)
{
#ifdef _WIN32
    return widen(utf8);
#else
    return utf8;
#endif
}

Ort::SessionOptions makeOptions(const FaceEngineConfig &cfg, std::string &provider)
{
    Ort::SessionOptions so;
    so.SetIntraOpNumThreads(std::max(1, cfg.threads));
    so.SetInterOpNumThreads(1);
    so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    provider = "CPU";
    if (cfg.preferGpu) {
        try {
            OrtCUDAProviderOptions cuda{};
            so.AppendExecutionProvider_CUDA(cuda);
            provider = "CUDA";
        } catch (const std::exception &) {
#ifdef _WIN32
            try {
                so.AppendExecutionProvider("DML", {});
                provider = "DirectML";
            } catch (const std::exception &) {
            }
#endif
        }
    }
    return so;
}

struct IoNames {
    std::vector<std::string> in, out;
    std::vector<const char *> inPtr, outPtr;
    std::vector<int64_t> inShape;

    void read(Ort::Session &s)
    {
        Ort::AllocatorWithDefaultOptions al;
        for (size_t i = 0; i < s.GetInputCount(); ++i) {
            in.push_back(s.GetInputNameAllocated(i, al).get());
        }
        for (size_t i = 0; i < s.GetOutputCount(); ++i) {
            out.push_back(s.GetOutputNameAllocated(i, al).get());
        }
        for (auto &n : in) {
            inPtr.push_back(n.c_str());
        }
        for (auto &n : out) {
            outPtr.push_back(n.c_str());
        }
        if (!in.empty()) {
            inShape = s.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
        }
    }
};

// NCHW float tensor of `img` placed at the top-left of a W x H canvas (zeros elsewhere),
// value = (pixel - mean) * scale, channel order RGB or BGR.
void fillNchw(const RgbFrame &img, int W, int H, bool bgr, float mean, float scale, std::vector<float> &out)
{
    const size_t plane = static_cast<size_t>(W) * H;
    out.assign(plane * 3, (0.0f - mean) * scale);
    const int w = std::min(W, img.width), h = std::min(H, img.height);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t *p = img.px(x, y);
            const size_t o = static_cast<size_t>(y) * W + x;
            for (int c = 0; c < 3; ++c) {
                const int src = bgr ? 2 - c : c;
                out[c * plane + o] = (static_cast<float>(p[src]) - mean) * scale;
            }
        }
    }
}

class OrtDetector final : public IFaceDetector {
public:
    OrtDetector(DetectorKind kind, std::unique_ptr<Ort::Session> s, const FaceEngineConfig &cfg)
        : m_kind(kind), m_session(std::move(s)), m_score(cfg.scoreThreshold), m_nms(cfg.nmsThreshold)
    {
        m_io.read(*m_session);
        if (m_io.inShape.size() == 4 && m_io.inShape[2] > 0 && m_io.inShape[3] > 0) {
            m_fixedH = static_cast<int>(m_io.inShape[2]);
            m_fixedW = static_cast<int>(m_io.inShape[3]);
        }
    }

    std::string name() const override { return m_kind == DetectorKind::YuNet ? "YuNet" : "SCRFD"; }

    std::vector<FaceDetection> detect(const RgbFrame &frame) override
    {
        std::vector<FaceDetection> result;
        if (frame.empty()) {
            return result;
        }
        int inW, inH;
        double scale = 1.0;
        RgbFrame img;
        const RgbFrame *use = &frame;
        if (m_fixedW > 0) {
            inW = m_fixedW;
            inH = m_fixedH;
            scale = std::min(static_cast<double>(inW) / frame.width, static_cast<double>(inH) / frame.height);
            const int w = std::max(1, static_cast<int>(std::lround(frame.width * scale)));
            const int h = std::max(1, static_cast<int>(std::lround(frame.height * scale)));
            img = resizeRgb(frame, w, h);
            use = &img;
        } else {
            inW = ((frame.width + 31) / 32) * 32;
            inH = ((frame.height + 31) / 32) * 32;
        }
        if (m_kind == DetectorKind::YuNet) {
            fillNchw(*use, inW, inH, true, 0.0f, 1.0f, m_input);
        } else {
            fillNchw(*use, inW, inH, false, 127.5f, 1.0f / 128.0f, m_input);
        }
        const int64_t shape[4] = {1, 3, inH, inW};
        Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value input = Ort::Value::CreateTensor<float>(mem, m_input.data(), m_input.size(), shape, 4);
        std::vector<Ort::Value> outs = m_session->Run(Ort::RunOptions{nullptr}, m_io.inPtr.data(), &input, 1,
                                                      m_io.outPtr.data(), m_io.outPtr.size());
        std::vector<TensorView> views;
        for (size_t i = 0; i < outs.size(); ++i) {
            TensorView v;
            v.name = m_io.out[i];
            v.shape = outs[i].GetTensorTypeAndShapeInfo().GetShape();
            v.data = outs[i].GetTensorData<float>();
            views.push_back(std::move(v));
        }
        std::string err;
        PixelDetections px = m_kind == DetectorKind::YuNet ? decodeYuNet(views, inW, inH, m_score, &err)
                                                           : decodeScrfd(views, inW, inH, m_score, &err);
        px = nonMaxSuppression(std::move(px), m_nms, 100);
        const double sx = 1.0 / (scale * frame.width), sy = 1.0 / (scale * frame.height);
        for (FaceDetection d : px) {
            d.box = Box{d.box.x * sx, d.box.y * sy, d.box.w * sx, d.box.h * sy};
            for (Vec2 &l : d.landmarks) {
                l = Vec2{l.x * sx, l.y * sy};
            }
            result.push_back(d);
        }
        return result;
    }

private:
    DetectorKind m_kind;
    std::unique_ptr<Ort::Session> m_session;
    IoNames m_io;
    int m_fixedW = 0, m_fixedH = 0;
    double m_score, m_nms;
    std::vector<float> m_input;
};

class OrtEmbedder final : public IFaceEmbedder {
public:
    OrtEmbedder(EmbedderKind kind, std::unique_ptr<Ort::Session> s, double threshold)
        : m_kind(kind), m_session(std::move(s)), m_threshold(threshold)
    {
        m_io.read(*m_session);
    }

    std::string name() const override { return m_kind == EmbedderKind::SFace ? "SFace" : "ArcFace"; }
    double matchThreshold() const override { return m_threshold; }

    bool embed(const RgbFrame &frame, const FaceDetection &det, Embedding &out) override
    {
        if (frame.empty()) {
            return false;
        }
        const RgbFrame crop = alignFace112(frame, det);
        if (m_kind == EmbedderKind::SFace) {
            fillNchw(crop, 112, 112, false, 0.0f, 1.0f, m_input);
        } else {
            fillNchw(crop, 112, 112, false, 127.5f, 1.0f / 127.5f, m_input);
        }
        const int64_t shape[4] = {1, 3, 112, 112};
        Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value input = Ort::Value::CreateTensor<float>(mem, m_input.data(), m_input.size(), shape, 4);
        std::vector<Ort::Value> outs =
            m_session->Run(Ort::RunOptions{nullptr}, m_io.inPtr.data(), &input, 1, m_io.outPtr.data(), 1);
        if (outs.empty()) {
            return false;
        }
        const size_t n = outs[0].GetTensorTypeAndShapeInfo().GetElementCount();
        const float *p = outs[0].GetTensorData<float>();
        out.assign(p, p + n);
        l2Normalize(out);
        return !out.empty();
    }

private:
    EmbedderKind m_kind;
    std::unique_ptr<Ort::Session> m_session;
    IoNames m_io;
    double m_threshold;
    std::vector<float> m_input;
};

} // namespace

FaceEngine createOnnxFaceEngine(const FaceEngineConfig &cfg)
{
    FaceEngine e;
    std::string err;
    if (!loadRuntime(cfg.runtimeLibrary, err)) {
        e.error = err;
        return e;
    }
    RuntimeState &rt = runtime();
    std::string provider;
    try {
        Ort::SessionOptions so = makeOptions(cfg, provider);
        if (cfg.detectorModel.empty()) {
            e.error = "No face detector model configured.";
            return e;
        }
        auto ds = std::make_unique<Ort::Session>(*rt.env, ortPath(cfg.detectorModel).c_str(), so);
        e.detector = std::make_unique<OrtDetector>(cfg.detector, std::move(ds), cfg);
    } catch (const std::exception &ex) {
        e.error = std::string("Cannot load the face detector model (") + cfg.detectorModel + "): " + ex.what();
        return e;
    }
    if (!cfg.embedderModel.empty()) {
        try {
            std::string p2;
            Ort::SessionOptions so = makeOptions(cfg, p2);
            auto es = std::make_unique<Ort::Session>(*rt.env, ortPath(cfg.embedderModel).c_str(), so);
            const double thr = cfg.matchThreshold > 0.0 ? cfg.matchThreshold : defaultMatchThreshold(cfg.embedder);
            e.embedder = std::make_unique<OrtEmbedder>(cfg.embedder, std::move(es), thr);
        } catch (const std::exception &ex) {
            e.error = std::string("Cannot load the face recognizer model (") + cfg.embedderModel + "): " + ex.what();
        }
    } else {
        e.error = "No face recognizer model configured: the same person cannot be confirmed.";
    }
    e.info = "ONNX Runtime " + rt.version + " (" + provider + ") from " + rt.loadedFrom;
    return e;
}

#endif

} // namespace netdev::facetrack
