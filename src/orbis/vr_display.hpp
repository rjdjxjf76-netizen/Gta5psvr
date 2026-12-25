// The headset picture: two VR buffers on the game's video output, the 120 Hz VR mode, and libSceHmd's compositor.
// Call order and values follow ALVR-PS4 (MIT, github.com/nicolas-riera/ALVR-PS4: client/src/screen.cpp, reproj.cpp,
// docs/psvr-technical-reference.md), whose author reports them working on real consoles.
#pragma once

#include <stdint.h>

#include "gpu.hpp"
#include "rotation.hpp"

namespace gvr::orbis {

struct Failure {
    const char* step = "";
    int32_t code = 0;
};

[[nodiscard]] bool StartDisplay(int32_t headsetModule, int32_t videoHandle, Failure& failure);
void StopDisplay();

// The picture on a flat floating screen, as the system draws it. Needs no head tracking.
[[nodiscard]] int32_t ShowFlat(const gpu::Texture& picture);

struct WorldPicture {
    gpu::Texture texture = {};
    float tangentX = 0;  // of half its width and height, seen from the eyes
    float tangentY = 0;
    Quat rotation;       // where it hangs around the player, in tracker space
    uint64_t headTimeUs = 0;
};
// The same picture for both eyes, fixed in the world around the player.
[[nodiscard]] int32_t ShowInWorld(const WorldPicture& picture);

}  // namespace gvr::orbis
