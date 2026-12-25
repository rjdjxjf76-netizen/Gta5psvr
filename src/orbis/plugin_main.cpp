// gta5psvr, milestone 1: ask the console whether GTA V's process is allowed to talk to the PSVR headset.
// It hooks and patches nothing and reads no game memory. It does not draw in the headset.

#include <orbis/libkernel.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "GoldHEN.h"

#include "config.hpp"
#include "io.hpp"
#include "probe.hpp"
#include "step_watch.hpp"

#define GVR_PUBLIC __attribute__((visibility("default")))
#define GVR_HIDDEN __attribute__((weak)) __attribute__((visibility("hidden")))

extern "C" {
GVR_PUBLIC const char* g_pluginName = "gta5psvr";
GVR_PUBLIC const char* g_pluginDesc = "GTA V PSVR headset probe";
GVR_PUBLIC const char* g_pluginAuth = "gta5psvr";
GVR_PUBLIC uint32_t g_pluginVersion = 0x00000004;  // 0.04

GVR_PUBLIC int32_t plugin_load(int32_t argc, const char* argv[]);
GVR_PUBLIC int32_t plugin_unload(int32_t argc, const char* argv[]);

GVR_HIDDEN int32_t module_start(int64_t, const void*) { return 0; }
GVR_HIDDEN int32_t module_stop(int64_t, const void*) { return 0; }
}

namespace {

using gvr::orbis::Logf;
using gvr::orbis::Notify;
namespace config = gvr::config;

int g_stop = 0;
int g_loaded = 0;

// What the probe thread is doing now, read by the watchdog thread.
uint32_t g_stepNumber = 0;
const char* g_stepName = "starting its thread";
int g_probeDone = 0;

// Call before anything that could block. `name` must be a string literal.
void Step(const char* name) {
    __atomic_store_n(&g_stepName, name, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_stepNumber, 1, __ATOMIC_ACQ_REL);
    Logf("step: %s", name);
}

// false = plugin_unload asked us to stop.
bool SleepSeconds(uint32_t seconds) {
    for (uint32_t i = 0; i < seconds * 10; ++i) {
        if (__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE) != 0) return false;
        sceKernelUsleep(100'000);
    }
    return __atomic_load_n(&g_stop, __ATOMIC_ACQUIRE) == 0;
}

int32_t LoadSystemLibrary(const char* file) {
    const char* const word = sceKernelGetFsSandboxRandomWord();
    if (word == nullptr) return -1;
    char path[256];
    snprintf(path, sizeof(path), "/%s/common/lib/%s", word, file);
    return static_cast<int32_t>(sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, nullptr));
}

template <class Fn>
void Resolve(int32_t module, const char* name, Fn& out) {
    void* address = nullptr;
    const int32_t result = static_cast<int32_t>(sceKernelDlsym(module, name, &address));
    out = result >= 0 ? reinterpret_cast<Fn>(address) : nullptr;
    Logf("  %s = %p (dlsym 0x%x)", name, address, static_cast<unsigned>(result));
}

gvr::hmd::Api ResolveHmd(int32_t module) {
    gvr::hmd::Api api;
    Resolve(module, "sceHmdInitialize", api.initialize);
    Resolve(module, "sceHmdInitialize315", api.initialize315);
    Resolve(module, "sceHmdTerminate", api.terminate);
    Resolve(module, "sceHmdOpen", api.open);
    Resolve(module, "sceHmdClose", api.close);
    Resolve(module, "sceHmdGetDeviceInformation", api.getInfo);
    Resolve(module, "sceHmdGetDeviceInformationByHandle", api.getInfoByHandle);
    Resolve(module, "sceHmdGetFieldOfView", api.getFov);
    return api;
}

void LogInfo(const char* label, const gvr::DeviceInfo& info) {
    char code[16];
    gvr::FormatCode(info.result, code, sizeof(code));
    Logf("%s: result=%s valid=%d bytesWritten=%zu status=%u user=0x%x panel=%ux%u latency90=%u latency120=%u mount=%u",
         label, code, info.valid ? 1 : 0, info.bytesWritten, static_cast<unsigned>(info.status),
         static_cast<unsigned>(info.userId), static_cast<unsigned>(info.width), static_cast<unsigned>(info.height),
         static_cast<unsigned>(info.latency90), static_cast<unsigned>(info.latency120),
         static_cast<unsigned>(info.hmuMount));

    char hex[sizeof(info.raw) * 3 + 1] = {};
    for (size_t i = 0; i < sizeof(info.raw); ++i) snprintf(hex + i * 3, 4, "%02x ", info.raw[i]);
    Logf("%s raw: %s", label, hex);
}

void LogReport(const gvr::ProbeReport& report) {
    char init[16], init315[16], open[16], close[16], terminate[16], fov[16];
    gvr::FormatCode(report.initResult, init, sizeof(init));
    gvr::FormatCode(report.init315Result, init315, sizeof(init315));
    gvr::FormatCode(report.openResult, open, sizeof(open));
    gvr::FormatCode(report.closeResult, close, sizeof(close));
    gvr::FormatCode(report.terminateResult, terminate, sizeof(terminate));
    gvr::FormatCode(report.fovResult, fov, sizeof(fov));
    Logf("init=%s init315=%s open=%s close=%s terminate=%s fov=%s", init, init315, open, close, terminate, fov);
    LogInfo("info", report.info);
    LogInfo("infoByHandle", report.handleInfo);
    if (report.fovValid) {
        Logf("fov tangents: out=%f in=%f top=%f bottom=%f", report.fov.tanOut, report.fov.tanIn, report.fov.tanTop,
             report.fov.tanBottom);
    }
}

// false = some other game. Logs the title and version either way.
bool CheckRunningGame() {
    // Room to spare in case the running GoldHEN fills in a longer struct than this SDK declares.
    union {
        proc_info process;
        uint8_t room[1024];
    };
    memset(room, 0, sizeof(room));
    const int result = sys_sdk_proc_info(&process);
    if (result != 0) {
        // Nothing here depends on game code, so an unidentified game is no reason to stop.
        Logf("sys_sdk_proc_info failed: 0x%x, probing anyway", static_cast<unsigned>(result));
        return true;
    }
    // Copied out because the SDK struct is packed and its strings may fill their arrays.
    char title[sizeof(process.titleid) + 1] = {};
    char version[sizeof(process.version) + 1] = {};
    memcpy(title, process.titleid, sizeof(process.titleid));
    memcpy(version, process.version, sizeof(process.version));
    Logf("title=%s version=%s", title, version);
    if (gvr::IsSupportedTitle(title)) return true;

    char text[96];
    snprintf(text, sizeof(text), "gta5psvr: %s is not a GTA V title ID I know, doing nothing", title);
    Notify(text);
    return false;
}

// These two libraries are resolved at run time, not linked: a missing link-time dependency would make GoldHEN's
// loader drop the whole plugin silently.
using GetInitialUserFn = int32_t (*)(int32_t* userId);
using LoadSysmoduleFn = int32_t (*)(uint16_t id);

int32_t GetInitialUser(int32_t& userId) {
    const int32_t module = LoadSystemLibrary("libSceUserService.sprx");
    Logf("libSceUserService handle=0x%x", static_cast<unsigned>(module));
    if (module < 0) return module;
    GetInitialUserFn getInitialUser = nullptr;
    Resolve(module, "sceUserServiceGetInitialUser", getInitialUser);
    if (getInitialUser == nullptr) return -1;
    int32_t result = -1;
    for (int attempt = 0; attempt < config::kUserAttempts; ++attempt) {
        Step("asking for the signed-in user");
        result = getInitialUser(&userId);
        if (result >= 0 || !SleepSeconds(config::kUserRetrySeconds)) break;
    }
    return result;
}

// Direct load first; the sysmodule service only if that is refused.
int32_t LoadHmdLibrary() {
    Step("loading libSceHmd");
    int32_t module = LoadSystemLibrary("libSceHmd.sprx");
    Logf("libSceHmd direct load: 0x%x", static_cast<unsigned>(module));
    if (module >= 0) return module;

    Step("loading libSceSysmodule");
    const int32_t sysmodule = LoadSystemLibrary("libSceSysmodule.sprx");
    Logf("libSceSysmodule handle=0x%x", static_cast<unsigned>(sysmodule));
    if (sysmodule < 0) return module;
    LoadSysmoduleFn loadModule = nullptr;
    Resolve(sysmodule, "sceSysmoduleLoadModule", loadModule);
    if (loadModule == nullptr) return module;

    Step("loading libSceHmd through sysmodule");
    const int32_t result = loadModule(config::kSysmoduleHmd);
    module = LoadSystemLibrary("libSceHmd.sprx");
    Logf("sysmodule HMD=0x%x, libSceHmd again: 0x%x", static_cast<unsigned>(result), static_cast<unsigned>(module));
    return module;
}

void Probe() {
    char text[200];
    Step("identifying the game");
    if (!CheckRunningGame()) return;

    Step("loading libSceUserService");
    int32_t userId = -1;
    const int32_t userResult = GetInitialUser(userId);
    Logf("initial user: 0x%x result=0x%x", static_cast<unsigned>(userId), static_cast<unsigned>(userResult));
    if (userResult < 0) {
        snprintf(text, sizeof(text), "gta5psvr: no signed-in user (0x%x), cannot open the headset",
                 static_cast<unsigned>(userResult));
        Notify(text);
        return;
    }

    Notify("gta5psvr [2]: loading the headset library");
    const int32_t module = LoadHmdLibrary();
    if (module < 0) {
        snprintf(text, sizeof(text), "gta5psvr: HEADSET LIBRARY REFUSED 0x%x", static_cast<unsigned>(module));
        Notify(text);
        return;
    }
    Notify("gta5psvr [3]: library loaded, asking the headset");

    const gvr::hmd::Api api = ResolveHmd(module);
    for (int attempt = 1; attempt <= config::kProbeAttempts; ++attempt) {
        Step("talking to the headset");
        Logf("attempt %d of %d", attempt, config::kProbeAttempts);
        const gvr::ProbeReport report = gvr::RunHmdProbe(api, userId);
        LogReport(report);
        gvr::FormatSummary(report, text, sizeof(text));
        Logf("%s", text);
        Notify(text);
        if (gvr::HeadsetReady(report) || !report.apiComplete) break;
        if (attempt < config::kProbeAttempts && !SleepSeconds(config::kProbeRetrySeconds)) return;
    }
    Logf("probe finished");
}

void* ProbeThread(void*) {
    Step("waiting for the game to boot");
    if (SleepSeconds(config::kAliveSeconds)) {
        Notify("gta5psvr [1]: headset test starts in 15 s");
        if (SleepSeconds(config::kBootGraceSeconds)) Probe();
    }
    __atomic_store_n(&g_probeDone, 1, __ATOMIC_RELEASE);
    scePthreadExit(nullptr);
    return nullptr;
}

// Says on screen where the probe is stuck, since a blocked system call cannot report itself.
void* WatchThread(void*) {
    gvr::StepWatch watch(config::kStuckAfterUs);
    while (__atomic_load_n(&g_probeDone, __ATOMIC_ACQUIRE) == 0 && SleepSeconds(1)) {
        if (!watch.Update(__atomic_load_n(&g_stepNumber, __ATOMIC_ACQUIRE), sceKernelGetProcessTime())) continue;
        char text[160];
        snprintf(text, sizeof(text), "gta5psvr: STUCK while %s", __atomic_load_n(&g_stepName, __ATOMIC_ACQUIRE));
        Notify(text);
        Logf("%s", text);
    }
    scePthreadExit(nullptr);
    return nullptr;
}

bool StartThread(void* (*entry)(void*), const char* name) {
    OrbisPthreadAttr attr;
    const bool haveAttr = scePthreadAttrInit(&attr) == 0;
    if (haveAttr) {
        (void)scePthreadAttrSetstacksize(&attr, 256 * 1024);
        (void)scePthreadAttrSetaffinity(&attr, config::kThreadCores);
    }
    OrbisPthread thread;
    const int32_t result = scePthreadCreate(&thread, haveAttr ? &attr : nullptr, entry, nullptr, name);
    if (haveAttr) (void)scePthreadAttrDestroy(&attr);
    if (result != 0) {
        Logf("%s: scePthreadCreate failed 0x%x", name, static_cast<unsigned>(result));
        return false;
    }
    const int32_t priority = scePthreadSetprio(thread, config::kThreadPriority);
    Logf("%s started, set priority: 0x%x", name, static_cast<unsigned>(priority));
    return true;
}

}  // namespace

int32_t plugin_load(int32_t, const char*[]) {
    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_loaded, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;

    Notify("made by kole");
    Logf("==== gta5psvr 0.04: plugin_load reached ====");  // proof of loading, even if the popup is missed

    (void)StartThread(&WatchThread, "gta5psvr_watch");  // the probe still runs without it
    if (!StartThread(&ProbeThread, "gta5psvr_probe")) {
        Notify("gta5psvr: could not start the probe thread");
        return -1;
    }
    return 0;
}

int32_t plugin_unload(int32_t, const char*[]) {
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    return 0;
}
