// Every value that depends on the game build or the console's libraries, with where it came from.
// This milestone reads and patches no game memory, so there are no game offsets here yet.
#pragma once

#include <stdint.h>

namespace gvr::config {

// GTA V title IDs from public PS4 patch listings. Every game version is accepted, because nothing here depends on
// game code. Any future game offset must be recorded per title ID and version.
inline constexpr const char* kTitleIds[] = {"CUSA00419" /* USA */, "CUSA00411" /* EU */, "CUSA00880"};

// OpenOrbis include/orbis/_types/sysmodule.h
inline constexpr uint16_t kSysmoduleHmd = 0x00D4;  // libSceHmd.sprx

// Our own timing choices, not measured.
inline constexpr uint32_t kAliveSeconds = 5;        // first sign of life from the probe thread
inline constexpr uint32_t kBootGraceSeconds = 15;   // further wait before the first library call
inline constexpr int kUserAttempts = 5;
inline constexpr uint32_t kUserRetrySeconds = 5;
inline constexpr uint64_t kStuckAfterUs = 25'000'000;  // longer than any deliberate wait in one step

// Lower number = runs first; 700 is the default a plugin thread gets. Ours sleep nearly all the time, so running
// ahead of the game costs it nothing, while default-priority threads can be starved by a game that never yields.
inline constexpr int kThreadPriority = 400;
inline constexpr uint64_t kThreadCores = 0x3F;  // cores 0 to 5
inline constexpr int kProbeAttempts = 3;
inline constexpr uint32_t kProbeRetrySeconds = 20;

}  // namespace gvr::config
