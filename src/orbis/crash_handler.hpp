// Writes down where the game crashed: signal, address, registers and the way there. Then the crash takes its course.
#pragma once

namespace gvr::orbis {

void InstallCrashHandler();

}  // namespace gvr::orbis
