// The calls the game makes into the system that the plugin wants to see. Normally the game's own import table is
// changed: no code is patched, and the same method fits every game version. If the calls are not in there, the start of
// the system functions themselves is redirected, the way GoldHEN's own plugins do it.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gvr::orbis {

struct GameHook {
    const char* library;  // module name prefix
    const char* name;
    void* replacement;
    void** original;
    int slots = 0;
};

struct HookList {
    GameHook* hooks;
    size_t count;
};

template <class Fn>
[[nodiscard]] GameHook MakeHook(const char* library, const char* name, Fn* replacement, Fn*& original) {
    return {library, name, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&original), 0};
}

// At load, before the game runs. Logs what was found.
void InstallGameHooks();

// Changes nothing: counts how often the game's program holds the address of each call, for the crash report.
void ScanGameCalls(char* summary, size_t size);

// Redirected system functions are also called by other system libraries, and those must get the real thing. Every
// replacement starts with GVR_GAME_ONLY(the original call).
[[nodiscard]] bool CalledByGame(const void* returnAddress);
#define GVR_GAME_ONLY(original) \
    if (!::gvr::orbis::CalledByGame(__builtin_return_address(0))) return original

}  // namespace gvr::orbis
