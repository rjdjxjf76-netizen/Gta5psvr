// gta5psvr: shows the "connect your PlayStation VR" screen when GTA V starts, then opens the headset.
// It hooks and patches nothing and reads no game memory. It does not draw in the headset yet.

#include <orbis/libkernel.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "GoldHEN.h"

#include "config.hpp"
#include "connect_screen.hpp"
#include "console.hpp"
#include "io.hpp"
#include "probe.hpp"
#include "progress.hpp"
#include "step_watch.hpp"

#define GVR_PUBLIC __attribute__((visibility("default")))
#define GVR_HIDDEN __attribute__((weak)) __attribute__((visibility("hidden")))

extern "C" {
GVR_PUBLIC const char* g_pluginName = "gta5psvr";
GVR_PUBLIC const char* g_pluginDesc = "GTA V PSVR connect screen";
GVR_PUBLIC const char* g_pluginAuth = "kole";
GVR_PUBLIC uint32_t g_pluginVersion = 0x00000005;  // 0.05

GVR_PUBLIC int32_t plugin_load(int32_t argc, const char* argv[]);
GVR_PUBLIC int32_t plugin_unload(int32_t argc, const char* argv[]);

GVR_HIDDEN int32_t module_start(int64_t, const void*) { return 0; }
GVR_HIDDEN int32_t module_stop(int64_t, const void*) { return 0; }
}

namespace {

using namespace gvr::orbis;
namespace config = gvr::config;

int g_loaded = 0;
int g_done = 0;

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

void LogProbe(const gvr::ProbeReport& report) {
    char init[16], init315[16], open[16], close[16], fov[16];
    gvr::FormatCode(report.initResult, init, sizeof(init));
    gvr::FormatCode(report.init315Result, init315, sizeof(init315));
    gvr::FormatCode(report.openResult, open, sizeof(open));
    gvr::FormatCode(report.closeResult, close, sizeof(close));
    gvr::FormatCode(report.fovResult, fov, sizeof(fov));
    Logf("init=%s init315=%s open=%s close=%s fov=%s", init, init315, open, close, fov);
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
        Logf("sys_sdk_proc_info failed: 0x%x, going on anyway", static_cast<unsigned>(result));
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

// A box if the system allows one, a popup otherwise.
void Tell(const char* text) {
    Logf("telling: %s", text);
    if (!gvr::ShowNotice(Host(), text)) Notify(text);
}

void OpenHeadset(int32_t userId) {
    gvr::ProbeReport report;
    for (int attempt = 1; attempt <= config::kOpenHeadsetAttempts; ++attempt) {
        Step("opening the headset");
        report = gvr::RunHmdProbe(HeadsetApi(), userId);
        LogProbe(report);
        if (gvr::HeadsetReady(report) || !report.apiComplete) break;
        if (attempt < config::kOpenHeadsetAttempts && !SleepSeconds(config::kOpenHeadsetRetrySeconds)) return;
    }
    char summary[160];
    gvr::FormatSummary(report, summary, sizeof(summary));
    Logf("%s", summary);
    if (gvr::HeadsetReady(report)) {
        Tell("PlayStation VR connected and ready!\n\n"
             "This build only connects the headset. The game is not shown in VR yet.");
        return;
    }
    char text[256];
    snprintf(text, sizeof(text), "PlayStation VR was found, but GTA V could not open it.\n\n%s", summary);
    Tell(text);
}

// Shows a popup, since no screen can be shown right now, and waits a while. true = the headset turned up.
bool RemindByPopup(const gvr::ConnectReport& report) {
    char official[16], message[16], text[200];
    gvr::FormatCode(report.officialError, official, sizeof(official));
    gvr::FormatCode(report.messageError, message, sizeof(message));
    snprintf(text, sizeof(text), "gta5psvr: connect your PS VR and turn it on (screens refused: %s / %s)", official,
             message);
    Notify(text);
    Step("waiting for the headset");
    for (uint32_t second = 0; second < config::kSecondsBetweenRounds; ++second) {
        if (ReadHeadset() == gvr::Headset::Ready) return true;
        if (!SleepSeconds(1)) return false;
        Alive();
    }
    return false;
}

gvr::ConnectOutcome Connect(int32_t userId) {
    for (int round = 1;; ++round) {
        const gvr::ConnectReport report = gvr::RunConnectScreen(Host(), userId);
        char official[16], message[16];
        gvr::FormatCode(report.officialError, official, sizeof(official));
        gvr::FormatCode(report.messageError, message, sizeof(message));
        Logf("connect screen, round %d: outcome=%d Sony's shown %d times (%s), ours %d times (%s)", round,
             static_cast<int>(report.outcome), report.officialShown, official, report.messageShown, message);
        if (report.outcome != gvr::ConnectOutcome::NoScreen) return report.outcome;
        if (RemindByPopup(report)) return gvr::ConnectOutcome::Connected;
        if (round >= config::kScreenRounds) return gvr::ConnectOutcome::NoScreen;
    }
}

void Run() {
    Step("identifying the game");
    if (!CheckRunningGame()) return;
    LogSystem();

    const int32_t userId = InitialUser();
    const bool readable = StartHeadsetLibrary();
    Logf("headset state can be read: %s", readable ? "yes" : "no");
    StartDialogLibraries();

    switch (Connect(userId)) {
        case gvr::ConnectOutcome::Connected:
            OpenHeadset(userId);
            break;
        case gvr::ConnectOutcome::PlayWithoutVr:
            Notify("gta5psvr: playing without VR. Restart GTA V to see the connect screen again");
            break;
        case gvr::ConnectOutcome::NoScreen:
        case gvr::ConnectOutcome::Stopped:
            break;
    }
    StopHeadsetLibrary();
    Logf("finished");
}

void* MainThread(void*) {
    Step("waiting for the game to boot");
    if (SleepSeconds(config::kAliveSeconds)) {
        Notify("gta5psvr: opening the PS VR connect screen");
        if (SleepSeconds(config::kBootGraceSeconds)) Run();
    }
    __atomic_store_n(&g_done, 1, __ATOMIC_RELEASE);
    scePthreadExit(nullptr);
    return nullptr;
}

// Says on screen where the main thread is stuck, since a blocked system call cannot report itself.
void* WatchThread(void*) {
    gvr::StepWatch watch(config::kStuckAfterUs);
    while (__atomic_load_n(&g_done, __ATOMIC_ACQUIRE) == 0 && SleepSeconds(1)) {
        if (!watch.Update(StepNumber(), sceKernelGetProcessTime())) continue;
        char text[160];
        snprintf(text, sizeof(text), "gta5psvr: STUCK while %s", StepName());
        Notify(text);
        Logf("%s", text);
    }
    scePthreadExit(nullptr);
    return nullptr;
}

bool StartThread(void* (*entry)(void*), const char* name, size_t stackBytes) {
    OrbisPthreadAttr attr;
    const bool haveAttr = scePthreadAttrInit(&attr) == 0;
    if (haveAttr) {
        (void)scePthreadAttrSetstacksize(&attr, stackBytes);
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
    Logf("==== gta5psvr 0.05: plugin_load reached ====");  // proof of loading, even if the popup is missed

    (void)StartThread(&WatchThread, "gta5psvr_watch", 128 * 1024);  // the rest still runs without it
    // Sony's dialog and headset code runs on this one, so it gets a roomy stack.
    if (!StartThread(&MainThread, "gta5psvr_main", 512 * 1024)) {
        Notify("gta5psvr: could not start its thread");
        return -1;
    }
    return 0;
}

int32_t plugin_unload(int32_t, const char*[]) {
    RequestStop();
    return 0;
}
