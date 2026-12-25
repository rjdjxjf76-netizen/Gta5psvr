#include "console.hpp"

#include <orbis/libkernel.h>
#include <stddef.h>
#include <string.h>

#include "config.hpp"
#include "io.hpp"
#include "kernel.hpp"
#include "progress.hpp"
#include "sdk_version.hpp"
#include "system_libs.hpp"

namespace gvr::orbis {

namespace {

hmd::Api g_hmd;
int32_t g_hmdModule = -1;
bool g_hmdUsable = false;
bool g_hmdOurs = false;
int32_t g_headsetCode = kNotCalled;

// shadPS4 OrbisSystemServiceStatus. Only read: receiving system events would steal them from the game.
struct SystemStatus {
    int32_t eventCount;
    uint8_t uiOverlaid;
    uint8_t inBackground;
    uint8_t rest[506];  // the real struct has about 130 bytes here
};
static_assert(sizeof(SystemStatus) == 512);

int32_t (*g_getSystemStatus)(SystemStatus* status) = nullptr;
bool (*g_dialogIsUsed)() = nullptr;
ConnectHost g_host;

bool ReadSystemStatus(SystemStatus& status) {
    if (g_getSystemStatus == nullptr) return false;
    memset(&status, 0, sizeof(status));
    return g_getSystemStatus(&status) >= 0;
}

Answer DialogInUse() {
    if (g_dialogIsUsed == nullptr) return Answer::Unknown;
    return g_dialogIsUsed() ? Answer::Yes : Answer::No;
}

Answer InBackground() {
    SystemStatus status;
    if (!ReadSystemStatus(status)) return Answer::Unknown;
    return status.inBackground != 0 ? Answer::Yes : Answer::No;
}

Answer OverlayShown() {
    SystemStatus status;
    if (!ReadSystemStatus(status)) return Answer::Unknown;
    return status.uiOverlaid != 0 ? Answer::Yes : Answer::No;
}

uint64_t NowUs() { return sceKernelGetProcessTime(); }

void LogLine(const char* line) { Logf("%s", line); }

// Optional kernel functions are looked up, not linked: linking one that a firmware keeps elsewhere would stop the
// whole plugin from loading.
template <class Fn>
void ResolveKernel(const char* name, Fn& out) {
    Resolve(KernelModule(), name, out);
}

bool EnoughMemoryForDialogs() {
    int32_t (*getAvailable)(size_t* bytes) = nullptr;
    ResolveKernel("sceKernelAvailableFlexibleMemorySize", getAvailable);
    size_t available = 0;
    if (getAvailable == nullptr || getAvailable(&available) < 0) return true;  // unknown, so no reason to hold back
    Logf("free flexible memory: %zu KB", available / 1024);
    return available >= config::kMinFlexibleMemory;
}

}  // namespace

bool StartHeadsetLibrary() {
    Step("loading libSceHmd");
    const NewSdkForThisThread asNewApp;
    const int32_t module = LoadSystemLibrary("libSceHmd", config::kSysmoduleHmd);
    if (module < 0) {
        g_headsetCode = module;
        return false;
    }
    g_hmdModule = module;
    ShowNewSdkTo("libSceHmd");
    Resolve(module, "sceHmdInitialize", g_hmd.initialize);
    Resolve(module, "sceHmdInitialize315", g_hmd.initialize315);
    Resolve(module, "sceHmdTerminate", g_hmd.terminate);
    Resolve(module, "sceHmdOpen", g_hmd.open);
    Resolve(module, "sceHmdClose", g_hmd.close);
    Resolve(module, "sceHmdGetDeviceInformation", g_hmd.getInfo);
    Resolve(module, "sceHmdGetDeviceInformationByHandle", g_hmd.getInfoByHandle);
    Resolve(module, "sceHmdGetFieldOfView", g_hmd.getFov);
    if (!HasRequiredFunctions(g_hmd)) return false;

    Step("starting libSceHmd");
    const auto start = [](hmd::InitializeFn init, const char* name) {
        if (g_hmdUsable || init == nullptr) return;
        hmd::InitializeParam param = {};
        const int32_t result = init(&param);
        Logf("%s: 0x%x", name, static_cast<unsigned>(result));
        g_headsetCode = result;
        g_hmdOurs = result == 0;
        g_hmdUsable = g_hmdOurs || result == hmd::kErrAlreadyInitialized;
    };
    start(g_hmd.initialize, "sceHmdInitialize");
    start(g_hmd.initialize315, "sceHmdInitialize315");
    return g_hmdUsable;
}

void StopHeadsetLibrary() {
    if (g_hmdOurs && g_hmd.terminate != nullptr) {
        Logf("sceHmdTerminate: 0x%x", static_cast<unsigned>(g_hmd.terminate()));
    }
    g_hmdOurs = false;
    g_hmdUsable = false;
}

const hmd::Api& HeadsetApi() { return g_hmd; }
int32_t HeadsetModule() { return g_hmdModule; }

Headset ReadHeadset() {
    if (!g_hmdUsable) return Headset::Unknown;
    uint8_t buffer[hmd::kInfoBufferSize];
    memset(buffer, hmd::kInfoFill, sizeof(buffer));
    const int32_t result = g_hmd.getInfo(buffer);
    const DeviceInfo info = DecodeDeviceInfo(buffer, sizeof(buffer), result);
    const int32_t code = result != 0 ? result : static_cast<int32_t>(info.status);
    if (code != g_headsetCode) {
        g_headsetCode = code;
        Logf("headset: result=0x%x status=%u panel=%ux%u written=%zu", static_cast<unsigned>(result),
             static_cast<unsigned>(info.status), static_cast<unsigned>(info.width), static_cast<unsigned>(info.height),
             info.bytesWritten);
    }
    return HeadsetFromInfo(info);
}

int32_t ReadHeadsetCode() { return g_headsetCode; }

void StartDialogLibraries() {
    g_host.headset = &ReadHeadset;
    g_host.headsetCode = &ReadHeadsetCode;
    g_host.dialogInUse = &DialogInUse;
    g_host.inBackground = &InBackground;
    g_host.overlayShown = &OverlayShown;
    g_host.nowUs = &NowUs;
    g_host.sleepUs = &SleepUs;
    g_host.step = &Step;
    g_host.alive = &Alive;
    g_host.log = &LogLine;

    Step("loading libSceSystemService");
    Resolve(LoadSystemLibrary("libSceSystemService", config::kSysmoduleNone), "sceSystemServiceGetStatus",
            g_getSystemStatus);

    Step("loading the dialog libraries");
    const int32_t common = LoadSystemLibrary("libSceCommonDialog", config::kSysmoduleCommonDialog);
    const int32_t setup = LoadSystemLibrary("libSceHmdSetupDialog", config::kSysmoduleHmdSetupDialog);
    const int32_t message = LoadSystemLibrary("libSceMsgDialog", config::kSysmoduleMessageDialog);
    if (!EnoughMemoryForDialogs()) {
        Logf("too little free memory for a system dialog, using popups only");
        return;
    }

    Resolve(common, "sceCommonDialogIsUsed", g_dialogIsUsed);
    int32_t (*commonInitialize)() = nullptr;
    Resolve(common, "sceCommonDialogInitialize", commonInitialize);
    if (commonInitialize != nullptr) {
        Step("starting the system dialogs");
        const int32_t result = commonInitialize();
        Logf("sceCommonDialogInitialize: 0x%x%s", static_cast<unsigned>(result),
             result == dialog::kErrAlreadySystemInitialized ? " (the game did it already)" : "");
    }

    SetupDialogApi& s = g_host.setup;
    Resolve(setup, "sceHmdSetupDialogInitialize", s.initialize);
    Resolve(setup, "sceHmdSetupDialogOpen", s.open);
    Resolve(setup, "sceHmdSetupDialogUpdateStatus", s.updateStatus);
    Resolve(setup, "sceHmdSetupDialogGetResult", s.getResult);
    Resolve(setup, "sceHmdSetupDialogClose", s.close);
    Resolve(setup, "sceHmdSetupDialogTerminate", s.terminate);

    MessageDialogApi& m = g_host.message;
    Resolve(message, "sceMsgDialogInitialize", m.initialize);
    Resolve(message, "sceMsgDialogOpen", m.open);
    Resolve(message, "sceMsgDialogUpdateStatus", m.updateStatus);
    Resolve(message, "sceMsgDialogGetResult", m.getResult);
    Resolve(message, "sceMsgDialogClose", m.close);
    Resolve(message, "sceMsgDialogTerminate", m.terminate);
}

const ConnectHost& Host() { return g_host; }

int32_t InitialUser() {
    Step("loading libSceUserService");
    const int32_t module = LoadSystemLibrary("libSceUserService", config::kSysmoduleNone);
    int32_t (*getInitialUser)(int32_t* userId) = nullptr;
    Resolve(module, "sceUserServiceGetInitialUser", getInitialUser);
    if (getInitialUser == nullptr) return -1;
    for (int attempt = 0; attempt < config::kUserAttempts; ++attempt) {
        Step("asking for the signed-in user");
        int32_t userId = -1;
        const int32_t result = getInitialUser(&userId);
        Logf("signed-in user: 0x%x (0x%x)", static_cast<unsigned>(userId), static_cast<unsigned>(result));
        if (result >= 0) return userId;
        if (!SleepSeconds(config::kUserRetrySeconds)) break;
    }
    return -1;
}

void LogSystem() {
    // OpenOrbis OrbisKernelSwVersion
    struct SoftwareVersion {
        uint64_t size;
        char text[28];
        uint32_t version;
    };
    int32_t (*getSoftwareVersion)(SoftwareVersion*) = nullptr;
    int32_t (*getSdkVersion)(int32_t*) = nullptr;
    ResolveKernel("sceKernelGetSystemSwVersion", getSoftwareVersion);
    ResolveKernel("sceKernelGetCompiledSdkVersion", getSdkVersion);

    union {
        SoftwareVersion software;
        uint8_t room[256];
    };
    memset(room, 0, sizeof(room));
    software.size = sizeof(software);
    if (getSoftwareVersion != nullptr && getSoftwareVersion(&software) >= 0) {
        software.text[sizeof(software.text) - 1] = '\0';
        Logf("firmware: %s (0x%x)", software.text, static_cast<unsigned>(software.version));
    }
    int32_t sdk = 0;
    if (getSdkVersion != nullptr && getSdkVersion(&sdk) >= 0) Logf("game SDK: 0x%x", static_cast<unsigned>(sdk));
}

}  // namespace gvr::orbis
