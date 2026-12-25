#include "game_hooks.hpp"

#include <stdio.h>
#include <string.h>

#include "game_pad.hpp"
#include "game_video.hpp"
#include "io.hpp"
#include "kernel.hpp"
#include "near_hook.hpp"
#include "system_libs.hpp"
#include "vr_memory.hpp"

namespace gvr::orbis {

namespace {

// Null until system functions are redirected: with the import table alone, every caller is the game.
const uint8_t* g_codeStart = nullptr;
const uint8_t* g_codeEnd = nullptr;

void RedirectFunctions(const Module& game, GameHook* const* hooks, size_t count) {
    Logf("hooks: the drawing calls are not in the game's import table, redirecting the functions themselves");
    g_codeStart = game.segments[0].address;
    g_codeEnd = g_codeStart + game.segments[0].size;
    for (size_t i = 0; i < count; ++i) {
        GameHook& hook = *hooks[i];
        if (hook.slots != 0) continue;
        NearHook near;
        if (InstallNearHook(*hook.original, hook.replacement, near, hook.original)) {
            hook.slots = 1;
            Logf("  redirected %s", hook.name);
        } else {
            Logf("  %s cannot be redirected: %s", hook.name, near.problem);
        }
    }
}

}  // namespace

bool CalledByGame(const void* returnAddress) {
    const auto* const at = static_cast<const uint8_t*>(returnAddress);
    return g_codeStart == nullptr || (at >= g_codeStart && at < g_codeEnd);
}

void InstallGameHooks() {
    Module game;
    if (!FindGameModule(game)) {
        Logf("hooks: the game's program was not found");
        return;
    }
    Logf("hooks: %s, %u segments", game.name, static_cast<unsigned>(game.segmentCount));
    for (uint32_t i = 0; i < game.segmentCount; ++i) {
        Logf("  segment %u: %p + 0x%x, protection %d", static_cast<unsigned>(i),
             static_cast<void*>(game.segments[i].address), static_cast<unsigned>(game.segments[i].size),
             static_cast<int>(game.segments[i].protection));
    }

    constexpr size_t kMost = 40;
    PointerSwap swaps[kMost];
    GameHook* sources[kMost];
    size_t count = 0;
    const HookList lists[] = {VideoHooks(), PadHooks(), MemoryHooks()};
    for (const HookList& list : lists) {
        for (size_t i = 0; i < list.count && count < kMost; ++i) {
            GameHook& hook = list.hooks[i];
            Module library;
            void* address = nullptr;
            const bool kernel = hook.library[3] == 'k';  // libkernel
            if (kernel) {
                Resolve(KernelModule(), hook.name, address);
            } else if (FindModule(hook.library, library)) {
                Resolve(library.handle, hook.name, address);
            }
            *hook.original = address;
            if (address == nullptr) continue;
            swaps[count] = {hook.name, address, hook.replacement, 0};
            sources[count++] = &hook;
        }
    }
    const int replaced = SwapPointers(game, swaps, count);
    for (size_t i = 0; i < count; ++i) {
        sources[i]->slots = swaps[i].slots;
        if (swaps[i].slots != 0) Logf("  hooked %s (%d)", swaps[i].name, swaps[i].slots);
    }
    Logf("hooks: %d pointers replaced", replaced);
    if (!VideoHooksFound() && game.segmentCount > 0) RedirectFunctions(game, sources, count);
}

void ScanGameCalls(char* summary, size_t size) {
    snprintf(summary, size, "game not found");
    Module game;
    if (!FindGameModule(game)) return;
    PointerSwap swaps[40];
    size_t count = 0;
    const HookList lists[] = {VideoHooks(), PadHooks(), MemoryHooks()};
    for (const HookList& list : lists) {
        for (size_t i = 0; i < list.count && count < 40; ++i) {
            const GameHook& hook = list.hooks[i];
            Module library;
            void* address = nullptr;
            if (hook.library[3] == 'k') Resolve(KernelModule(), hook.name, address);
            else if (FindModule(hook.library, library)) Resolve(library.handle, hook.name, address);
            if (address != nullptr) swaps[count++] = {hook.name, address, nullptr, 0};
        }
    }
    (void)SwapPointers(game, swaps, count, 8 * 1024 * 1024);
    const auto found = [&](const char* name) {
        for (size_t i = 0; i < count; ++i) {
            if (strcmp(swaps[i].name, name) == 0) return swaps[i].slots;
        }
        return -1;
    };
    for (size_t i = 0; i < count; ++i) Logf("scan: %s %d", swaps[i].name, swaps[i].slots);
    snprintf(summary, size, "reg %d flip %d/%d/%d/%d wait %d", found("sceVideoOutRegisterBuffers"),
             found("sceGnmSubmitAndFlipCommandBuffers"), found("sceGnmSubmitAndFlipCommandBuffersForWorkload"),
             found("sceGnmRequestFlipAndSubmitDone"), found("sceVideoOutSubmitFlip"), found("sceKernelWaitEqueue"));
}

}  // namespace gvr::orbis
