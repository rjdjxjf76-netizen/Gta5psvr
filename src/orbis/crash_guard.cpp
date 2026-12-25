#include "crash_guard.hpp"

#include <orbis/libkernel.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel.hpp"

namespace gvr::orbis {

namespace {

constexpr const char* kPaths[] = {"/data/GoldHEN/gta5psvr.last", "/data/gta5psvr.last"};
constexpr const char* kSwitches[] = {"/data/GoldHEN/gta5psvr.vr", "/data/gta5psvr.vr"};
constexpr const char* kLogs[] = {"/data/GoldHEN/gta5psvr.log", "/data/gta5psvr.log"};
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

// Follows the log line by line.
struct LogReader {
    LogTail best, current;
    bool risky = false, finished = false;

    void EndRun() {
        if (risky && !finished) {
            best = current;
            best.found = true;
        }
        current = LogTail{};
        risky = finished = false;
    }
    void Line(const char* text) {
        if (text[0] == '[') {  // time stamp
            size_t end = 0;
            while (text[end] != '\0' && text[end] != ']') ++end;
            if (text[end] == ']' && text[end + 1] == ' ') text += end + 2;
        }
        if (strncmp(text, "==== ", 5) == 0) {
            EndRun();
            return;
        }
        if (text[0] == '\0') return;
        if (strncmp(text, "hooks:", 6) == 0) risky = true;
        if (strcmp(text, "finished") == 0) finished = true;
        if (strncmp(text, "step: ", 6) == 0) snprintf(current.step, sizeof(current.step), "%s", text + 6);
        if (strncmp(text, "CRASH signal", 12) == 0) snprintf(current.crash, sizeof(current.crash), "%s", text);
        snprintf(current.line, sizeof(current.line), "%s", text);
        snprintf(current.lines[current.next], sizeof(current.lines[0]), "%s", text);
        current.next = (current.next + 1) % LogTail::kLines;
    }
};

}  // namespace

bool VrSwitchedOn() {
    for (const char* path : kSwitches) {
        const int32_t file = sceKernelOpen(path, kReadOnly, 0);
        if (file < 0) continue;
        (void)sceKernelClose(file);
        return true;
    }
    return false;
}

LogTail ReadLogTail() {
    if (GetKernel().read == nullptr) return {};
    for (const char* path : kLogs) {
        const int32_t file = sceKernelOpen(path, kReadOnly, 0);
        if (file < 0) continue;
        static LogReader reader;
        static char chunk[4096];
        static char line[512];
        reader = LogReader{};
        size_t length = 0;
        for (int64_t size; (size = GetKernel().read(file, chunk, sizeof(chunk))) > 0;) {
            for (int64_t i = 0; i < size; ++i) {
                if (chunk[i] != '\n') {
                    if (length + 1 < sizeof(line)) line[length++] = chunk[i];
                    continue;
                }
                line[length] = '\0';
                length = 0;
                reader.Line(line);
            }
        }
        (void)sceKernelClose(file);
        reader.EndRun();
        return reader.best;
    }
    return {};
}

LastRun ReadLastRun() {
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
