#pragma once

#include "facetrack/face-types.hpp"

#include <memory>
#include <string>
#include <vector>

namespace netdev::facetrack {

// Face detector: every face of `frame`, boxes and landmarks normalized to the frame.
class IFaceDetector {
public:
    virtual ~IFaceDetector() = default;
    virtual std::vector<FaceDetection> detect(const RgbFrame &frame) = 0;
    virtual std::string name() const = 0;
};

// Face recognizer: L2-normalized embedding of one detected face of `frame`. Embeddings are
// compared with cosineSimilarity(); matchThreshold() is the model's "same person" cut-off.
class IFaceEmbedder {
public:
    virtual ~IFaceEmbedder() = default;
    virtual bool embed(const RgbFrame &frame, const FaceDetection &det, Embedding &out) = 0;
    virtual double matchThreshold() const = 0;
    virtual std::string name() const = 0;
};

enum class DetectorKind {
    YuNet = 0, // OpenCV Zoo YuNet (MIT), default, downloaded at build time
    Scrfd,     // InsightFace SCRFD: user-supplied, non-commercial research license
};

enum class EmbedderKind {
    SFace = 0, // OpenCV Zoo SFace (Apache-2.0), default, downloaded at build time
    ArcFace,   // InsightFace ArcFace (e.g. w600k_r50): user-supplied, non-commercial research license
};

struct FaceEngineConfig {
    // ONNX Runtime shared library (onnxruntime.dll / libonnxruntime.so / .dylib). Empty =
    // next to the plugin binary, then the system search path.
    std::string runtimeLibrary;
    DetectorKind detector = DetectorKind::YuNet;
    std::string detectorModel;
    EmbedderKind embedder = EmbedderKind::SFace;
    std::string embedderModel;
    int threads = 2;          // intra-op threads per session
    bool preferGpu = false;   // try the CUDA execution provider, fall back to CPU
    double scoreThreshold = 0.6;
    double nmsThreshold = 0.3;
    // Similarity cut-off override (<= 0: the model default, 0.363 for SFace, 0.30 for ArcFace).
    double matchThreshold = 0.0;
};

struct FaceEngine {
    std::unique_ptr<IFaceDetector> detector;
    std::unique_ptr<IFaceEmbedder> embedder; // may be null (detection only)
    std::string error;                       // why the engine (or a part of it) is unavailable
    std::string info;                        // runtime / provider description
    bool ok() const { return detector != nullptr; }
};

// Default similarity cut-offs.
double defaultMatchThreshold(EmbedderKind kind);

// True when the plugin was built with the ONNX Runtime engine.
bool onnxRuntimeCompiledIn();

// Creates the ONNX Runtime engine (YuNet/SCRFD + SFace/ArcFace). Never throws; on failure
// `error` explains what is missing (runtime library, model file, incompatible model).
FaceEngine createOnnxFaceEngine(const FaceEngineConfig &config);

} // namespace netdev::facetrack
