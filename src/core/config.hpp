// Every value that depends on the game build or the console's libraries, with where it came from.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gvr::config {

// GTA V title IDs from public PS4 patch listings. Every game version is accepted: only the head look depends on game
// code, and it checks what it finds before using it.
inline constexpr const char* kTitleIds[] = {"CUSA00419" /* USA */, "CUSA00411" /* EU */, "CUSA00880"};

// System library ids for sceSysmoduleLoadModule (0x8xxxxxxx: sceSysmoduleLoadModuleInternal), from OpenOrbis
// include/orbis/_types/sysmodule.h. 0 = always loaded, opened by path only.
inline constexpr uint32_t kSysmoduleNone = 0;
inline constexpr uint32_t kSysmoduleHmd = 0x00D4;                  // libSceHmd
inline constexpr uint32_t kSysmoduleHmdSetupDialog = 0x00EB;       // libSceHmdSetupDialog
inline constexpr uint32_t kSysmoduleMessageDialog = 0x00A4;        // libSceMsgDialog
inline constexpr uint32_t kSysmoduleCommonDialog = 0x80000018u;    // libSceCommonDialog
inline constexpr uint32_t kSysmoduleVrTracker = 0x00ED;            // libSceVrTracker
inline constexpr uint32_t kSysmoduleCamera = 0x8000001Au;          // libSceCamera
inline constexpr uint32_t kSysmoduleInternalFlag = 0x80000000u;

// The only game address. Game version 1.00, CUSA00419 and CUSA00411: the script function table, 256 list heads.
// Relative to the start of the program (runtime address 0x3644A28 with the usual start 0x400000).
// From 2much4u/PS4-GTA-V-Native-Caller, branch for 1.00, gtaPayload/source/invoker.cpp.
inline constexpr uint64_t kNativeTable100 = 0x3244A28;

// The SDK version Sony's VR libraries are told GTA V was built with (sdk_version.hpp). From ALVR-PS4.
inline constexpr uint32_t kVrSdkVersion = 0x05508001;

// Our own error codes, next to dialog_abi.hpp's 0xE0000001..5
inline constexpr int32_t kErrNoHooks = static_cast<int32_t>(0xE0000101u);          // the game's calls were not found
inline constexpr int32_t kErrNoPicture = static_cast<int32_t>(0xE0000102u);        // the game does not flip
inline constexpr int32_t kErrNotEnoughMemory = static_cast<int32_t>(0xE0000103u);
inline constexpr int32_t kErrMissingFunction = static_cast<int32_t>(0xE0000104u);
inline constexpr int32_t kErrNoFreeSlot = static_cast<int32_t>(0xE0000105u);       // all display buffer slots in use
inline constexpr int32_t kErrNoThread = static_cast<int32_t>(0xE0000106u);
inline constexpr int32_t kErrNoCamera = static_cast<int32_t>(0xE0000107u);
inline constexpr int32_t kErrOtherVersion = static_cast<int32_t>(0xE0000108u);     // no 1.00 script table here
inline constexpr int32_t kErrNotYet = static_cast<int32_t>(0xE0000109u);           // the table is still empty
inline constexpr int32_t kErrNoHook = static_cast<int32_t>(0xE000010Au);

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

// Headset picture
inline constexpr uint32_t kGamePictureSeconds = 120;
inline constexpr uint64_t kFirstPictureUs = 10'000'000;
inline constexpr uint32_t kRefusedLimit = 90;                // pictures the compositor refused in a row
inline constexpr uint64_t kHeadsetGoneUs = 5'000'000;        // not ready for this long means switched off
inline constexpr uint64_t kCameraPatienceUs = 15'000'000;    // then the headset's own sensors have to do
inline constexpr uint64_t kScriptPatienceUs = 90'000'000;    // for the game to fill its script function table
inline constexpr uint64_t kSteadyUs = 5'000'000;             // of pictures before the camera steering starts
inline constexpr uint64_t kSummaryUs = 40'000'000;           // after the first picture
inline constexpr uint64_t kCalmUs = 10'000'000;              // the camera steering has not crashed anything

inline constexpr uint64_t kStuckAfterUs = 25'000'000;  // longer than any deliberate wait in one step

// Lower number = runs first; 700 is the default a plugin thread gets. Ours sleep nearly all the time, so running
// ahead of the game costs it nothing, while default-priority threads can be starved by a game that never yields.
inline constexpr int kThreadPriority = 400;
inline constexpr int kTrackerPriority = 350;
inline constexpr int kPresentPriority = 300;
inline constexpr uint64_t kThreadCores = 0x3F;  // cores 0 to 5

}  // namespace gvr::config
