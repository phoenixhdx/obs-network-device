#pragma once

#include <set>
#include <string>
#include <vector>

namespace netdev::refcam {

// Which of the PTZs associated with a reference camera should a click move?

struct PtzCandidate {
    std::string key;                    // persistent PTZ identity (camera storage key)
    std::vector<std::string> sourceIds; // OBS source UUIDs that show this PTZ
    bool calibrated = false;
    bool online = true;                 // the PTZ is currently available in OBS
};

struct SelectionInput {
    std::vector<PtzCandidate> ptzs;
    int selected = 0;           // PTZ chosen by the operator (button / hotkey 1..N)
    bool avoidProgram = false;  // "don't move the camera that is on Program"
    bool force = false;         // operator override (e.g. Shift+click)
    std::set<std::string> programSources; // source UUIDs visible on Program
    std::set<std::string> previewSources; // source UUIDs visible on Preview (Studio Mode)
};

enum class SelectionWarning {
    None,
    NoPtz,               // nothing associated / selected index invalid
    NotCalibrated,       // chosen PTZ has no calibration
    SwitchedFromProgram, // selected PTZ is live; another one is moved instead
    AllOnProgram,        // every usable PTZ is live: nothing is moved
};

struct SelectionResult {
    int index = -1; // PTZ to move, -1 = none
    bool switched = false;
    SelectionWarning warning = SelectionWarning::None;
};

bool isOnProgram(const PtzCandidate &c, const std::set<std::string> &programSources);

SelectionResult choosePtzForClick(const SelectionInput &in);

} // namespace netdev::refcam
