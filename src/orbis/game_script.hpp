// GTA V's script functions ("natives"), used to steer the player camera with the head. Only for game versions whose
// function table is known: config.hpp has the address, and everything found there is checked before it is used.
#pragma once

#include <stdint.h>

#include "head_look.hpp"
#include "vr_display.hpp"

namespace gvr::orbis {

// Finds and checks the table, then hooks one function that the game's scripts call all the time. Does nothing more
// than return true when that has been done before. `failure.code` is kErrOtherVersion when the table is not there.
[[nodiscard]] bool StartScripts(Failure& failure);

// While active, the head steers the camera and every frame gets its mark.
void SetScriptsActive(bool active, uint32_t screenWidth, uint32_t screenHeight);

// The scripts ran within the last quarter of a second. They stop in the pause menu and on loading screens.
[[nodiscard]] bool ScriptsRunning();
[[nodiscard]] uint32_t NewestTick();
[[nodiscard]] bool FindFrameCamera(uint32_t tick, FrameCamera& out);
[[nodiscard]] bool CameraUsesStick();

}  // namespace gvr::orbis
