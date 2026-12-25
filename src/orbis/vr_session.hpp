// GTA V in the headset, from taking over the game's screen to giving it back.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "vr_display.hpp"

namespace gvr::orbis {

struct SessionOptions {
    int32_t headsetModule = -1;
    int32_t headset = 0;     // from sceHmdOpen
    bool tracking = true;    // false = leave head tracking out
    bool scripts = true;     // false = leave the camera steering out
};

enum class SessionEnd {
    Stopped,        // the plugin is being unloaded
    HeadsetOff,     // the game is back on the TV and can go to the headset again
    Failed,         // see `failure`; the game is back on the TV
};

// For the log. Takes no lock.
void DescribePictures(char* out, size_t size);

// Returns when the game is back on the TV.
[[nodiscard]] SessionEnd RunSession(const SessionOptions& options, Failure& failure);

}  // namespace gvr::orbis
