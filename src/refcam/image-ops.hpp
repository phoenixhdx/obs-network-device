#pragma once

#include "refcam/refcam-types.hpp"

#include <deque>
#include <string>

namespace netdev::refcam {

// Box-filter (area average) resize. Works for up- and down-scaling.
GrayFrame resizeGray(const GrayFrame &src, int dstW, int dstH);

// ---------------------------------------------------------------------------
// Bright target (IR LED / phone flashlight / small lamp) detection
// ---------------------------------------------------------------------------

struct BlobParams {
    // Absolute floor for the threshold (0..255). Pixels must be at least this bright
    // (or this much brighter than the background frame when one is given).
    double minPeak = 170.0;
    // Adaptive part: threshold = max(minPeak, mean + kSigma * stddev), capped at 250.
    double kSigma = 5.0;
    // Accepted blob area, in pixels and as a fraction of the image area.
    int minAreaPx = 1;
    double maxAreaFraction = 0.004;
    // Reject streaks/reflections on edges: bounding-box aspect and fill ratio.
    double maxElongation = 4.0;
    double minFillRatio = 0.25;
    // When the second best candidate scores >= ambiguityRatio * best, the result is
    // flagged ambiguous (two LEDs, a lamp, a specular highlight...).
    double ambiguityRatio = 0.6;
};

struct BlobResult {
    bool found = false;
    bool ambiguous = false;
    double x = 0.0; // normalized centroid 0..1 (origin top-left)
    double y = 0.0;
    double areaPx = 0.0;
    double peak = 0.0;
    double threshold = 0.0;
    double score = 0.0;
    int candidates = 0;
    std::string reason; // why nothing was found (for the UI)
};

// Detects the single brightest compact blob. If `background` is given (same size, e.g.
// captured with the LED switched off), detection runs on max(0, frame - background) so
// that lamps and windows that were already bright are ignored.
BlobResult detectBrightBlob(const GrayFrame &frame, const BlobParams &params,
                            const GrayFrame *background = nullptr);

// Accumulates successive detections and reports a stable target when the last
// `window` detections all found the same unambiguous blob within `tolerance`
// (normalized units).
class BlobStabilizer {
public:
    explicit BlobStabilizer(int window = 4, double tolerance = 0.004)
        : m_window(window < 1 ? 1 : window), m_tolerance(tolerance)
    {
    }

    void reset() { m_history.clear(); }
    void push(const BlobResult &r);
    bool isStable() const;
    // Mean of the stable window (valid only when isStable()).
    Vec2 stablePosition() const;
    int window() const { return m_window; }
    int filled() const { return static_cast<int>(m_history.size()); }

private:
    int m_window;
    double m_tolerance;
    std::deque<BlobResult> m_history;
};

// ---------------------------------------------------------------------------
// Phase correlation (translation between two frames of the same camera)
// ---------------------------------------------------------------------------

struct ShiftResult {
    bool ok = false;
    // Content translation from `a` to `b` in pixels of the input frames:
    // b(x, y) ~= a(x - dx, y - dy).
    double dx = 0.0;
    double dy = 0.0;
    double response = 0.0; // normalized correlation peak (0..1), ~0.02 for unrelated images
};

// `workWidth` must be a power of two; the height is chosen as the next power of two of
// the proportional height. Frames must have the same size.
ShiftResult phaseCorrelate(const GrayFrame &a, const GrayFrame &b, int workWidth = 256,
                           double minResponse = 0.05);

} // namespace netdev::refcam
