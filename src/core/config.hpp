// Every value that depends on the game build or the console's libraries, with where it came from.
// This milestone reads and patches no game memory, so there are no game offsets here yet.
#pragma once

#include <stdint.h>

namespace gvr::config {

// Target build, as stated by the project owner: USA disc ID, game version 1.00.
// CUSA00419 is the USA title ID in public PS4 listings.
inline constexpr const char* kTitleId = "CUSA00419";
inline constexpr const char* kGameVersion = "01.00";

// OpenOrbis include/orbis/_types/sysmodule.h
inline constexpr uint16_t kSysmoduleHmd = 0x00D4;        // libSceHmd.sprx
inline constexpr uint16_t kSysmoduleVrTracker = 0x00ED;  // libSceVrTracker.sprx

// Our own timing choices, not measured.
inline constexpr uint32_t kBootGraceSeconds = 30;
inline constexpr int kProbeAttempts = 3;
inline constexpr uint32_t kProbeRetrySeconds = 20;

}  // namespace gvr::config
