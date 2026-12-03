#pragma once

#include <vector>

namespace netdev::refcam {

// Image motion produced by a PTZ pan/tilt move, measured at one zoom position.
// panGain  = horizontal content shift (fraction of image width)  per +1.0 ONVIF pan unit
// tiltGain = vertical   content shift (fraction of image height) per +1.0 ONVIF tilt unit
// Signs are kept (a camera whose image moves left when pan increases has panGain < 0),
// so servoing and the inverse mapping need no "invert axis" setting.
struct FovSample {
    double zoom = 0.0;
    double panGain = 0.0;
    double tiltGain = 0.0;
};

class FovModel {
public:
    FovModel() = default;
    explicit FovModel(std::vector<FovSample> samples);

    void setSamples(std::vector<FovSample> samples);
    const std::vector<FovSample> &samples() const { return m_samples; }
    bool isValid() const { return !m_samples.empty(); }

    // Gains at any zoom: log|gain| interpolated linearly in zoom (exact for an
    // exponential zoom curve, a good approximation for linear-focal ones), sign from the
    // nearest sample. Outside the measured range the end slope is extrapolated.
    double panGain(double zoom) const;
    double tiltGain(double zoom) const;

    // Field of view in ONVIF units (pan units across the full image width, tilt units
    // across the full image height). Uses the small-angle (center) gain, so at very wide
    // zoom it slightly over-estimates the true edge-to-edge angle.
    double hfovUnits(double zoom) const;
    double vfovUnits(double zoom) const;

    // Largest zoom in [zoomMin, zoomMax] whose view still contains a region spanning
    // panSpan x tiltSpan ONVIF units. Returns zoomMin if even the widest view is too small.
    double zoomForSpan(double panSpan, double tiltSpan, double zoomMin = 0.0, double zoomMax = 1.0) const;

private:
    static double interpLogGain(const std::vector<FovSample> &s, double zoom, bool pan);
    std::vector<FovSample> m_samples; // sorted by zoom
};

} // namespace netdev::refcam
