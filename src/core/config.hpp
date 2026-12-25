// Every value that depends on the game build or the console's libraries, with where it came from.
// This build reads and patches no game memory, so there are no game offsets here yet.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gvr::config {

// GTA V title IDs from public PS4 patch listings. Every game version is accepted, because nothing here depends on
// game code. Any future game offset must be recorded per title ID and version.
inline constexpr const char* kTitleIds[] = {"CUSA00419" /* USA */, "CUSA00411" /* EU */, "CUSA00880"};

// System library ids for sceSysmoduleLoadModule (0x8xxxxxxx: sceSysmoduleLoadModuleInternal), from OpenOrbis
// include/orbis/_types/sysmodule.h. 0 = always loaded, opened by path only.
inline constexpr uint32_t kSysmoduleNone = 0;
inline constexpr uint32_t kSysmoduleHmd = 0x00D4;                  // libSceHmd
inline constexpr uint32_t kSysmoduleHmdSetupDialog = 0x00EB;       // libSceHmdSetupDialog
inline constexpr uint32_t kSysmoduleMessageDialog = 0x00A4;        // libSceMsgDialog
inline constexpr uint32_t kSysmoduleCommonDialog = 0x80000018u;    // libSceCommonDialog
inline constexpr uint32_t kSysmoduleInternalFlag = 0x80000000u;

// Everything below is our own choice of timing, not measured on a console.

inline constexpr uint32_t kAliveSeconds = 5;      // first sign of life after the plugin loads
inline constexpr uint32_t kBootGraceSeconds = 5;  // further wait before the first library call
inline constexpr int kUserAttempts = 5;
inline constexpr uint32_t kUserRetrySeconds = 5;

// Connect screen
inline constexpr uint32_t kFrameUs = 16'000;                 // dialogs want their status read about once per frame
inline constexpr uint32_t kHeadsetPollUs = 500'000;
inline constexpr uint64_t kPowerOnGraceUs = 1'500'000;       // "not ready" for this long means off, not starting up
inline constexpr uint64_t kOtherDialogWaitUs = 20'000'000;   // for a dialog of the game's to go away
inline constexpr uint64_t kBusyLimitUs = 600'000'000;        // keep trying while the system says "busy"
inline constexpr int kOpenAttempts = 4;                      // for any other error
inline constexpr uint32_t kOpenRetryUs = 2'000'000;
inline constexpr uint64_t kNeverStartedUs = 10'000'000;      // opened without error but never running
inline constexpr uint64_t kNotVisibleUs = 25'000'000;        // running, but the system says nothing covers the game
inline constexpr uint64_t kUnsureVisibleUs = 40'000'000;     // running, and the system cannot be asked
inline constexpr uint64_t kTooQuickUs = 700'000;             // "cancelled" faster than a player can press Circle
inline constexpr uint64_t kReadyWaitUs = 5'000'000;
inline constexpr uint64_t kCloseWaitUs = 3'000'000;
inline constexpr size_t kMinFlexibleMemory = 1024 * 1024;    // below this a system dialog may take the game down

// After the headset is found
inline constexpr int kOpenHeadsetAttempts = 5;  // opening right after "ready" can still fail for a moment
inline constexpr uint32_t kOpenHeadsetRetrySeconds = 1;

// If no screen can be shown: a popup, then both screens are tried again
inline constexpr int kScreenRounds = 10;
inline constexpr uint32_t kSecondsBetweenRounds = 30;

inline constexpr uint64_t kStuckAfterUs = 25'000'000;  // longer than any deliberate wait in one step

// Lower number = runs first; 700 is the default a plugin thread gets. Ours sleep nearly all the time, so running
// ahead of the game costs it nothing, while default-priority threads can be starved by a game that never yields.
inline constexpr int kThreadPriority = 400;
inline constexpr uint64_t kThreadCores = 0x3F;  // cores 0 to 5

}  // namespace gvr::config
