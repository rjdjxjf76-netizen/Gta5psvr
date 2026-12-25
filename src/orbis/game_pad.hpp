// The controller as the game reads it. While the player looks around with their head, the right stick turns the body
// instead of the camera, and the touch pad button belongs to the plugin (hold it to recentre).
#pragma once

#include <stdint.h>

#include "game_hooks.hpp"

namespace gvr::orbis {

enum class PadRole {
    Untouched,
    WatchTouchPad,  // the game gets everything; a long press on the touch pad still recentres
    HeadLook,
};

[[nodiscard]] HookList PadHooks();

// The stick is what the game gets instead of the player's own in HeadLook, -1..1.
void SetPadRole(PadRole role, float stickX, float stickY);

// The player's own right stick, left-right, -1..1; 0 while it is choosing something on one of the game's wheels.
[[nodiscard]] float TurnStick();
[[nodiscard]] bool AimHeld();
// Counts the long presses on the touch pad.
[[nodiscard]] uint32_t RecenterPresses();

}  // namespace gvr::orbis
