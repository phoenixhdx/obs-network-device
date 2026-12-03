#pragma once

#include "facetrack/face-types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace netdev::facetrack {

// Read-only view of one output tensor of a detector network.
struct TensorView {
    std::string name;
    std::vector<int64_t> shape;
    const float *data = nullptr;
    size_t count() const
    {
        size_t n = 1;
        for (int64_t d : shape) {
            n *= static_cast<size_t>(d > 0 ? d : 0);
        }
        return shape.empty() ? 0 : n;
    }
};

// Detections in PIXELS of the network input (the padded / resized tensor), before mapping
// back to the frame.
using PixelDetections = std::vector<FaceDetection>;

// YuNet (OpenCV Zoo, MIT): outputs cls_{8,16,32}, obj_{8,16,32}, bbox_{8,16,32},
// kps_{8,16,32} on a grid of inputW/stride x inputH/stride cells (one prior per cell).
// score = sqrt(cls * obj). Same decoding as OpenCV's FaceDetectorYN.
PixelDetections decodeYuNet(const std::vector<TensorView> &outputs, int inputW, int inputH, double scoreThreshold,
                            std::string *error = nullptr);

// SCRFD (InsightFace; user-supplied model): 9 outputs = scores, boxes (distances) and
// keypoints for strides 8, 16, 32 with 2 anchors per cell, in that group order (the order
// of the official export). Models without keypoints (6 outputs) get landmarks estimated
// from the box.
PixelDetections decodeScrfd(const std::vector<TensorView> &outputs, int inputW, int inputH, double scoreThreshold,
                            std::string *error = nullptr);

// Greedy non-maximum suppression by IoU, best score first, at most topK results.
PixelDetections nonMaxSuppression(PixelDetections dets, double iouThreshold, int topK = 200);

// Landmarks guessed from a face box (used when a detector gives none).
void landmarksFromBox(FaceDetection &d);

} // namespace netdev::facetrack
