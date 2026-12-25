// The console side of the connect screen: loads Sony's headset and dialog libraries and hands their functions to the
// plain logic in src/core.
#pragma once

#include <stdint.h>

#include "connect_screen.hpp"
#include "probe.hpp"

namespace gvr::orbis {

// Loads and initializes libSceHmd. false = the headset's state cannot be read; the connect screens still work.
bool StartHeadsetLibrary();
void StopHeadsetLibrary();

[[nodiscard]] const hmd::Api& HeadsetApi();
[[nodiscard]] int32_t HeadsetModule();
[[nodiscard]] Headset ReadHeadset();
[[nodiscard]] int32_t ReadHeadsetCode();

// Loads the dialog libraries. Without enough free memory the dialog tables stay empty, because a system dialog that
// runs out of it can take the game down.
void StartDialogLibraries();
[[nodiscard]] const ConnectHost& Host();

// The signed-in user who started the game, or < 0.
[[nodiscard]] int32_t InitialUser();

// Firmware, the game's SDK and free memory, for the log.
void LogSystem();

}  // namespace gvr::orbis
