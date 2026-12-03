#include "refcam/fov-model.hpp"

#include <algorithm>
#include <cmath>

namespace netdev::refcam {

FovModel::FovModel(std::vector<FovSample> samples)
{
    setSamples(std::move(samples));
}

void FovModel::setSamples(std::vector<FovSample> samples)
{
    samples.erase(std::remove_if(samples.begin(), samples.end(),
                                 [](const FovSample &s) {
                                     return !(std::abs(s.panGain) > 1e-9) || !(std::abs(s.tiltGain) > 1e-9) ||
                                            !std::isfinite(s.panGain) || !std::isfinite(s.tiltGain);
                                 }),
                  samples.end());
    std::sort(samples.begin(), samples.end(), [](const FovSample &a, const FovSample &b) { return a.zoom < b.zoom; });
    m_samples = std::move(samples);
}

double FovModel::interpLogGain(const std::vector<FovSample> &s, double zoom, bool pan)
{
    const auto g = [pan](const FovSample &x) { return pan ? x.panGain : x.tiltGain; };
    if (s.empty()) {
        return 0.0;
    }
    if (s.size() == 1) {
        return g(s.front());
    }
    size_t i = 0;
    if (zoom <= s.front().zoom) {
        i = 0;
    } else if (zoom >= s.back().zoom) {
        i = s.size() - 2;
    } else {
        while (i + 1 < s.size() && s[i + 1].zoom < zoom) {
            ++i;
        }
    }
    const FovSample &a = s[i];
    const FovSample &b = s[i + 1];
    const double dz = b.zoom - a.zoom;
    const double t = (std::abs(dz) < 1e-9) ? 0.0 : (zoom - a.zoom) / dz;
    const double la = std::log(std::abs(g(a)));
    const double lb = std::log(std::abs(g(b)));
    const double mag = std::exp(la + (lb - la) * t);
    const double sign = (std::abs(zoom - a.zoom) <= std::abs(zoom - b.zoom)) ? (g(a) < 0 ? -1.0 : 1.0)
                                                                            : (g(b) < 0 ? -1.0 : 1.0);
    return sign * mag;
}

double FovModel::panGain(double zoom) const
{
    return interpLogGain(m_samples, zoom, true);
}

double FovModel::tiltGain(double zoom) const
{
    return interpLogGain(m_samples, zoom, false);
}

double FovModel::hfovUnits(double zoom) const
{
    const double g = std::abs(panGain(zoom));
    return g > 1e-9 ? 1.0 / g : 0.0;
}

double FovModel::vfovUnits(double zoom) const
{
    const double g = std::abs(tiltGain(zoom));
    return g > 1e-9 ? 1.0 / g : 0.0;
}

double FovModel::zoomForSpan(double panSpan, double tiltSpan, double zoomMin, double zoomMax) const
{
    if (!isValid()) {
        return zoomMin;
    }
    const auto fits = [&](double z) {
        return hfovUnits(z) >= std::abs(panSpan) && vfovUnits(z) >= std::abs(tiltSpan);
    };
    if (!fits(zoomMin)) {
        return zoomMin;
    }
    if (fits(zoomMax)) {
        return zoomMax;
    }
    // FOV shrinks with zoom: bisection on the boundary.
    double lo = zoomMin;
    double hi = zoomMax;
    for (int i = 0; i < 50; ++i) {
        const double mid = 0.5 * (lo + hi);
        if (fits(mid)) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

} // namespace netdev::refcam
