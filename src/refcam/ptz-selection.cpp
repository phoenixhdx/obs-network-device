#include "refcam/ptz-selection.hpp"

namespace netdev::refcam {

bool isOnProgram(const PtzCandidate &c, const std::set<std::string> &programSources)
{
    for (const std::string &id : c.sourceIds) {
        if (!id.empty() && programSources.count(id)) {
            return true;
        }
    }
    return false;
}

SelectionResult choosePtzForClick(const SelectionInput &in)
{
    SelectionResult r;
    const int n = static_cast<int>(in.ptzs.size());
    if (n == 0 || in.selected < 0 || in.selected >= n) {
        r.warning = SelectionWarning::NoPtz;
        return r;
    }
    const auto usable = [&](int i) {
        const PtzCandidate &c = in.ptzs[static_cast<size_t>(i)];
        return c.calibrated && c.online;
    };

    const PtzCandidate &sel = in.ptzs[static_cast<size_t>(in.selected)];
    if (!in.avoidProgram || in.force || !isOnProgram(sel, in.programSources)) {
        r.index = in.selected;
        if (!usable(in.selected)) {
            r.warning = SelectionWarning::NotCalibrated;
            r.index = -1;
        }
        return r;
    }

    // Selected PTZ is live: prefer a usable PTZ that is on Preview, then the next usable one
    // (cyclic order after the selected one) that is not on Program.
    int fallback = -1;
    for (int step = 1; step < n; ++step) {
        const int i = (in.selected + step) % n;
        const PtzCandidate &c = in.ptzs[static_cast<size_t>(i)];
        if (!usable(i) || isOnProgram(c, in.programSources)) {
            continue;
        }
        if (isOnProgram(c, in.previewSources)) {
            r.index = i;
            r.switched = true;
            r.warning = SelectionWarning::SwitchedFromProgram;
            return r;
        }
        if (fallback < 0) {
            fallback = i;
        }
    }
    if (fallback >= 0) {
        r.index = fallback;
        r.switched = true;
        r.warning = SelectionWarning::SwitchedFromProgram;
        return r;
    }
    r.warning = SelectionWarning::AllOnProgram;
    return r;
}

} // namespace netdev::refcam
