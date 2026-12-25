// The headset's orientation, from libSceVrTracker fed with the PlayStation Camera and the headset's own sensors.
// Sequence, structs and values follow ALVR-PS4 (MIT, github.com/nicolas-riera/ALVR-PS4: client/src/tracker.cpp,
// camera.cpp), whose author reports them working on real consoles.
#pragma once

#include <stdint.h>

#include "head_look.hpp"
#include "vr_display.hpp"

namespace gvr::orbis {

[[nodiscard]] bool StartTracker(int32_t headset, Failure& failure);
void StopTracker();

// Asks the tracker for the newest pose. From one thread only.
void UpdateHead();
[[nodiscard]] HeadPose NewestHead();

}  // namespace gvr::orbis
