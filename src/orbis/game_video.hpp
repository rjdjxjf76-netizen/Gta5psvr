// The game's side of the screen: what it draws into, when it flips, and a stand-in for the TV while the headset
// compositor owns the video output.
#pragma once

#include <stdint.h>

#include "flip_queue.hpp"
#include "game_hooks.hpp"
#include "gpu.hpp"

namespace gvr::orbis {

struct GameBuffer {
    const void* address = nullptr;  // null = free slot
    gpu::BufferAttribute attribute = {};
    gpu::Texture texture = {};
    bool usable = false;  // `texture` describes it
    int32_t group = -1;
};

[[nodiscard]] HookList VideoHooks();

// The calls every picture depends on were found in the game.
[[nodiscard]] bool VideoHooksFound();

struct VideoState {
    int32_t handle = 0;       // 0 = the game has not opened its screen
    uint64_t flips = 0;
    uint64_t lastFlipUs = 0;
    int buffers = 0;
    uint32_t format = 0;
};
[[nodiscard]] VideoState ReadVideoState();
[[nodiscard]] bool GetGameBuffer(int32_t index, GameBuffer& out);

// The first of two neighbouring buffer slots the game does not use, or -1.
[[nodiscard]] int32_t FindTwoFreeSlots();
// A GPU compute queue the game does not use, `pipe`/`queue` first.
void PickComputeQueue(uint32_t& pipe, uint32_t& queue);

// From here on the game's flips go to a queue instead of the TV. `gpuMemory` is 4 KB that CPU and GPU can access.
// Returns 0, or an error code; then nothing has changed.
[[nodiscard]] int32_t TakeFlips(void* gpuMemory);
void GiveFlipsBack();

// The oldest flip whose picture the GPU has finished. false = none.
[[nodiscard]] bool NextFlip(GameFlip& out);
// When the game may be told that this flip happened.
[[nodiscard]] uint64_t FlipDueUs();
void CompleteFlip();

// Told by the script side, so that a picture can be matched with the tick that drew it.
void NoteScriptTick(uint32_t tick);

// For the log. Takes no lock, so it works while another thread is stuck.
void DescribeFlips(char* out, size_t size);

inline constexpr size_t kFlipGpuMemory = 4096;

}  // namespace gvr::orbis
