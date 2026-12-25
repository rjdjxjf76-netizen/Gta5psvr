#include "vr_display.hpp"

#include <orbis/libkernel.h>
#include <string.h>

#include "config.hpp"
#include "game_video.hpp"
#include "io.hpp"
#include "kernel.hpp"
#include "progress.hpp"
#include "sdk_version.hpp"
#include "system_libs.hpp"
#include "vr_memory.hpp"

namespace gvr::orbis {

namespace {

struct OutputMode {  // sceVideoOutConfigureOutputMode_
    uint32_t size;
    uint8_t encoding, range, colorimetry, depth;
    uint64_t refreshRate;
    uint64_t resolution;
    uint8_t reserved[8];
};
static_assert(sizeof(OutputMode) == 0x20);

struct ResolutionStatus {  // SceVideoOutResolutionStatus
    int32_t fullWidth, fullHeight, paneWidth, paneHeight;
    uint64_t refreshRate;
    float inches;
    uint16_t flags, reserved0;
    uint32_t reserved1[3];
    uint8_t room[64];
};

constexpr uint64_t kRate60 = 3, kRate120 = 13;  // SceVideoOutRefreshRate: 59.94 Hz, 119.88 Hz
constexpr uint64_t kVrResolutions = 0xFFFFFFFFC1FFFFFFull;

struct CompositorSetup {  // sceHmdReprojectionInitialize
    void* onion;
    void* garlic;
    uint64_t threadPriority;
    uint64_t threadCores;
    uint32_t computePipe;
    uint32_t computeQueue;
    uint64_t reserved[2];
};
static_assert(sizeof(CompositorSetup) == 0x38);

struct FlatParam {  // sceHmdReprojectionStart2dVr
    const gpu::Texture* texture;
    const gpu::Sampler* sampler;
    float scaleX, scaleY, offsetX, offsetY;
    void* label;
    uint32_t timeUs;
    uint32_t unused;
    uint64_t reserved[4];
};
static_assert(sizeof(FlatParam) == 0x50);

struct StereoParam {  // sceHmdReprojectionStart
    const gpu::Texture* left;
    const gpu::Texture* right;
    const gpu::Sampler* sampler;
    float leftBlock[4];  // texture position = tangent * scale + offset: scale x, scale y, offset x, offset y
    float rightBlock[4];
    void* label;
    uint32_t timeUs;
    uint32_t unused;
    uint64_t reserved0;
    uint32_t mode;
    uint32_t unused1;
    uint64_t flags;
    uint64_t reserved1[4];
};
static_assert(sizeof(StereoParam) == 0x80);

struct RenderPose {
    float position[3];
    float rotation[4];
    uint32_t unused0;
    uint64_t timestamp;
    uint64_t unused1[2];
};
static_assert(sizeof(RenderPose) == 0x38);

constexpr uint32_t kCompositorTimeUs = 3000;
constexpr size_t kBufferBytes = kDisplayBytes / 2;  // 1920 x 1080 tiled needs 8.4 MB

struct Functions {
    int32_t (*registerBuffers)(int32_t, int32_t, void* const*, int32_t, const gpu::BufferAttribute*);
    int32_t (*configureMode)(int32_t, uint32_t, const OutputMode*, const void*, uint32_t, uint32_t);
    int32_t (*getResolution)(int32_t, ResolutionStatus*);
    uint64_t (*onionSize)();
    uint64_t (*onionAlign)();
    uint64_t (*garlicSize)();
    uint64_t (*garlicAlign)();
    int32_t (*initialize)(const CompositorSetup*, uint32_t, void*);
    int32_t (*setBuffers)(int32_t, int32_t, int32_t, void*);
    int32_t (*startFlat)(const FlatParam*, uint64_t, void*);
    int32_t (*startStereo)(const StereoParam*, const RenderPose*, uint64_t, void*);
    int32_t (*stop)();
    int32_t (*unsetBuffers)();
    int32_t (*finalize)();
};
Functions f;

int32_t g_video = 0;
int32_t g_firstSlot = -1;  // of our two buffers. They stay registered: the TV may still show one of them
bool g_modeChanged = false;
bool g_initialized = false;
bool g_buffersSet = false;
uint64_t g_frame = 0;

alignas(64) uint8_t g_label[1024];
gpu::Sampler g_sampler;
gpu::Texture g_textures[8];  // the last few stay untouched while the compositor may still read them

int32_t ConfigureRate(uint64_t rate) {
    OutputMode mode;
    memset(&mode, 0xFF, sizeof(mode));  // "any"
    mode.size = sizeof(mode);
    mode.refreshRate = rate;
    mode.resolution = kVrResolutions;
    Calling("sceVideoOutConfigureOutputMode_");
    int32_t result = f.configureMode(g_video, 0, &mode, nullptr, sizeof(mode), 0x10);
    Logf("output mode %llu: 0x%x", static_cast<unsigned long long>(rate), static_cast<unsigned>(result));
    if (result < 0) {
        const uint8_t options[0x10] = {};
        result = f.configureMode(g_video, 0, &mode, options, sizeof(mode), sizeof(options));
        Logf("output mode %llu, second try: 0x%x", static_cast<unsigned long long>(rate), static_cast<unsigned>(result));
    }
    return result;
}

bool WaitForRate(uint64_t rate, uint32_t limitMs) {
    ResolutionStatus status;
    for (uint32_t waited = 0;; waited += 20) {
        memset(&status, 0, sizeof(status));
        const int32_t result = f.getResolution(g_video, &status);
        const bool there = result >= 0 && status.refreshRate == rate;
        if (there || waited >= limitMs) {
            Logf("output: 0x%x %dx%d rate %llu after %u ms", static_cast<unsigned>(result),
                 static_cast<int>(status.fullWidth), static_cast<int>(status.fullHeight),
                 static_cast<unsigned long long>(status.refreshRate), static_cast<unsigned>(waited));
            return there;
        }
        sceKernelUsleep(20'000);
    }
}

bool FindFunctions(int32_t headsetModule) {
    Module video;
    if (!FindModule("libSceVideoOut", video)) return false;
    Resolve(video.handle, "sceVideoOutRegisterBuffers", f.registerBuffers);
    Resolve(video.handle, "sceVideoOutConfigureOutputMode_", f.configureMode);
    Resolve(video.handle, "sceVideoOutGetResolutionStatus", f.getResolution);
    Resolve(headsetModule, "sceHmdReprojectionQueryOnionBuffSize", f.onionSize);
    Resolve(headsetModule, "sceHmdReprojectionQueryOnionBuffAlign", f.onionAlign);
    Resolve(headsetModule, "sceHmdReprojectionQueryGarlicBuffSize", f.garlicSize);
    Resolve(headsetModule, "sceHmdReprojectionQueryGarlicBuffAlign", f.garlicAlign);
    Resolve(headsetModule, "sceHmdReprojectionInitialize", f.initialize);
    Resolve(headsetModule, "sceHmdReprojectionSetDisplayBuffers", f.setBuffers);
    Resolve(headsetModule, "sceHmdReprojectionStart2dVr", f.startFlat);
    Resolve(headsetModule, "sceHmdReprojectionStart", f.startStereo);
    Resolve(headsetModule, "sceHmdReprojectionStop", f.stop);
    Resolve(headsetModule, "sceHmdReprojectionUnsetDisplayBuffers", f.unsetBuffers);
    Resolve(headsetModule, "sceHmdReprojectionFinalize", f.finalize);
    return f.registerBuffers && f.configureMode && f.getResolution && f.onionSize &&
           f.onionAlign && f.garlicSize && f.garlicAlign && f.initialize && f.setBuffers && f.startFlat &&
           f.startStereo && f.stop && f.unsetBuffers && f.finalize;
}

int32_t RegisterVrBuffers() {
    if (g_firstSlot >= 0) return 0;
    const int32_t first = FindTwoFreeSlots();
    void* const memory = DisplayMemory();
    if (first < 0) return config::kErrNoFreeSlot;
    if (memory == nullptr) return config::kErrNotEnoughMemory;
    void* const buffers[2] = {memory, static_cast<uint8_t*>(memory) + kBufferBytes};
    gpu::BufferAttribute attribute = {};
    attribute.format = 0x80000000u;
    attribute.width = 1920;
    attribute.height = 1080;
    attribute.pitch = 1920;
    attribute.option = 7;  // SCE_VIDEO_OUT_BUFFER_ATTRIBUTE_OPTION_VR
    const NewSdkForThisThread asNewApp("libSceVideoOut");
    Calling("sceVideoOutRegisterBuffers");
    const int32_t group = f.registerBuffers(g_video, first, buffers, 2, &attribute);
    Logf("VR buffers at slot %d: 0x%x", static_cast<int>(first), static_cast<unsigned>(group));
    if (group >= 0) g_firstSlot = first;
    return group;
}

int32_t InitializeCompositor() {
    const uint64_t onionSize = f.onionSize(), garlicSize = f.garlicSize();
    Logf("compositor memory: 0x%llx and 0x%llx", static_cast<unsigned long long>(onionSize),
         static_cast<unsigned long long>(garlicSize));
    CompositorSetup setup = {};
    setup.onion = TakeOnion(onionSize, f.onionAlign());
    setup.garlic = TakeGarlic(garlicSize, f.garlicAlign());
    if (setup.onion == nullptr || setup.garlic == nullptr) return config::kErrNotEnoughMemory;
    memset(setup.onion, 0, onionSize);
    memset(setup.garlic, 0, garlicSize);
    setup.threadPriority = 0x100;
    setup.threadCores = 0x38;
    setup.computePipe = 5;
    setup.computeQueue = 5;
    PickComputeQueue(setup.computePipe, setup.computeQueue);
    int32_t result = -1;
    constexpr uint32_t kTypes[] = {1, 2, 0};  // its meaning is not known; 1 is what works for ALVR-PS4
    for (const uint32_t type : kTypes) {
        Calling("sceHmdReprojectionInitialize");
        result = f.initialize(&setup, type, nullptr);
        Logf("compositor type %u on pipe %u queue %u: 0x%x", static_cast<unsigned>(type),
             static_cast<unsigned>(setup.computePipe), static_cast<unsigned>(setup.computeQueue),
             static_cast<unsigned>(result));
        if (result == 0) return 0;
    }
    return result;
}

const gpu::Texture* KeepTexture(const gpu::Texture& texture) {
    gpu::Texture& kept = g_textures[g_frame % (sizeof(g_textures) / sizeof(g_textures[0]))];
    kept = texture;
    return &kept;
}

}  // namespace

bool StartDisplay(int32_t headsetModule, int32_t videoHandle, Failure& failure) {
    const auto fail = [&failure](const char* step, int32_t code) {
        failure = {step, code};
        return false;
    };
    g_video = videoHandle;
    g_sampler = gpu::BlackBorder();
    g_frame = 0;

    Step("looking up the headset picture functions");
    if (!FindFunctions(headsetModule)) return fail("VR functions", config::kErrMissingFunction);

    Step("registering the VR buffers");
    int32_t result = RegisterVrBuffers();
    if (result < 0) return fail("VR buffers", result);

    Step("switching the output to VR mode");
    {
        const NewSdkForThisThread asNewApp("libSceVideoOut");
        result = ConfigureRate(kRate120);
    }
    if (result < 0) return fail("VR output mode", result);
    g_modeChanged = true;
    (void)WaitForRate(kRate120, 2000);  // the compositor reads the rate once, when it starts

    Step("starting the headset compositor");
    {
        const NewSdkForThisThread asNewApp;
        result = InitializeCompositor();
    }
    if (result != 0) return fail("VR compositor", result);
    g_initialized = true;

    Step("giving the headset its buffers");
    Calling("sceHmdReprojectionSetDisplayBuffers");
    result = f.setBuffers(g_video, g_firstSlot, g_firstSlot + 1, nullptr);
    Logf("compositor buffers: 0x%x", static_cast<unsigned>(result));
    if (result != 0) return fail("VR display buffers", result);
    g_buffersSet = true;
    return true;
}

void StopDisplay() {
    if (g_initialized) {
        Calling("sceHmdReprojectionStop");
        const int32_t stopped = f.stop();
        Calling("sceHmdReprojectionUnsetDisplayBuffers");
        const int32_t unset = g_buffersSet ? f.unsetBuffers() : 0;
        Calling("sceHmdReprojectionFinalize");
        const int32_t finalized = f.finalize();
        Logf("compositor stopped: 0x%x 0x%x 0x%x", static_cast<unsigned>(stopped), static_cast<unsigned>(unset),
             static_cast<unsigned>(finalized));
    }
    g_initialized = g_buffersSet = false;
    if (g_modeChanged) {
        {
            const NewSdkForThisThread asNewApp("libSceVideoOut");
            (void)ConfigureRate(kRate60);
        }
        (void)WaitForRate(kRate60, 2000);
    }
    g_modeChanged = false;
}

int32_t ShowFlat(const gpu::Texture& picture) {
    FlatParam p = {};
    p.texture = KeepTexture(picture);
    p.sampler = &g_sampler;
    p.scaleX = p.scaleY = 1;
    p.label = g_label;
    p.timeUs = kCompositorTimeUs;
    return f.startFlat(&p, g_frame++, nullptr);
}

int32_t ShowInWorld(const WorldPicture& picture) {
    StereoParam p = {};
    p.left = p.right = KeepTexture(picture.texture);
    p.sampler = &g_sampler;
    p.leftBlock[0] = p.rightBlock[0] = 0.5f / picture.tangentX;
    p.leftBlock[1] = p.rightBlock[1] = 0.5f / picture.tangentY;
    p.leftBlock[2] = p.rightBlock[2] = 0.5f;
    p.leftBlock[3] = p.rightBlock[3] = 0.5f;
    p.label = g_label;
    p.timeUs = kCompositorTimeUs;
    RenderPose pose = {};
    pose.rotation[0] = picture.rotation.x;
    pose.rotation[1] = picture.rotation.y;
    pose.rotation[2] = picture.rotation.z;
    pose.rotation[3] = picture.rotation.w;
    pose.timestamp = picture.headTimeUs;
    return f.startStereo(&p, &pose, g_frame++, nullptr);
}

}  // namespace gvr::orbis
