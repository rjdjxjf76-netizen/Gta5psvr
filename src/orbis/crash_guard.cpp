#include "crash_guard.hpp"

#include <orbis/libkernel.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel.hpp"

namespace gvr::orbis {

namespace {

constexpr const char* kPaths[] = {"/data/GoldHEN/gta5psvr.last", "/data/gta5psvr.last"};
constexpr int32_t kReadOnly = 0;
constexpr int32_t kReplace = 0x0001 /* write only */ | 0x0200 /* create */ | 0x0400 /* truncate */;

Lock g_lock;
Stage g_stage = Stage::None;
const char* g_step = "";

// Call with g_lock held.
void Save() {
    char text[96];
    snprintf(text, sizeof(text), "%c%s\n", static_cast<char>(g_stage), g_stage == Stage::None ? "" : g_step);
    size_t length = strlen(text);
    for (const char* path : kPaths) {
        const int32_t file = sceKernelOpen(path, kReplace, 0777);
        if (file < 0) continue;
        (void)sceKernelWrite(file, text, length);
        if (GetKernel().sync != nullptr) (void)GetKernel().sync(file);  // a crash must not lose it
        (void)sceKernelClose(file);
        return;
    }
}

}  // namespace

LastRun TakeLastRun() {
    LastRun last;
    if (GetKernel().read == nullptr) return last;
    Guard guard(g_lock);
    for (const char* path : kPaths) {
        const int32_t file = sceKernelOpen(path, kReadOnly, 0);
        if (file < 0) continue;
        char text[sizeof(last.step) + 1] = {};
        const int64_t size = GetKernel().read(file, text, sizeof(text) - 1);
        (void)sceKernelClose(file);
        if (size < 1) return last;
        for (char& c : text) {
            if (c == '\n') c = '\0';
        }
        constexpr Stage kStages[] = {Stage::Reserve, Stage::Tracking, Stage::Display, Stage::Scripts};
        for (const Stage stage : kStages) {
            if (text[0] == static_cast<char>(stage)) last.stage = stage;
        }
        memcpy(last.step, text + 1, sizeof(last.step) - 1);
        break;
    }
    if (last.stage != Stage::None) Save();
    return last;
}

void EnterStage(Stage stage) {
    Guard guard(g_lock);
    if (stage == g_stage) return;
    g_stage = stage;
    Save();
}

void NoteStep(const char* step) {
    Guard guard(g_lock);
    g_step = step;
    if (g_stage != Stage::None) Save();
}

}  // namespace gvr::orbis
