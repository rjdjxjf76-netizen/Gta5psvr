// Redirects one function of the game by overwriting its first 5 bytes with a jump to a small page allocated nearby.
// Taken from the hitman3 plugin (src/orbis/prologue_plan.cpp, code_hook.cpp).
#pragma once

#include <stdint.h>

namespace gvr::orbis {

struct NearHook {
    uint8_t* function = nullptr;
    uint8_t original[8] = {};  // what to write back to undo it
    void* callOriginal = nullptr;
    const char* problem = "";
};

// On success `hook` runs instead of `function`, and out.callOriginal runs the original. `original` (may be null) gets
// the same address, before the first call can arrive.
[[nodiscard]] bool InstallNearHook(void* function, void* hook, NearHook& out, void** original = nullptr);

}  // namespace gvr::orbis
