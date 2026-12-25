// Remembers in a small file which risky thing the plugin was doing. If the game goes down in the middle of it, the
// next start reads the file, says so on screen, and leaves that part out once.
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

// What the previous run was doing when it ended, and forgets it.
[[nodiscard]] LastRun TakeLastRun();

void EnterStage(Stage stage);  // None = nothing risky any more
void NoteStep(const char* step);

}  // namespace gvr::orbis
