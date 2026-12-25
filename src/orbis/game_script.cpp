#include "game_script.hpp"

#include <orbis/libkernel.h>
#include <string.h>

#include "config.hpp"
#include "frame_mark.hpp"
#include "game_pad.hpp"
#include "game_video.hpp"
#include "head_tracker.hpp"
#include "io.hpp"
#include "kernel.hpp"
#include "near_hook.hpp"

namespace gvr::orbis {

namespace {

// Layouts from 2much4u/PS4-GTA-V-Native-Caller (MIT), branch for game version 1.00: gtaPayload/include/invoker.h.
struct NativeBlock {
    NativeBlock* next;
    void* functions[7];
    uint64_t count;
    uint64_t hashes[7];
};
static_assert(sizeof(NativeBlock) == 0x80);

struct ScriptVector {
    float x, pad0, y, pad1, z, pad2;
};
struct alignas(16) NativeCall {
    uint64_t* result;
    uint32_t argumentCount;
    uint32_t pad0;
    uint64_t* arguments;
    uint32_t vectorCount;
    uint32_t pad1;
    ScriptVector* vectors[4];
    float vectorResults[4][4];
};
static_assert(sizeof(NativeCall) == 0x80);
using NativeFn = void (*)(NativeCall* call);

enum Native : int {
    kIsPlayerOnline,
    kGetFrameCount,
    kPlayerPedId,
    kIsPedInAnyVehicle,
    kGetVehiclePedIsIn,
    kGetEntityHeading,
    kGetEntityRotation,
    kIsPauseMenuActive,
    kIsCutscenePlaying,
    kIsPlayerSwitchInProgress,
    kIsGameplayCamRendering,
    kGetRenderedCamRot,
    kGetRenderedCamFov,
    kSetCamRelativeHeading,
    kSetCamRelativePitch,
    kGetPedCamViewMode,
    kSetPedCamViewMode,
    kGetVehicleCamViewMode,
    kSetVehicleCamViewMode,
    kDrawRect,
    kNativeCount
};

// Hashes of game version 1.00, from the same project's natives.h.
constexpr uint64_t kHashes[kNativeCount] = {
    0xF25D331DC2627BBC,  // IS_PLAYER_ONLINE
    0xFC8202EFC642E6F2,  // GET_FRAME_COUNT
    0xD80958FC74E988A6,  // PLAYER_PED_ID
    0x997ABD671D25CA0B,  // IS_PED_IN_ANY_VEHICLE
    0x9A9112A0FE9A4713,  // GET_VEHICLE_PED_IS_IN
    0xE83D4F9BA2A38914,  // GET_ENTITY_HEADING
    0xAFBD61CC738D9EB9,  // GET_ENTITY_ROTATION
    0xB0034A223497FFCB,  // IS_PAUSE_MENU_ACTIVE
    0xD3C2E180A40F031E,  // IS_CUTSCENE_PLAYING
    0xD9D2CFFF49FAB35F,  // IS_PLAYER_SWITCH_IN_PROGRESS
    0x39B5D1B10383F0C8,  // IS_GAMEPLAY_CAM_RENDERING
    0x5B4E4C817FCC2DFB,  // _GET_GAMEPLAY_CAM_ROT: the camera that is really on screen
    0x80EC114669DAEFF4,  // its field of view
    0xB4EC2312F4E5B1F1,  // SET_GAMEPLAY_CAM_RELATIVE_HEADING
    0x6D0858B8EDFD2B7D,  // SET_GAMEPLAY_CAM_RELATIVE_PITCH
    0x8D4D46230B2C353A,  // GET_FOLLOW_PED_CAM_VIEW_MODE
    0x5A4F9EDF1673F704,  // SET_FOLLOW_PED_CAM_VIEW_MODE
    0xA4FF579AC0E3AAAE,  // GET_FOLLOW_VEHICLE_CAM_VIEW_MODE
    0xAC253D7842768F48,  // SET_FOLLOW_VEHICLE_CAM_VIEW_MODE
    0x3A618A217E5154F0,  // DRAW_RECT
};
constexpr int32_t kFirstPerson = 4;
constexpr int32_t kRotationOrder = 2;
constexpr uint64_t kQuietUs = 250'000;

NativeFn g_natives[kNativeCount];
NearHook g_hook;
bool g_installed = false;

int g_active = 0;
uint32_t g_width = 1920, g_height = 1080;
uint64_t g_lastTickUs = 0;

Lock g_lookLock;
HeadLook g_look;

// Only touched by the game's script thread.
bool g_insideTick = false;
int32_t g_lastFrame = 0;
uint32_t g_recenterSeen = 0;
int32_t g_pedView = -1, g_vehicleView = -1;  // the player's own choice, put back when VR ends

class Call {
public:
    explicit Call(Native native) : native_(native) {
        memset(&call_, 0, sizeof(call_));
        memset(slots_, 0, sizeof(slots_));
        memset(result_, 0, sizeof(result_));
        call_.arguments = slots_;
        call_.result = result_;
    }
    Call& Int(int32_t value) { return Add(&value); }
    Call& Float(float value) { return Add(&value); }

    int32_t AsInt() { return Run<int32_t>(); }
    bool AsBool() { return Run<int32_t>() != 0; }
    float AsFloat() { return Run<float>(); }
    ScriptVector AsVector() { return Run<ScriptVector>(); }

private:
    Call& Add(const void* value) {
        memcpy(&slots_[call_.argumentCount++], value, 4);
        return *this;
    }
    template <class T>
    T Run() {
        g_natives[native_](&call_);
        T value;
        memcpy(&value, result_, sizeof(value));
        return value;
    }

    Native native_;
    NativeCall call_;
    uint64_t slots_[16];
    uint64_t result_[8];
};

Angles AnglesOf(const ScriptVector& rotation) { return {rotation.z, rotation.x, rotation.y}; }

void KeepFirstPerson(Native get, Native set, int32_t& own) {
    const int32_t mode = Call(get).AsInt();
    if (mode == kFirstPerson) return;
    if (own < 0) own = mode;
    (void)Call(set).Int(kFirstPerson).AsInt();
}

void RestoreViews() {
    if (g_pedView >= 0) (void)Call(kSetPedCamViewMode).Int(g_pedView).AsInt();
    if (g_vehicleView >= 0) (void)Call(kSetVehicleCamViewMode).Int(g_vehicleView).AsInt();
    g_pedView = g_vehicleView = -1;
}

void DrawMark(uint32_t tick) {
    MarkBlock blocks[kMarkBlocks];
    DescribeMark(tick, g_width, g_height, blocks);
    for (const MarkBlock& b : blocks) {
        (void)Call(kDrawRect).Float(b.x).Float(b.y).Float(b.width).Float(b.height)
            .Int(b.red).Int(b.green).Int(b.blue).Int(255).AsInt();
    }
}

void Tick() {
    const uint64_t now = sceKernelGetProcessTime();
    const uint64_t before = __atomic_exchange_n(&g_lastTickUs, now, __ATOMIC_ACQ_REL);

    ScriptView view;
    view.head = NewestHead();
    const int32_t ped = Call(kPlayerPedId).AsInt();
    const bool busy = Call(kIsPauseMenuActive).AsBool() || Call(kIsCutscenePlaying).AsBool() ||
                      Call(kIsPlayerSwitchInProgress).AsBool();
    view.inVehicle = ped != 0 && Call(kIsPedInAnyVehicle).Int(ped).Int(0).AsBool();
    // In a vehicle the first-person view is not the "gameplay" camera.
    view.playing = ped != 0 && !busy && (view.inVehicle || Call(kIsGameplayCamRendering).AsBool());
    view.camera = AnglesOf(Call(kGetRenderedCamRot).Int(kRotationOrder).AsVector());
    view.fieldOfView = Call(kGetRenderedCamFov).AsFloat();
    view.aiming = AimHeld();
    view.turn = TurnStick();
    const uint32_t presses = RecenterPresses();
    view.recenter = presses != g_recenterSeen;
    g_recenterSeen = presses;
    view.seconds = before == 0 ? 0 : static_cast<float>(now - before) / 1e6f;
    if (view.playing && view.head.valid) {
        view.pedHeading = Call(kGetEntityHeading).Int(ped).AsFloat();
        KeepFirstPerson(kGetPedCamViewMode, kSetPedCamViewMode, g_pedView);
        if (view.inVehicle) {
            KeepFirstPerson(kGetVehicleCamViewMode, kSetVehicleCamViewMode, g_vehicleView);
            const int32_t vehicle = Call(kGetVehiclePedIsIn).Int(ped).Int(0).AsInt();
            view.vehicle = AnglesOf(Call(kGetEntityRotation).Int(vehicle).Int(kRotationOrder).AsVector());
        }
    }

    Steering steering;
    {
        Guard guard(g_lookLock);
        steering = g_look.Tick(view);
    }
    if (steering.look) {
        (void)Call(kSetCamRelativeHeading).Float(steering.relativeHeading).AsInt();
        (void)Call(kSetCamRelativePitch).Float(steering.relativePitch).Float(1.0f).AsInt();
    }
    SetPadRole(steering.look ? PadRole::HeadLook : PadRole::WatchTouchPad, steering.stickX, steering.stickY);
    DrawMark(steering.tick);
    NoteScriptTick(steering.tick);
}

// Runs in place of IS_PLAYER_ONLINE, on the game's main thread, inside a running script.
void OnScriptCall(NativeCall* call) {
    reinterpret_cast<NativeFn>(__atomic_load_n(&g_hook.callOriginal, __ATOMIC_ACQUIRE))(call);
    if (g_insideTick) return;
    g_insideTick = true;
    const int32_t frame = Call(kGetFrameCount).AsInt();
    if (frame != g_lastFrame) {
        g_lastFrame = frame;
        if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE) != 0) Tick();
        else RestoreViews();
    }
    g_insideTick = false;
}

// Fills g_natives from the table at `table`. Returns how many of ours were found, or -1 if it is no such table.
int ReadTable(NativeBlock* const* table, const Segment& code, int& total) {
    const auto inCode = [&code](const void* address) {
        const auto* const at = static_cast<const uint8_t*>(address);
        return at >= code.address && at < code.address + code.size;
    };
    memset(g_natives, 0, sizeof(g_natives));
    total = 0;
    for (uint32_t bucket = 0; bucket < 256; ++bucket) {
        const NativeBlock* block = table[bucket];
        for (int depth = 0; block != nullptr; block = block->next) {
            if (++depth > 64 || (reinterpret_cast<uintptr_t>(block) & 7) != 0 || !Readable(block, sizeof(NativeBlock)) ||
                block->count > 7) {
                return -1;
            }
            for (uint64_t i = 0; i < block->count; ++i) {
                if ((block->hashes[i] & 0xFF) != bucket || !inCode(block->functions[i])) return -1;
                ++total;
                for (int n = 0; n < kNativeCount; ++n) {
                    if (kHashes[n] == block->hashes[i]) g_natives[n] = reinterpret_cast<NativeFn>(block->functions[i]);
                }
            }
        }
    }
    int found = 0;
    for (const NativeFn native : g_natives) found += native != nullptr ? 1 : 0;
    return found;
}

}  // namespace

bool StartScripts(Failure& failure) {
    if (g_installed) return true;
    const auto fail = [&failure](const char* step, int32_t code) {
        failure = {step, code};
        return false;
    };
    Module game;
    if (!FindGameModule(game) || game.segmentCount == 0) return fail("game program", config::kErrOtherVersion);
    const Segment& code = game.segments[0];
    auto* const table = reinterpret_cast<NativeBlock* const*>(code.address + config::kNativeTable100);
    bool inData = false;
    for (uint32_t i = 1; i < game.segmentCount; ++i) {
        const Segment& s = game.segments[i];
        const auto* const at = reinterpret_cast<const uint8_t*>(table);
        inData = inData || ((s.protection & 4) == 0 && at >= s.address && at + 256 * 8 <= s.address + s.size);
    }
    if (!inData || !Readable(table, 256 * 8)) return fail("script table", config::kErrOtherVersion);

    int total = 0;
    const int found = ReadTable(table, code, total);
    Logf("script functions: %d in the table, %d of %d needed", total, found, static_cast<int>(kNativeCount));
    if (found < 0) return fail("script table", config::kErrOtherVersion);
    if (total == 0) return fail("script table", config::kErrNotYet);  // the game has not filled it yet
    if (found != kNativeCount) return fail("script functions", config::kErrOtherVersion);

    if (!InstallNearHook(reinterpret_cast<void*>(g_natives[kIsPlayerOnline]), reinterpret_cast<void*>(&OnScriptCall),
                         g_hook)) {
        Logf("script hook: %s", g_hook.problem);
        return fail(g_hook.problem, config::kErrNoHook);
    }
    g_installed = true;
    return true;
}

void SetScriptsActive(bool active, uint32_t screenWidth, uint32_t screenHeight) {
    if (screenWidth != 0 && screenHeight != 0) {
        g_width = screenWidth;
        g_height = screenHeight;
    }
    __atomic_store_n(&g_active, active ? 1 : 0, __ATOMIC_RELEASE);
}

bool ScriptsRunning() {
    const uint64_t last = __atomic_load_n(&g_lastTickUs, __ATOMIC_ACQUIRE);
    return last != 0 && sceKernelGetProcessTime() - last < kQuietUs;
}

uint32_t NewestTick() {
    Guard guard(g_lookLock);
    return g_look.newest();
}

bool FindFrameCamera(uint32_t tick, FrameCamera& out) {
    Guard guard(g_lookLock);
    return g_look.Find(tick, out);
}

bool CameraUsesStick() {
    Guard guard(g_lookLock);
    return g_look.usesStick();
}

}  // namespace gvr::orbis
