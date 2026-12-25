// gta5psvr, milestone 1: ask the console whether GTA V's process is allowed to talk to the PSVR headset.
// It hooks and patches nothing and reads no game memory. It does not draw in the headset.

#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "GoldHEN.h"

#include "config.hpp"
#include "io.hpp"
#include "probe.hpp"

#define GVR_PUBLIC __attribute__((visibility("default")))
#define GVR_HIDDEN __attribute__((weak)) __attribute__((visibility("hidden")))

extern "C" {
GVR_PUBLIC const char* g_pluginName = "gta5psvr";
GVR_PUBLIC const char* g_pluginDesc = "GTA V PSVR headset probe";
GVR_PUBLIC const char* g_pluginAuth = "gta5psvr";
GVR_PUBLIC uint32_t g_pluginVersion = 0x00000001;  // 0.01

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

// false = not our game, or the target could not be identified.
bool CheckRunningGame() {
    proc_info process;
    memset(&process, 0, sizeof(process));
    const int result = sys_sdk_proc_info(&process);
    if (result != 0) {
        Logf("sys_sdk_proc_info failed: 0x%x", static_cast<unsigned>(result));
        Notify("gta5psvr: cannot identify the running game, doing nothing");
        return false;
    }
    process.titleid[sizeof(process.titleid) - 1] = '\0';
    process.version[sizeof(process.version) - 1] = '\0';
    Logf("title=%s version=%s", process.titleid, process.version);

    switch (gvr::CheckTarget(process.titleid, process.version)) {
        case gvr::TargetCheck::Ok:
            return true;
        case gvr::TargetCheck::OtherVersion:
            // Nothing here depends on game code, so the probe is still meaningful.
            Notify("gta5psvr: not game version 01.00, probing anyway");
            return true;
        case gvr::TargetCheck::WrongTitle:
            break;
    }
    Notify("gta5psvr: not CUSA00419, doing nothing");
    return false;
}

void Probe() {
    Logf("---- gta5psvr 0.01 probe ----");
    if (!CheckRunningGame()) return;

    int32_t userId = -1;
    const int32_t userResult = static_cast<int32_t>(sceUserServiceGetInitialUser(&userId));
    Logf("initial user: 0x%x result=0x%x", static_cast<unsigned>(userId), static_cast<unsigned>(userResult));
    if (userResult < 0) {
        Notify("gta5psvr: no initial user, cannot open the headset");
        return;
    }

    const int32_t hmdLoad = static_cast<int32_t>(
        sceSysmoduleLoadModule(static_cast<OrbisSysModule>(config::kSysmoduleHmd)));
    const int32_t trackerLoad = static_cast<int32_t>(
        sceSysmoduleLoadModule(static_cast<OrbisSysModule>(config::kSysmoduleVrTracker)));
    const int32_t module = LoadSystemLibrary("libSceHmd.sprx");
    Logf("sysmodule HMD=0x%x VrTracker=0x%x libSceHmd handle=0x%x", static_cast<unsigned>(hmdLoad),
         static_cast<unsigned>(trackerLoad), static_cast<unsigned>(module));

    char text[200];
    snprintf(text, sizeof(text), "gta5psvr: load hmd=0x%x tracker=0x%x module=0x%x", static_cast<unsigned>(hmdLoad),
             static_cast<unsigned>(trackerLoad), static_cast<unsigned>(module));
    Notify(text);
    if (module < 0) return;

    const gvr::hmd::Api api = ResolveHmd(module);
    for (int attempt = 1; attempt <= config::kProbeAttempts; ++attempt) {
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
    if (SleepSeconds(config::kBootGraceSeconds)) Probe();
    scePthreadExit(nullptr);
    return nullptr;
}

}  // namespace

int32_t plugin_load(int32_t, const char*[]) {
    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_loaded, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;

    Notify("gta5psvr: loaded, headset probe in 30 s");

    OrbisPthreadAttr attr;
    const bool haveAttr = scePthreadAttrInit(&attr) == 0;
    if (haveAttr) (void)scePthreadAttrSetstacksize(&attr, 256 * 1024);
    OrbisPthread thread;
    const int result = scePthreadCreate(&thread, haveAttr ? &attr : nullptr, &ProbeThread, nullptr, "gta5psvr_probe");
    if (haveAttr) (void)scePthreadAttrDestroy(&attr);
    if (result != 0) {
        Notify("gta5psvr: could not start the probe thread");
        return -1;
    }
    return 0;
}

int32_t plugin_unload(int32_t, const char*[]) {
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    return 0;
}
