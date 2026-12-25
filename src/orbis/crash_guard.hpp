// Remembers in a small file which risky thing the plugin was doing. If the game goes down in the middle of it, every
// later start stays in safe mode and says so on screen, until the file is deleted.
#pragma once

namespace gvr::orbis {

enum class Stage : char {
    None = '-',
    Reserve = 'M',   // memory set aside before the game started
    Tracking = 'T',
    Display = 'D',
    Scripts = 'S',
};

struct LastRun {
    Stage stage = Stage::None;
    char step[80] = {};
};

// What the previous run was doing when it ended. The file stays as it is.
[[nodiscard]] LastRun ReadLastRun();

// VR is only tried when the file gta5psvr.vr exists next to the log.
[[nodiscard]] bool VrSwitchedOn();

// The last run in the log that started VR work and never finished: its last step and its last line.
struct LogTail {
    bool found = false;
    char step[96] = {};
    char line[128] = {};
    char crash[128] = {};  // what the crash handler wrote
    static constexpr int kLines = 8;
    char lines[kLines][60] = {};  // the last ones, oldest first from `next`
    int next = 0;
};
[[nodiscard]] LogTail ReadLogTail();

void EnterStage(Stage stage);  // None = nothing risky any more
void NoteStep(const char* step);

}  // namespace gvr::orbis
