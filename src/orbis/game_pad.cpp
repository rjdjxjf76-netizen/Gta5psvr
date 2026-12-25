#include "game_pad.hpp"

#include <orbis/libkernel.h>
#include <stddef.h>

namespace gvr::orbis {

namespace {

// ScePadData, 120 bytes: OpenOrbis include/orbis/_types/pad.h and GoldHEN's gamepad_helper agree on it.
struct PadData {
    uint32_t buttons;
    uint8_t leftX, leftY;
    uint8_t rightX, rightY;
    uint8_t l2, r2;
    uint8_t unused0[66];
    uint8_t connected;
    uint8_t unused1[43];
};
static_assert(sizeof(PadData) == 120);
static_assert(offsetof(PadData, connected) == 76);

constexpr uint32_t kDown = 0x40, kLeft = 0x80, kL2 = 0x100, kL1 = 0x400, kTouchPad = 0x100000;
constexpr uint64_t kLongPressUs = 1'000'000;
constexpr float kDeadZone = 0.22f;

int g_role = 0;
uint8_t g_stickX = 128, g_stickY = 128;
int32_t g_turn = 0;  // thousandths
int g_aim = 0;
uint32_t g_recenter = 0;
uint64_t g_pressedUs = 0;
bool g_pressTaken = false;

int32_t (*g_readState)(int32_t handle, PadData* data) = nullptr;
int32_t (*g_read)(int32_t handle, PadData* data, int32_t count) = nullptr;

void WatchTouchPad(const PadData& data) {
    if ((data.buttons & kTouchPad) == 0) {
        g_pressedUs = 0;
        g_pressTaken = false;
        return;
    }
    const uint64_t now = sceKernelGetProcessTime();
    if (g_pressedUs == 0) g_pressedUs = now;
    if (!g_pressTaken && now - g_pressedUs >= kLongPressUs) {
        g_pressTaken = true;
        __atomic_add_fetch(&g_recenter, 1, __ATOMIC_ACQ_REL);
    }
}

void Filter(PadData& data) {
    const auto role = static_cast<PadRole>(__atomic_load_n(&g_role, __ATOMIC_ACQUIRE));
    if (role == PadRole::Untouched || data.connected == 0) return;
    WatchTouchPad(data);
    if (role != PadRole::HeadLook) return;

    // Weapon wheel, radio wheel and character wheel are chosen with the right stick.
    const bool wheel = (data.buttons & (kL1 | kLeft | kDown)) != 0;
    float turn = (static_cast<float>(data.rightX) - 128.0f) / 127.0f;
    if (wheel || (turn > -kDeadZone && turn < kDeadZone)) turn = 0;
    __atomic_store_n(&g_turn, static_cast<int32_t>(turn * 1000), __ATOMIC_RELAXED);
    __atomic_store_n(&g_aim, (data.buttons & kL2) != 0 ? 1 : 0, __ATOMIC_RELAXED);
    data.buttons &= ~kTouchPad;
    if (wheel) return;
    data.rightX = __atomic_load_n(&g_stickX, __ATOMIC_RELAXED);
    data.rightY = __atomic_load_n(&g_stickY, __ATOMIC_RELAXED);
}

int32_t ReadState(int32_t handle, PadData* data) {
    GVR_GAME_ONLY(g_readState(handle, data));
    const int32_t result = g_readState(handle, data);
    if (result == 0 && data != nullptr) Filter(*data);
    return result;
}

int32_t Read(int32_t handle, PadData* data, int32_t count) {
    GVR_GAME_ONLY(g_read(handle, data, count));
    const int32_t result = g_read(handle, data, count);
    if (data != nullptr) {
        for (int32_t i = 0; i < result && i < count; ++i) Filter(data[i]);
    }
    return result;
}

uint8_t ToByte(float value) {
    const float byte = 128.0f + value * 127.0f;
    return static_cast<uint8_t>(byte < 0 ? 0 : byte > 255 ? 255 : byte);
}

}  // namespace

HookList PadHooks() {
    static GameHook hooks[] = {
        MakeHook("libScePad", "scePadReadState", ReadState, g_readState),
        MakeHook("libScePad", "scePadRead", Read, g_read),
    };
    return {hooks, sizeof(hooks) / sizeof(hooks[0])};
}

void SetPadRole(PadRole role, float stickX, float stickY) {
    __atomic_store_n(&g_stickX, ToByte(stickX), __ATOMIC_RELAXED);
    __atomic_store_n(&g_stickY, ToByte(stickY), __ATOMIC_RELAXED);
    __atomic_store_n(&g_role, static_cast<int>(role), __ATOMIC_RELEASE);
}

float TurnStick() { return static_cast<float>(__atomic_load_n(&g_turn, __ATOMIC_RELAXED)) / 1000.0f; }
bool AimHeld() { return __atomic_load_n(&g_aim, __ATOMIC_RELAXED) != 0; }
uint32_t RecenterPresses() { return __atomic_load_n(&g_recenter, __ATOMIC_ACQUIRE); }

}  // namespace gvr::orbis
