// Every value that depends on the game build or the console's libraries, with where it came from.
// This milestone reads and patches no game memory, so there are no game offsets here yet.
#pragma once

#include <stdint.h>

namespace gvr::config {

// GTA V title IDs from public PS4 patch listings. Every game version is accepted, because nothing here depends on
// game code. Any future game offset must be recorded per title ID and version.
inline constexpr const char* kTitleIds[] = {"CUSA00419" /* USA */, "CUSA00411" /* EU */, "CUSA00880"};

// OpenOrbis include/orbis/_types/sysmodule.h
inline constexpr uint16_t kSysmoduleHmd = 0x00D4;        // libSceHmd.sprx
inline constexpr uint16_t kSysmoduleVrTracker = 0x00ED;  // libSceVrTracker.sprx

// Our own timing choices, not measured.
inline constexpr uint32_t kBootGraceSeconds = 30;
inline constexpr int kProbeAttempts = 3;
inline constexpr uint32_t kProbeRetrySeconds = 20;

}  // namespace gvr::config
