#include "head_tracker.hpp"

#include <orbis/libkernel.h>
#include <stddef.h>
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

constexpr uint32_t kCameraFrameBytes = 0x248;
constexpr uint32_t kHeadset = 0, kLastDeviceType = 2;
constexpr int32_t kSameCameraFrame = static_cast<int32_t>(0x81260811u);

struct Calibration {
    uint32_t headset, pad, move, gun;
    uint32_t reserved[4];
};
struct MemoryQuery {
    uint32_t size, profile;
    uint32_t reserved[6];
    Calibration calibration;
};
struct MemoryAnswer {
    uint32_t size;
    uint32_t onionSize, onionAlign, garlicSize, garlicAlign, workSize, workAlign;
    uint32_t reserved[9];
};
struct TrackerSetup {
    uint32_t size, profile, parallel;
    int32_t headsetPriority, padPriority, movePriority, gunPriority;
    int32_t reserved;
    uint64_t cores;
    Calibration calibration;
    void* onion;
    uint32_t onionSize, onionAlign;
    void* garlic;
    uint32_t garlicSize, garlicAlign;
    void* work;
    uint32_t workSize, workAlign;
    uint32_t computePipe, computeQueue;
};
static_assert(sizeof(TrackerSetup) == 0x80);
struct SensorUpdate {
    uint32_t size, deviceType, byHandle;
    int32_t handle;
    int32_t reserved[4];
};
static_assert(sizeof(SensorUpdate) == 0x20);
struct ResultQuery {
    uint32_t size;
    int32_t handle;
    uint32_t raw, reserved0;
    uint64_t timeUs;
    uint32_t orientationType, reserved1, usage, frame, marker;
    uint32_t reserved2[2];
};
static_assert(sizeof(ResultQuery) == 0x38);
struct CameraSubmit {
    uint32_t size;
    uint32_t options[4];
    uint32_t reserved[11];
    uint8_t frame[kCameraFrameBytes];
};
static_assert(sizeof(CameraSubmit) == 0x288);
struct SmallParam {
    uint32_t size;
    uint32_t reserved[7];
};
struct TrackerResult {
    int32_t handle;
    uint32_t connected, reserved0[2];
    uint64_t timestamp, deviceTimestamp;
    uint32_t recalibrate, brightness, reserved1[2], ledColor;
    uint32_t status;  // 0 not started, 1 tracking, 2 not tracking, 3 calibrating
    uint32_t positionQuality, orientationQuality;  // 0 none, 3 not visible, 6 partial, 9 full
    float motion[12];
    float cameraOrientation[4];
    float position[3];
    uint32_t reserved2;
    float rotation[4];
};
static_assert(offsetof(TrackerResult, position) == 0x80);

int32_t (*t_queryMemory)(const MemoryQuery*, MemoryAnswer*) = nullptr;
int32_t (*t_init)(const TrackerSetup*) = nullptr;
int32_t (*t_term)() = nullptr;
int32_t (*t_register)(uint32_t type, int32_t handle) = nullptr;
int32_t (*t_unregister)(int32_t handle) = nullptr;
int32_t (*t_updateSensors)(const SensorUpdate*) = nullptr;
int32_t (*t_getResult)(const ResultQuery*, void*) = nullptr;
int32_t (*t_getTime)(uint64_t*) = nullptr;
int32_t (*t_gpuSubmit)(const CameraSubmit*) = nullptr;
int32_t (*t_gpuWait)(const SmallParam*) = nullptr;
int32_t (*t_cpuProcess)(const SmallParam*) = nullptr;

int32_t (*c_isAttached)(int32_t) = nullptr;
int32_t (*c_open)(int32_t, int32_t, int32_t, void*) = nullptr;
int32_t (*c_setConfig)(int32_t, void*) = nullptr;
int32_t (*c_setVideoSync)(int32_t, void*) = nullptr;
int32_t (*c_start)(int32_t, void*) = nullptr;
int32_t (*c_getFrame)(int32_t, void*) = nullptr;
int32_t (*c_stop)(int32_t) = nullptr;
int32_t (*c_close)(int32_t) = nullptr;

int32_t g_camera = -1;
int32_t g_headset = 0;
bool g_initialized = false;
bool g_registered = false;
int g_threadState = 0;  // 0 none, 1 running, 2 asked to stop
uint64_t g_startedUs = 0;
bool g_seen = false;
uint32_t g_lastStatus = 0xFFFFFFFFu;
int32_t g_lastError = 0;

Lock g_poseLock;
HeadPose g_pose;

int32_t StartCamera() {
    if (c_open == nullptr || c_setConfig == nullptr || c_start == nullptr || c_getFrame == nullptr) {
        return config::kErrMissingFunction;
    }
    const int32_t attached = c_isAttached != nullptr ? c_isAttached(0) : 1;
    Logf("camera attached: 0x%x", static_cast<unsigned>(attached));
    if (attached != 1) return config::kErrNoCamera;
    Calling("sceCameraOpen");
    const int32_t handle = c_open(0xFF, 0, 0, nullptr);
    Logf("camera open: 0x%x", static_cast<unsigned>(handle));
    if (handle < 0) return handle;

    uint32_t configuration[0x68 / 4] = {0x68, 4};  // type 4 goes with tracker profile 0
    Calling("sceCameraSetConfig");
    int32_t result = c_setConfig(handle, configuration);
    Logf("camera configuration: 0x%x", static_cast<unsigned>(result));
    if (result >= 0) {
        struct {
            uint32_t size, mode;
            void* option;
        } sync = {0x10, 1, nullptr};
        if (c_setVideoSync != nullptr) (void)c_setVideoSync(handle, &sync);
        struct {
            uint32_t size, formatLevel[2];
            void* option;
        } start = {0x18, {0xF, 0xF}, nullptr};
        Calling("sceCameraStart");
        result = c_start(handle, &start);
        Logf("camera start: 0x%x", static_cast<unsigned>(result));
    }
    if (result < 0) {
        if (c_close != nullptr) (void)c_close(handle);
        return result;
    }
    g_camera = handle;
    return 0;
}

void* TrackThread(void*) {
    static CameraSubmit submit;
    uint32_t frames = 0;
    int32_t lastSubmit = 0;
    while (__atomic_load_n(&g_threadState, __ATOMIC_ACQUIRE) == 1) {
        if (g_camera >= 0) {
            memset(submit.frame, 0, sizeof(submit.frame));
            const uint32_t head[2] = {kCameraFrameBytes, 0x11};
            memcpy(submit.frame, head, sizeof(head));
            if (c_getFrame(g_camera, submit.frame) == 0) {
                submit.size = sizeof(submit);
                if (frames == 0) Calling("sceVrTrackerGpuSubmit");
                const int32_t result = t_gpuSubmit(&submit);
                if (result == kSameCameraFrame) {
                    sceKernelUsleep(1000);
                    continue;
                }
                if (result != lastSubmit) {
                    Logf("tracker submit: 0x%x", static_cast<unsigned>(result));
                    lastSubmit = result;
                }
                if (result == 0) {
                    const SmallParam param = {sizeof(SmallParam), {}};
                    if (frames == 0) Calling("sceVrTrackerGpuWait, CpuProcess");
                    if (t_gpuWait(&param) == 0) (void)t_cpuProcess(&param);
                    if (++frames == 1) Logf("tracker: first camera frame processed");
                    continue;
                }
            }
        }
        for (uint32_t type = 0; type <= kLastDeviceType; ++type) {
            const SensorUpdate update = {sizeof(SensorUpdate), type, 0, 0, {}};
            (void)t_updateSensors(&update);
        }
        sceKernelUsleep(2000);
    }
    __atomic_store_n(&g_threadState, 0, __ATOMIC_RELEASE);
    scePthreadExit(nullptr);
    return nullptr;
}

}  // namespace

bool StartTracker(int32_t headset, Failure& failure) {
    const auto fail = [&failure](const char* step, int32_t code) {
        failure = {step, code};
        Logf("head tracking: %s 0x%x", step, static_cast<unsigned>(code));
        return false;
    };
    g_headset = headset;
    g_seen = false;
    g_pose = HeadPose{};
    g_startedUs = sceKernelGetProcessTime();

    Step("loading the head tracking libraries");
    const NewSdkForThisThread asNewApp;
    const int32_t camera = LoadSystemLibrary("libSceCamera", config::kSysmoduleCamera);
    const int32_t tracker = LoadSystemLibrary("libSceVrTracker", config::kSysmoduleVrTracker);
    ShowNewSdkTo("libSceCamera");
    ShowNewSdkTo("libSceVrTracker");
    Resolve(tracker, "sceVrTrackerQueryMemory", t_queryMemory);
    Resolve(tracker, "sceVrTrackerInit", t_init);
    Resolve(tracker, "sceVrTrackerTerm", t_term);
    Resolve(tracker, "sceVrTrackerRegisterDevice", t_register);
    Resolve(tracker, "sceVrTrackerUnregisterDevice", t_unregister);
    Resolve(tracker, "sceVrTrackerUpdateMotionSensorData", t_updateSensors);
    Resolve(tracker, "sceVrTrackerGetResult", t_getResult);
    Resolve(tracker, "sceVrTrackerGetTime", t_getTime);
    Resolve(tracker, "sceVrTrackerGpuSubmit", t_gpuSubmit);
    Resolve(tracker, "sceVrTrackerGpuWait", t_gpuWait);
    Resolve(tracker, "sceVrTrackerCpuProcess", t_cpuProcess);
    Resolve(camera, "sceCameraIsAttached", c_isAttached);
    Resolve(camera, "sceCameraOpen", c_open);
    Resolve(camera, "sceCameraSetConfig", c_setConfig);
    Resolve(camera, "sceCameraSetVideoSync", c_setVideoSync);
    Resolve(camera, "sceCameraStart", c_start);
    Resolve(camera, "sceCameraGetFrameData", c_getFrame);
    Resolve(camera, "sceCameraStop", c_stop);
    Resolve(camera, "sceCameraClose", c_close);
    if (!t_queryMemory || !t_init || !t_term || !t_register || !t_unregister || !t_updateSensors || !t_getResult ||
        !t_getTime || !t_gpuSubmit || !t_gpuWait || !t_cpuProcess) {
        return fail("tracker library", tracker < 0 ? tracker : config::kErrMissingFunction);
    }

    Step("starting the PlayStation Camera");
    const int32_t cameraResult = StartCamera();
    if (cameraResult < 0) Logf("no camera (0x%x): trying the headset's own sensors alone", static_cast<unsigned>(cameraResult));

    Step("asking how much memory head tracking needs");
    MemoryQuery query = {};
    query.size = sizeof(query);
    query.calibration.pad = query.calibration.move = 1;
    MemoryAnswer need = {};
    need.size = sizeof(need);
    Calling("sceVrTrackerQueryMemory");
    int32_t result = t_queryMemory(&query, &need);
    Logf("tracker memory: 0x%x onion 0x%x garlic 0x%x work 0x%x", static_cast<unsigned>(result),
         static_cast<unsigned>(need.onionSize), static_cast<unsigned>(need.garlicSize),
         static_cast<unsigned>(need.workSize));
    if (result < 0) return fail("tracker memory", result);

    TrackerSetup setup = {};
    setup.size = sizeof(setup);
    setup.parallel = 1;
    setup.headsetPriority = setup.padPriority = setup.movePriority = setup.gunPriority = 256;
    setup.cores = 0x38;
    setup.calibration = query.calibration;
    setup.onion = TakeOnion(need.onionSize, need.onionAlign);
    setup.onionSize = need.onionSize;
    setup.onionAlign = need.onionAlign;
    setup.work = TakeOnion(need.workSize, need.workAlign);
    setup.workSize = need.workSize;
    setup.workAlign = need.workAlign;
    setup.garlic = TakeGarlic(need.garlicSize, need.garlicAlign);
    setup.garlicSize = need.garlicSize;
    setup.garlicAlign = need.garlicAlign;
    if (setup.onion == nullptr || setup.work == nullptr || setup.garlic == nullptr) {
        return fail("tracker memory", config::kErrNotEnoughMemory);
    }
    setup.computePipe = 4;
    setup.computeQueue = 4;
    PickComputeQueue(setup.computePipe, setup.computeQueue);

    Step("starting head tracking");
    Calling("sceVrTrackerInit");
    result = t_init(&setup);
    Logf("tracker start on pipe %u queue %u: 0x%x", static_cast<unsigned>(setup.computePipe),
         static_cast<unsigned>(setup.computeQueue), static_cast<unsigned>(result));
    if (result < 0) return fail("tracker start", result);
    g_initialized = true;
    Calling("sceVrTrackerRegisterDevice");
    result = t_register(kHeadset, headset);
    Logf("tracker headset: 0x%x", static_cast<unsigned>(result));
    if (result < 0) return fail("tracker headset", result);
    g_registered = true;

    __atomic_store_n(&g_threadState, 1, __ATOMIC_RELEASE);
    if (!StartThread(&TrackThread, "gta5psvr_track", 256 * 1024, config::kTrackerPriority)) {
        g_threadState = 0;
        return fail("tracker thread", config::kErrNoThread);
    }
    return true;
}

void StopTracker() {
    int running = 1;
    if (__atomic_compare_exchange_n(&g_threadState, &running, 2, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < 1000 && __atomic_load_n(&g_threadState, __ATOMIC_ACQUIRE) != 0; ++i) sceKernelUsleep(2000);
    }
    if (g_registered) (void)t_unregister(g_headset);
    if (g_initialized) Logf("tracker stopped: 0x%x", static_cast<unsigned>(t_term()));
    g_registered = g_initialized = false;
    if (g_camera >= 0) {
        if (c_stop != nullptr) (void)c_stop(g_camera);
        if (c_close != nullptr) (void)c_close(g_camera);
        g_camera = -1;
    }
    Guard guard(g_poseLock);
    g_pose = HeadPose{};
}

void UpdateHead() {
    if (!g_registered) return;
    alignas(16) static uint8_t room[16384];  // the real struct has 0x5f0 bytes
    ResultQuery query = {};
    query.size = sizeof(query);
    query.handle = g_headset;
    (void)t_getTime(&query.timeUs);
    memset(room, 0, sizeof(TrackerResult));
    const int32_t error = t_getResult(&query, room);
    if (error != g_lastError) {
        Logf("tracker result: 0x%x", static_cast<unsigned>(error));
        g_lastError = error;
    }
    if (error < 0) return;

    TrackerResult result;
    memcpy(&result, room, sizeof(result));
    const uint32_t status = result.status | result.positionQuality << 8 | result.orientationQuality << 16;
    if (status != g_lastStatus) {
        Logf("tracker: status %u, position %u, orientation %u", static_cast<unsigned>(result.status),
             static_cast<unsigned>(result.positionQuality), static_cast<unsigned>(result.orientationQuality));
        g_lastStatus = status;
    }
    // A pose means nothing before the camera has seen the headset once. If it never does, the headset's own sensors
    // still give a usable orientation, which is all the picture needs.
    if (result.status == 1 && result.positionQuality >= 6) g_seen = true;
    const bool blind = sceKernelGetProcessTime() - g_startedUs > config::kCameraPatienceUs;

    HeadPose pose;
    pose.rotation = {result.rotation[0], result.rotation[1], result.rotation[2], result.rotation[3]};
    pose.timeUs = result.timestamp;
    pose.valid = (g_seen || blind) && result.orientationQuality != 0 && IsRotation(pose.rotation);
    Guard guard(g_poseLock);
    if (pose.valid || !g_pose.valid) g_pose = pose;  // through a gap, the last one stands
}

HeadPose NewestHead() {
    Guard guard(g_poseLock);
    return g_pose;
}

}  // namespace gvr::orbis
