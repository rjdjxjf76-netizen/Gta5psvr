// Turns the player's head into GTA V's camera, once per script tick, and remembers for every tick which way the
// camera really pointed. The headset compositor needs exactly that to keep the world still while the head moves, so a
// camera that lags or refuses to follow costs picture area, never stability.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "rotation.hpp"

namespace gvr {

struct HeadPose {
    bool valid = false;
    uint64_t timeUs = 0;  // the tracker's own clock
    Quat rotation;
};

struct ScriptView {
    bool playing = false;  // the player is in control and looks through the player camera
    bool inVehicle = false;
    bool aiming = false;
    Angles camera;         // the camera of the previous frame, in the world
    float fieldOfView = 0; // vertical, degrees
    float pedHeading = 0;
    Angles vehicle;
    HeadPose head;
    float turn = 0;        // right stick, -1..1, right is positive
    bool recenter = false;
    float seconds = 0;     // since the last tick
};

struct Steering {
    uint32_t tick = 0;
    bool look = false;           // steer the camera now
    float relativeHeading = 0;   // to the player, or to the vehicle
    float relativePitch = 0;
    float stickX = 0;            // right stick to feed to the game, -1..1, right and down are positive
    float stickY = 0;
};

struct FrameCamera {
    bool look = false;      // false = show the picture as a fixed screen
    bool measured = false;  // false = the camera was asked for, but not read back
    Quat rotation;          // in tracker space
    uint64_t headTimeUs = 0;
    float tangent = 0;      // of half the vertical field of view
};

class HeadLook {
public:
    Steering Tick(const ScriptView& view);

    [[nodiscard]] uint32_t newest() const { return tick_; }
    [[nodiscard]] bool Find(uint32_t tick, FrameCamera& out) const;
    [[nodiscard]] bool usesStick() const { return needsStick_[0] || needsStick_[1] || needsStick_[2]; }

private:
    struct Frame {
        uint32_t tick = 0;
        FrameCamera camera;
        Quat body;    // the direction the player's chair faces in the game world
        Angles head;
    };
    static constexpr size_t kFrames = 16;

    void Learn(const Angles& miss, int state);

    Frame frames_[kFrames] = {};
    uint32_t tick_ = 0;
    bool looking_ = false;
    bool inVehicle_ = false;
    bool centred_ = false;
    float centre_ = 0;  // head yaw that means "straight ahead" when seated
    float base_ = 0;    // on foot: game heading that corresponds to head yaw 0
    float seat_ = 0;    // in a vehicle: added to the head yaw
    float tangent_ = 0;

    // Per situation (on foot, aiming, in a vehicle): does the game ignore the camera functions, so that the camera
    // has to be turned through the right stick instead?
    int misses_[3] = {};
    bool needsStick_[3] = {};
    bool stickInverted_ = false;
    int inversionScore_ = 0;
    float lastStickY_ = 0;  // the direction asked for, before any inversion
    float lastPitch_ = 0;
};

}  // namespace gvr
