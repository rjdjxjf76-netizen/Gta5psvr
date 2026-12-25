#include "head_look.hpp"

namespace gvr {

namespace {

constexpr float kTurnSpeed = 130.0f;       // degrees per second at full deflection
constexpr float kSmallestView = 36.0f;     // degrees: a zoomed-in scope is shown at least this tall
constexpr float kPitchLimit = 85.0f;

constexpr float kMissDegrees = 3.0f;
constexpr int kMissTicks = 10;

// Right stick deflection that turns the camera by about `error` degrees over the next few frames. Uncalibrated.
float Drive(float error) {
    constexpr float kQuiet = 0.7f, kStart = 0.25f, kFull = 15.0f;
    const float size = error < 0 ? -error : error;
    if (size < kQuiet) return 0;
    const float amount = kStart + (1 - kStart) * Clamp(size / kFull, 0, 1);
    return error < 0 ? -amount : amount;
}

float Size(float value) { return value < 0 ? -value : value; }

}  // namespace

void HeadLook::Learn(const Angles& miss, int state) {
    const bool missed = Size(miss.yaw) > kMissDegrees || Size(miss.pitch) > kMissDegrees;
    int& count = misses_[state];
    if (missed) ++count;
    else if (count > 0) --count;
    if (count >= kMissTicks) needsStick_[state] = true;
}

Steering HeadLook::Tick(const ScriptView& view) {
    Frame& last = frames_[tick_ % kFrames];
    const bool lastLooked = looking_ && last.tick == tick_ && last.camera.look;
    if (lastLooked && view.playing) {
        last.camera.rotation = Multiply(Inverse(last.body), FromAngles(view.camera));
        last.camera.measured = true;
        if (view.fieldOfView > 1 && view.fieldOfView < 170) {
            const float degrees = view.fieldOfView < kSmallestView ? kSmallestView : view.fieldOfView;
            tangent_ = Tangent(degrees / 2);
        }
        last.camera.tangent = tangent_;
    }

    Steering out;
    if (++tick_ == 0) tick_ = 16;  // 0 means "no tick"
    out.tick = tick_;
    Frame& frame = frames_[tick_ % kFrames];
    frame = Frame{};
    frame.tick = tick_;

    if (!view.playing || !view.head.valid || !IsRotation(view.head.rotation)) {
        looking_ = false;
        lastStickY_ = 0;
        return out;
    }

    const Angles head = ToAngles(view.head.rotation);
    if (!centred_ || view.recenter) {
        centred_ = true;
        centre_ = head.yaw;
        seat_ = -centre_;
    }
    if (!looking_ || view.inVehicle != inVehicle_) {
        // The view the player has now stays where they are looking.
        base_ = view.camera.yaw - head.yaw;
        seat_ = -centre_;
        inVehicle_ = view.inVehicle;
    }
    const float turned = -view.turn * kTurnSpeed * Clamp(view.seconds, 0, 0.1f);
    (view.inVehicle ? seat_ : base_) = Wrap((view.inVehicle ? seat_ : base_) + turned);

    frame.head = head;
    frame.body = view.inVehicle ? Multiply(FromAngles(view.vehicle), FromAngles({seat_, 0, 0}))
                                : FromAngles({base_, 0, 0});
    frame.camera.look = true;
    frame.camera.rotation = view.head.rotation;  // until it is read back at the next tick
    frame.camera.headTimeUs = view.head.timeUs;
    frame.camera.tangent = tangent_;

    out.look = true;
    out.relativePitch = Clamp(head.pitch, -kPitchLimit, kPitchLimit);
    out.relativeHeading = view.inVehicle ? Wrap(seat_ + head.yaw) : Wrap(base_ + head.yaw - view.pedHeading);

    if (lastLooked && last.camera.measured) {
        const int state = view.inVehicle ? 2 : view.aiming ? 1 : 0;
        const Angles was = ToAngles(last.camera.rotation);
        Learn({Wrap(last.head.yaw - was.yaw), last.head.pitch - was.pitch, 0}, state);

        // "Invert look" in the game's settings would turn the correction into its opposite.
        const float moved = was.pitch - lastPitch_;
        if (Size(lastStickY_) > 0.3f && Size(moved) > 0.3f) {
            const bool wrongWay = (lastStickY_ > 0) == (moved > 0);  // asked for down, went up, or the reverse
            inversionScore_ += wrongWay ? 1 : inversionScore_ > 0 ? -1 : 0;
            if (inversionScore_ >= 10) {
                stickInverted_ = !stickInverted_;
                inversionScore_ = 0;
            }
        }
        lastPitch_ = was.pitch;

        if (needsStick_[state]) {
            out.stickX = -Drive(Wrap(head.yaw - was.yaw));
            const float down = -Drive(head.pitch - was.pitch);
            out.stickY = stickInverted_ ? -down : down;
            lastStickY_ = down;
        } else {
            lastStickY_ = 0;
        }
    }
    looking_ = true;
    return out;
}

bool HeadLook::Find(uint32_t tick, FrameCamera& out) const {
    const Frame& frame = frames_[tick % kFrames];
    if (tick == 0 || frame.tick != tick) return false;
    out = frame.camera;
    return true;
}

}  // namespace gvr
