// Memory the console's VR libraries need and the game does not know about.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "game_hooks.hpp"

namespace gvr::orbis {

// At load, before the game takes its own: sets aside a block at the far end of direct memory. If the game ever fails
// to get memory because of it, the block is given back and the game's request repeated.
void ReserveVrMemory();
[[nodiscard]] HookList MemoryHooks();

enum class VrMemory { None, PictureOnly, PictureAndTracking };

// Makes the memory usable, taking it from what the game left over when there is no reserve. Gives the most it can get.
[[nodiscard]] VrMemory OpenVrMemory(bool wantTracking);

// Pieces stay valid until ResetVrMemory. Null = not enough.
[[nodiscard]] void* TakeGarlic(size_t size, size_t align);  // for the GPU, slow to read
[[nodiscard]] void* TakeOnion(size_t size, size_t align);   // for both
void ResetVrMemory();

// The first kDisplayBytes of the garlic memory, never part of the pieces: the same address for as long as the game runs,
// because the video output keeps using it.
inline constexpr size_t kDisplayBytes = 20 * 1024 * 1024;
[[nodiscard]] void* DisplayMemory();

// Largest free block of direct memory, in MB, for messages.
[[nodiscard]] unsigned FreeDirectMegabytes();

}  // namespace gvr::orbis
