#include "facetrack/face-decoders.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace netdev::facetrack {

namespace {

int64_t lastDim(const TensorView &t)
{
    return t.shape.empty() ? 0 : t.shape.back();
}

// Rows of a [1, N, C] / [N, C] tensor.
size_t rows(const TensorView &t)
{
    const int64_t c = lastDim(t);
    return c > 0 ? t.count() / static_cast<size_t>(c) : 0;
}

// Groups outputs by their last dimension (1 = score, 4 = box, 10 = keypoints), each group
// sorted from the finest stride (most rows) to the coarsest.
std::map<int64_t, std::vector<const TensorView *>> groupByLastDim(const std::vector<TensorView> &outs)
{
    std::map<int64_t, std::vector<const TensorView *>> g;
    for (const TensorView &t : outs) {
        g[lastDim(t)].push_back(&t);
    }
    for (auto &kv : g) {
        std::stable_sort(kv.second.begin(), kv.second.end(),
                         [](const TensorView *a, const TensorView *b) { return rows(*a) > rows(*b); });
    }
    return g;
}

const TensorView *byName(const std::vector<TensorView> &outs, const std::string &name)
{
    for (const TensorView &t : outs) {
        if (t.name == name) {
            return &t;
        }
    }
    return nullptr;
}

} // namespace

void landmarksFromBox(FaceDetection &d)
{
    static const double rel[kLandmarks][2] = {{0.32, 0.40}, {0.68, 0.40}, {0.50, 0.58}, {0.36, 0.76}, {0.64, 0.76}};
    for (int i = 0; i < kLandmarks; ++i) {
        d.landmarks[i] = Vec2{d.box.x + rel[i][0] * d.box.w, d.box.y + rel[i][1] * d.box.h};
    }
}

PixelDetections decodeYuNet(const std::vector<TensorView> &outputs, int inputW, int inputH, double scoreThreshold,
                            std::string *error)
{
    PixelDetections dets;
    static const int strides[3] = {8, 16, 32};
    const TensorView *cls[3], *obj[3], *bbox[3], *kps[3];
    bool named = true;
    for (int i = 0; i < 3; ++i) {
        const std::string s = std::to_string(strides[i]);
        cls[i] = byName(outputs, "cls_" + s);
        obj[i] = byName(outputs, "obj_" + s);
        bbox[i] = byName(outputs, "bbox_" + s);
        kps[i] = byName(outputs, "kps_" + s);
        named = named && cls[i] && obj[i] && bbox[i] && kps[i];
    }
    if (!named) {
        // Unnamed export: 12 outputs in the order cls x3, obj x3, bbox x3, kps x3.
        if (outputs.size() != 12) {
            if (error) {
                *error = "unexpected YuNet outputs (" + std::to_string(outputs.size()) + ")";
            }
            return dets;
        }
        for (int i = 0; i < 3; ++i) {
            cls[i] = &outputs[i];
            obj[i] = &outputs[3 + i];
            bbox[i] = &outputs[6 + i];
            kps[i] = &outputs[9 + i];
        }
    }
    for (int i = 0; i < 3; ++i) {
        const int stride = strides[i];
        const int cols = inputW / stride;
        const int rowsN = inputH / stride;
        const size_t n = static_cast<size_t>(cols) * static_cast<size_t>(rowsN);
        if (rows(*cls[i]) < n || rows(*obj[i]) < n || rows(*bbox[i]) < n || rows(*kps[i]) < n ||
            lastDim(*bbox[i]) != 4 || lastDim(*kps[i]) != 10) {
            if (error) {
                *error = "YuNet output size does not match the input size";
            }
            return PixelDetections();
        }
        for (int r = 0; r < rowsN; ++r) {
            for (int c = 0; c < cols; ++c) {
                const size_t idx = static_cast<size_t>(r) * cols + c;
                const double cs = std::clamp<double>(cls[i]->data[idx], 0.0, 1.0);
                const double os = std::clamp<double>(obj[i]->data[idx], 0.0, 1.0);
                const double score = std::sqrt(cs * os);
                if (score < scoreThreshold) {
                    continue;
                }
                const float *b = bbox[i]->data + idx * 4;
                const double cx = (c + b[0]) * stride;
                const double cy = (r + b[1]) * stride;
                const double w = std::exp(static_cast<double>(b[2])) * stride;
                const double h = std::exp(static_cast<double>(b[3])) * stride;
                FaceDetection d;
                d.box = Box{cx - 0.5 * w, cy - 0.5 * h, w, h};
                d.score = score;
                const float *k = kps[i]->data + idx * 10;
                for (int j = 0; j < kLandmarks; ++j) {
                    d.landmarks[j] = Vec2{(k[2 * j] + c) * stride, (k[2 * j + 1] + r) * static_cast<double>(stride)};
                }
                dets.push_back(d);
            }
        }
    }
    return dets;
}

PixelDetections decodeScrfd(const std::vector<TensorView> &outputs, int inputW, int inputH, double scoreThreshold,
                            std::string *error)
{
    PixelDetections dets;
    auto g = groupByLastDim(outputs);
    const auto &scores = g[1];
    const auto &boxes = g[4];
    const auto &kpss = g[10];
    const bool hasKps = kpss.size() == scores.size();
    if (scores.empty() || scores.size() != boxes.size() || scores.size() > 5) {
        if (error) {
            *error = "unexpected SCRFD outputs (" + std::to_string(outputs.size()) + ")";
        }
        return dets;
    }
    static const int strides5[5] = {8, 16, 32, 64, 128};
    for (size_t level = 0; level < scores.size(); ++level) {
        const int stride = strides5[level];
        const int cols = inputW / stride;
        const int rowsN = inputH / stride;
        const size_t cells = static_cast<size_t>(cols) * static_cast<size_t>(rowsN);
        const size_t n = rows(*scores[level]);
        if (cells == 0 || n % cells != 0 || rows(*boxes[level]) != n || (hasKps && rows(*kpss[level]) != n)) {
            if (error) {
                *error = "SCRFD output size does not match the input size";
            }
            return PixelDetections();
        }
        const size_t anchors = n / cells;
        for (size_t idx = 0; idx < n; ++idx) {
            const double score = scores[level]->data[idx];
            if (score < scoreThreshold) {
                continue;
            }
            const size_t cell = idx / anchors;
            const double ax = static_cast<double>(cell % cols) * stride;
            const double ay = static_cast<double>(cell / cols) * stride;
            const float *b = boxes[level]->data + idx * 4;
            const double x1 = ax - b[0] * stride, y1 = ay - b[1] * stride;
            const double x2 = ax + b[2] * stride, y2 = ay + b[3] * stride;
            FaceDetection d;
            d.box = Box{x1, y1, x2 - x1, y2 - y1};
            d.score = score;
            if (hasKps) {
                const float *k = kpss[level]->data + idx * 10;
                for (int j = 0; j < kLandmarks; ++j) {
                    d.landmarks[j] = Vec2{ax + k[2 * j] * stride, ay + k[2 * j + 1] * static_cast<double>(stride)};
                }
            } else {
                landmarksFromBox(d);
            }
            dets.push_back(d);
        }
    }
    return dets;
}

PixelDetections nonMaxSuppression(PixelDetections dets, double iouThreshold, int topK)
{
    std::sort(dets.begin(), dets.end(), [](const FaceDetection &a, const FaceDetection &b) { return a.score > b.score; });
    PixelDetections keep;
    for (const FaceDetection &d : dets) {
        bool ok = true;
        for (const FaceDetection &k : keep) {
            if (iou(d.box, k.box) > iouThreshold) {
                ok = false;
                break;
            }
        }
        if (ok) {
            keep.push_back(d);
            if (static_cast<int>(keep.size()) >= topK) {
                break;
            }
        }
    }
    return keep;
}

} // namespace netdev::facetrack
