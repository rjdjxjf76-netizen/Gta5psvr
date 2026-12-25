#include "vr_session.hpp"

#include <orbis/libkernel.h>
#include <stdio.h>
#include <string.h>

#include "config.hpp"
#include "console.hpp"
#include "crash_guard.hpp"
#include "frame_mark.hpp"
#include "game_pad.hpp"
#include "game_script.hpp"
#include "game_video.hpp"
#include "head_tracker.hpp"
#include "io.hpp"
#include "kernel.hpp"
#include "progress.hpp"
#include "vr_memory.hpp"

namespace gvr::orbis {

namespace {

constexpr float kAspect = 16.0f / 9.0f;
constexpr float kScreenTangentY = 0.45f;  // the fixed screen is about 48 degrees tall and 77 wide

struct Statistics {
    uint32_t shown = 0;      // pictures the compositor accepted
    uint32_t looked = 0;     // of those, hung in the world by the game camera
    uint32_t marked = 0;     // of those, matched by their mark
    uint32_t refused = 0;
    uint32_t unusable = 0;   // the game showed a buffer the plugin cannot describe
    int32_t lastError = 0;
    uint32_t refusedInARow = 0;
};

int g_threadState = 0;  // 0 none, 1 running, 2 asked to stop
Lock g_showLock;            // held while a picture is handed over
bool g_displayReady = false;  // guarded by g_showLock
Lock g_statsLock;
Statistics g_stats;

// Only the present thread uses these.
float g_screenYaw = 0;
bool g_onScreen = false;
uint32_t g_recenterSeen = 0;
uint64_t g_lastPoseUs = 0;
uint32_t g_tickLag = 1;  // script ticks between drawing a frame and flipping it, learned from the marks
const void* g_checkedAddress[16];
bool g_canRead[16];

void SetDisplayReady(bool ready) {
    Guard guard(g_showLock);
    g_displayReady = ready;
}

Statistics ReadStatistics() {
    Guard guard(g_statsLock);
    return g_stats;
}

int ReadFrameMark(const GameFlip& flip, const GameBuffer& buffer) {
    const auto index = static_cast<size_t>(flip.buffer);
    const bool tiled = buffer.attribute.tiling == 0;
    if (g_checkedAddress[index] != buffer.address) {
        g_checkedAddress[index] = buffer.address;
        g_canRead[index] = Readable(buffer.address, 0x10000);
        if (!g_canRead[index]) Logf("the picture in buffer %d cannot be read by the CPU", static_cast<int>(flip.buffer));
    }
    if (!g_canRead[index]) return -1;
    const gpu::ChannelOrder order = gpu::OrderOf(buffer.attribute.format);
    for (int inset = 0; inset < kMarkInsets; ++inset) {
        uint32_t pixels[kMarkBlocks];
        for (int block = 0; block < kMarkBlocks; ++block) {
            const uint32_t offset = MarkOffset(block, inset, tiled, buffer.attribute.pitch);
            pixels[block] = *reinterpret_cast<const volatile uint32_t*>(static_cast<const uint8_t*>(buffer.address) + offset);
        }
        const int low = ReadMark(pixels, order);
        if (low >= 0) return low;
    }
    return -1;
}

// The camera the game drew this picture with.
bool CameraOf(const GameFlip& flip, const GameBuffer& buffer, FrameCamera& camera, bool& marked) {
    marked = false;
    if (!ScriptsRunning()) return false;
    const int low = ReadFrameMark(flip, buffer);
    if (low >= 0) {
        const uint32_t tick = FullTick(low, flip.scriptTick);
        if (FindFrameCamera(tick, camera)) {
            g_tickLag = flip.scriptTick - tick;
            marked = true;
            return true;
        }
    }
    return FindFrameCamera(flip.scriptTick - g_tickLag, camera);
}

int32_t Show(const GameFlip& flip, const GameBuffer& buffer, bool& looked, bool& marked) {
    looked = marked = false;
    const HeadPose head = NewestHead();
    if (!head.valid) {
        g_onScreen = false;
        return ShowFlat(buffer.texture);
    }
    WorldPicture picture;
    picture.texture = buffer.texture;
    FrameCamera camera;
    if (CameraOf(flip, buffer, camera, marked) && camera.look && camera.tangent > 0) {
        g_onScreen = false;
        looked = true;
        picture.tangentY = camera.tangent;
        picture.rotation = camera.rotation;
        picture.headTimeUs = camera.headTimeUs;
    } else {
        // Menus, films and loading screens: a fixed screen straight ahead of where the player was looking.
        const uint32_t presses = RecenterPresses();
        if (!g_onScreen || presses != g_recenterSeen) g_screenYaw = ToAngles(head.rotation).yaw;
        g_recenterSeen = presses;
        g_onScreen = true;
        picture.tangentY = kScreenTangentY;
        picture.rotation = FromAngles({g_screenYaw, 0, 0});
        picture.headTimeUs = head.timeUs;
    }
    picture.tangentX = picture.tangentY * kAspect;
    // The compositor wants poses in order; between a screen and the game world they would go back a moment.
    if (picture.headTimeUs <= g_lastPoseUs) picture.headTimeUs = g_lastPoseUs + 1;
    g_lastPoseUs = picture.headTimeUs;
    return ShowInWorld(picture);
}

void Present(const GameFlip& flip) {
    Guard showing(g_showLock);
    if (!g_displayReady) return;
    GameBuffer buffer;
    if (!GetGameBuffer(flip.buffer, buffer) || !buffer.usable) {
        Guard guard(g_statsLock);
        ++g_stats.unusable;
        return;
    }
    bool looked = false, marked = false;
    static uint32_t told = 0;
    const bool tell = told < 5;  // the first few pictures step by step, never every frame
    if (tell) {
        ++told;
        Logf("picture: buffer %d at %p, giving it to the headset", static_cast<int>(flip.buffer), buffer.address);
    }
    const int32_t result = Show(flip, buffer, looked, marked);
    if (tell) Logf("picture: 0x%x", static_cast<unsigned>(result));
    Guard guard(g_statsLock);
    if (result < 0) {
        ++g_stats.refused;
        ++g_stats.refusedInARow;
        g_stats.lastError = result;
        return;
    }
    ++g_stats.shown;
    g_stats.refusedInARow = 0;
    g_stats.looked += looked ? 1 : 0;
    g_stats.marked += marked ? 1 : 0;
}

void* PresentThread(void*) {
    GameFlip flip;
    bool have = false, shown = false;
    uint64_t lastHeadUs = 0;
    while (__atomic_load_n(&g_threadState, __ATOMIC_ACQUIRE) == 1) {
        const uint64_t now = sceKernelGetProcessTime();
        if (now - lastHeadUs >= 2000) {
            lastHeadUs = now;
            UpdateHead();
            // A paused game reads the pad but runs no scripts: give it its right stick back.
            if (!ScriptsRunning()) SetPadRole(PadRole::WatchTouchPad, 0, 0);
        }
        if (!have) {
            have = NextFlip(flip);
            shown = false;
        }
        if (!have) {
            sceKernelUsleep(1000);
            continue;
        }
        if (!shown) {
            Present(flip);
            shown = true;
        }
        const uint64_t due = FlipDueUs();
        const uint64_t after = sceKernelGetProcessTime();
        if (after < due) {
            sceKernelUsleep(due - after < 1000 ? static_cast<uint32_t>(due - after) : 1000u);
            continue;
        }
        CompleteFlip();
        have = false;
    }
    __atomic_store_n(&g_threadState, 0, __ATOMIC_RELEASE);
    scePthreadExit(nullptr);
    return nullptr;
}

void StopPresenting() {
    int running = 1;
    if (__atomic_compare_exchange_n(&g_threadState, &running, 2, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < 1000 && __atomic_load_n(&g_threadState, __ATOMIC_ACQUIRE) != 0; ++i) sceKernelUsleep(2000);
    }
}

// The game has to be drawing before its picture can go anywhere.
bool WaitForGamePicture(VideoState& video, Failure& failure) {
    Step("waiting for GTA V to draw");
    if (!VideoHooksFound()) {
        failure = {"GTA V's drawing calls", config::kErrNoHooks};
        return false;
    }
    for (uint32_t waited = 0; waited < config::kGamePictureSeconds * 10; ++waited) {
        video = ReadVideoState();
        const bool drawing = video.flips > 0 && sceKernelGetProcessTime() - video.lastFlipUs < 500'000;
        if (video.handle != 0 && video.buffers > 0 && drawing) {
            Logf("GTA V draws: handle %d, %d buffers, format 0x%x, %llu flips", static_cast<int>(video.handle),
                 video.buffers, static_cast<unsigned>(video.format), static_cast<unsigned long long>(video.flips));
            return true;
        }
        Alive();
        if (!SleepUs(100'000)) return false;
    }
    Logf("GTA V does not draw: handle %d, %d buffers, %llu flips", static_cast<int>(video.handle), video.buffers,
         static_cast<unsigned long long>(video.flips));
    failure = {"GTA V's picture", config::kErrNoPicture};
    return false;
}

void TearDown() {
    Step("putting the game back on the TV");
    SetScriptsActive(false, 0, 0);
    SetDisplayReady(false);
    StopDisplay();
    StopPresenting();
    GiveFlipsBack();
    StopTracker();
    SetPadRole(PadRole::Untouched, 0, 0);
}

struct ScriptStart {
    bool wanted = false;
    bool running = false;
    uint64_t giveUpUs = 0;
    uint64_t nextTryUs = 0;
};

// The camera steering starts once the game has filled its function table; until then the picture is a fixed screen.
void TryScripts(ScriptStart& scripts, uint64_t now) {
    if (!scripts.wanted || scripts.running || now < scripts.nextTryUs) return;
    scripts.nextTryUs = now + 2'000'000;
    Failure failure;
    EnterStage(Stage::Scripts);
    Step("hooking up the game camera");
    if (StartScripts(failure)) {
        const VideoState video = ReadVideoState();
        GameBuffer buffer;
        for (int32_t i = 0; i < 16 && !buffer.usable; ++i) (void)GetGameBuffer(i, buffer);
        Logf("game camera hooked, %d buffers", video.buffers);
        SetScriptsActive(true, buffer.attribute.width, buffer.attribute.height);
        scripts.running = true;
        return;  // stays a risky stage until it has run for a while
    }
    EnterStage(Stage::None);
    if (now < scripts.giveUpUs && failure.code != config::kErrNoHook) return;
    scripts.wanted = false;
    char text[200];
    if (failure.code == config::kErrOtherVersion || failure.code == config::kErrNotYet) {
        snprintf(text, sizeof(text),
                 "gta5psvr: head look only works on game version 1.00 so far. You get a big screen in VR");
    } else {
        snprintf(text, sizeof(text), "gta5psvr: no head look (%s, 0x%08X). You get a big screen in VR", failure.step,
                 static_cast<unsigned>(failure.code));
    }
    Notify(text);
}

}  // namespace

void DescribePictures(char* out, size_t size) {
    snprintf(out, size, "pictures %u shown, %u refused (0x%x), %u unusable, thread %d", g_stats.shown, g_stats.refused,
             static_cast<unsigned>(g_stats.lastError), g_stats.unusable, g_threadState);
}

SessionEnd RunSession(const SessionOptions& options, Failure& failure) {
    VideoState video;
    if (!WaitForGamePicture(video, failure)) return failure.code == 0 ? SessionEnd::Stopped : SessionEnd::Failed;

    Step("getting memory for VR");
    ResetVrMemory();
    const VrMemory memory = OpenVrMemory(options.tracking);
    if (memory == VrMemory::None) {
        Logf("not enough memory: %u MB free", FreeDirectMegabytes());
        failure = {"memory for VR", config::kErrNotEnoughMemory};
        return SessionEnd::Failed;
    }

    bool tracking = false;
    if (options.tracking) {
        Failure why = {"memory for head tracking", config::kErrNotEnoughMemory};
        EnterStage(Stage::Tracking);
        tracking = memory == VrMemory::PictureAndTracking && StartTracker(options.headset, why);
        if (!tracking) {
            StopTracker();
            char text[200];
            snprintf(text, sizeof(text), "gta5psvr: no head tracking (%s, 0x%08X). Showing a flat screen", why.step,
                     static_cast<unsigned>(why.code));
            Notify(text);
        }
    }

    EnterStage(Stage::Display);
    Step("taking over the game's screen");
    {
        Guard guard(g_statsLock);
        g_stats = Statistics{};
    }
    g_onScreen = false;
    g_tickLag = 1;
    g_lastPoseUs = 0;
    for (const void*& address : g_checkedAddress) address = nullptr;

    void* const flipMemory = TakeOnion(kFlipGpuMemory, 0x100);
    int32_t result = flipMemory == nullptr ? config::kErrNotEnoughMemory : TakeFlips(flipMemory);
    if (result != 0) {
        failure = {"GTA V's flips", result};
        StopTracker();
        EnterStage(Stage::None);
        return SessionEnd::Failed;
    }
    __atomic_store_n(&g_threadState, 1, __ATOMIC_RELEASE);
    if (!StartThread(&PresentThread, "gta5psvr_present", 256 * 1024, config::kPresentPriority)) {
        g_threadState = 0;
        failure = {"VR thread", config::kErrNoThread};
        TearDown();
        EnterStage(Stage::None);
        return SessionEnd::Failed;
    }
    if (!StartDisplay(options.headsetModule, video.handle, failure)) {
        TearDown();
        EnterStage(Stage::None);
        return SessionEnd::Failed;
    }
    SetDisplayReady(true);
    Step("showing the game in the headset");

    const uint64_t startUs = sceKernelGetProcessTime();
    uint64_t readyUs = startUs, reportUs = startUs, scriptsUs = 0, announcedUs = 0;
    bool announced = false, steady = false, summedUp = false, headTold = !tracking, lookTold = false, calm = false;
    ScriptStart scripts;
    scripts.wanted = options.scripts && tracking;
    scripts.giveUpUs = startUs + config::kScriptPatienceUs;
    SessionEnd end = SessionEnd::Stopped;
    for (;;) {
        if (!SleepUs(250'000)) break;
        Alive();
        const uint64_t now = sceKernelGetProcessTime();
        const Statistics stats = ReadStatistics();

        if (!announced && stats.shown >= 3) {
            announced = true;
            announcedUs = now;
            Notify("gta5psvr: GTA V is in VR now! Hold the touch pad for a second to recentre");
        }
        const bool nothingYet = !announced && now - startUs > config::kFirstPictureUs;
        if (stats.refusedInARow >= config::kRefusedLimit || (nothingYet && stats.refused > 0)) {
            failure = {"VR picture", stats.lastError};
            end = SessionEnd::Failed;
            break;
        }
        if (nothingYet) {
            failure = stats.unusable > 0 ? Failure{"GTA V's picture format", static_cast<int32_t>(video.format)}
                                         : Failure{"GTA V's picture", config::kErrNoPicture};
            end = SessionEnd::Failed;
            break;
        }

        const Headset state = ReadHeadset();
        if (state == Headset::Ready || state == Headset::Unknown) readyUs = now;
        if (now - readyUs > config::kHeadsetGoneUs) {
            end = SessionEnd::HeadsetOff;
            break;
        }

        if (announced && !steady && now - announcedUs > config::kSteadyUs) {
            steady = true;
            EnterStage(Stage::None);
        }
        if (steady) TryScripts(scripts, now);
        if (scripts.running && ScriptsRunning()) {
            if (scriptsUs == 0) scriptsUs = now;
            if (!calm && now - scriptsUs > config::kCalmUs) {
                calm = true;
                EnterStage(Stage::None);
            }
        }
        if (!lookTold && stats.looked > 0) {
            lookTold = headTold = true;
            Notify("gta5psvr: head look is on. The right stick turns you");
        }
        if (!headTold && now - startUs > config::kCameraPatienceUs + 5'000'000) {
            headTold = true;
            if (!NewestHead().valid) Notify("gta5psvr: the camera cannot see your headset yet, so head tracking is off");
        }
        // One line with what a photo of the screen should show if something looks wrong.
        if (!summedUp && announced && now - announcedUs > config::kSummaryUs) {
            summedUp = true;
            const uint64_t seconds = (now - startUs) / 1'000'000;
            char text[200];
            snprintf(text, sizeof(text), "gta5psvr check: %u pictures a second, %d buffers 0x%08X, camera %u%%, marks %u%%%s",
                     seconds == 0 ? 0u : static_cast<unsigned>(stats.shown / seconds), video.buffers,
                     static_cast<unsigned>(video.format), stats.shown == 0 ? 0u : stats.looked * 100 / stats.shown,
                     stats.looked == 0 ? 0u : stats.marked * 100 / stats.looked, CameraUsesStick() ? ", by stick" : "");
            Notify(text);
        }
        if (now - reportUs > 10'000'000) {
            reportUs = now;
            Logf("pictures: %u shown, %u with the game camera, %u by mark, %u refused (0x%x), %u unusable%s",
                 stats.shown, stats.looked, stats.marked, stats.refused, static_cast<unsigned>(stats.lastError),
                 stats.unusable, CameraUsesStick() ? ", camera follows by stick" : "");
        }
    }
    EnterStage(Stage::None);
    TearDown();
    return end;
}

}  // namespace gvr::orbis
