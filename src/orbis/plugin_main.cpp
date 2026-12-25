// gta5psvr: shows the "connect your PlayStation VR" screen when GTA V starts, then plays the game in the headset.

#include <orbis/libkernel.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "GoldHEN.h"

#include "config.hpp"
#include "connect_screen.hpp"
#include "console.hpp"
#include "crash_guard.hpp"
#include "crash_handler.hpp"
#include "game_hooks.hpp"
#include "game_video.hpp"
#include "io.hpp"
#include "kernel.hpp"
#include "probe.hpp"
#include "progress.hpp"
#include "step_watch.hpp"
#include "vr_memory.hpp"
#include "vr_session.hpp"

#define GVR_PUBLIC __attribute__((visibility("default")))
#define GVR_HIDDEN __attribute__((weak)) __attribute__((visibility("hidden")))

extern "C" {
GVR_PUBLIC const char* g_pluginName = "gta5psvr";
GVR_PUBLIC const char* g_pluginDesc = "GTA V in PlayStation VR";
GVR_PUBLIC const char* g_pluginAuth = "kole";
GVR_PUBLIC uint32_t g_pluginVersion = 0x00000008;  // 0.08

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
LastRun g_lastRun;
LogTail g_logTail;
bool g_vrAllowed = false;  // false = safe mode: nothing of the game or the system is touched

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
    // On one line: a quoted log line must not look like one of this run's own when the log is read again.
    char flat[256];
    size_t length = 0;
    for (; text[length] != '\0' && length + 1 < sizeof(flat); ++length) flat[length] = text[length] == '\n' ? '|' : text[length];
    flat[length] = '\0';
    Logf("telling: %s", flat);
    if (!gvr::ShowNotice(Host(), text)) Notify(text);
}

// Opens the headset and keeps it open. < 0 = it did not work, and the player has been told.
int32_t OpenHeadset(int32_t userId) {
    const gvr::hmd::Api& api = HeadsetApi();
    if (gvr::HasRequiredFunctions(api)) {
        for (int attempt = 1; attempt <= config::kOpenHeadsetAttempts; ++attempt) {
            Step("opening the headset");
            const int32_t handle = api.open(userId, 0, 0, nullptr);
            Logf("headset handle: 0x%x", static_cast<unsigned>(handle));
            if (handle >= 0) return handle;
            if (attempt < config::kOpenHeadsetAttempts && !SleepSeconds(config::kOpenHeadsetRetrySeconds)) return -1;
        }
    }
    const gvr::ProbeReport report = gvr::RunHmdProbe(api, userId);
    LogProbe(report);
    char summary[160], text[256];
    gvr::FormatSummary(report, summary, sizeof(summary));
    snprintf(text, sizeof(text), "PlayStation VR was found, but GTA V could not open it.\n\n%s", summary);
    Tell(text);
    return -1;
}

void CloseHeadset(int32_t handle) {
    Logf("headset closed: 0x%x", static_cast<unsigned>(HeadsetApi().close(handle)));
}

// false = the plugin is being unloaded.
bool WaitForHeadset() {
    Step("waiting for the headset to come back");
    while (ReadHeadset() != gvr::Headset::Ready) {
        if (!SleepSeconds(1)) return false;
        Alive();
    }
    return SleepSeconds(1);
}

void PlayInVr(int32_t userId) {
    SessionOptions options;
    for (;;) {
        options.headset = OpenHeadset(userId);
        if (options.headset < 0) return;
        options.headsetModule = HeadsetModule();
        Notify("gta5psvr: starting the VR picture, put your headset on");

        Failure failure;
        const SessionEnd end = RunSession(options, failure);
        CloseHeadset(options.headset);
        if (end == SessionEnd::Failed) {
            char text[256];
            snprintf(text, sizeof(text),
                     "PlayStation VR is connected, but the VR picture did not start.\n\nFailed at: %s\nCode: 0x%08X",
                     failure.step, static_cast<unsigned>(failure.code));
            Tell(text);
            return;
        }
        if (end == SessionEnd::Stopped) return;
        Notify("gta5psvr: the headset is off, so GTA V is back on the TV. Turn it on to go back to VR");
        if (!WaitForHeadset()) return;
    }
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

// Safe mode only shows what the last VR attempt was doing. No headset, no hooks, no memory taken.
void ReportOnly() {
    LogSystem();
    char calls[96];
    Step("looking at the game's calls");
    ScanGameCalls(calls, sizeof(calls));
    const unsigned freeMegabytes = FreeDirectMegabytes();
    Logf("scan: %s, %u MB free", calls, freeMegabytes);
    StartDialogLibraries();

    const bool record = g_lastRun.stage != Stage::None;
    const bool crashed = record || g_logTail.found;
    char text[256];
    if (!crashed) {
        snprintf(text, sizeof(text), "gta5psvr 0.08: VR is off in this build.\n\nNo crash record was found.\n\n%s\nFree: %u MB",
                 calls, freeMegabytes);
    } else {
        snprintf(text, sizeof(text), "gta5psvr 0.08: VR is off after the crash.\nStage: %c\nStep: %.50s\n%.90s\n%.48s, %u MB",
                 static_cast<char>(g_lastRun.stage), record ? g_lastRun.step : g_logTail.step,
                 g_logTail.crash[0] != '\0' ? g_logTail.crash : g_logTail.line, calls, freeMegabytes);
    }
    Tell(text);
    for (int page = 0; g_logTail.found && page < 2; ++page) {
        const auto line = [&](int i) { return g_logTail.lines[(g_logTail.next + page * 4 + i) % LogTail::kLines]; };
        if (line(3)[0] == '\0') continue;
        snprintf(text, sizeof(text), "Last log lines %d/2\n%s\n%s\n%s\n%s", page + 1, line(0), line(1), line(2), line(3));
        Tell(text);
    }
    Logf("finished");
}

void Run() {
    LogSystem();

    const int32_t userId = InitialUser();
    const bool readable = StartHeadsetLibrary();
    Logf("headset state can be read: %s", readable ? "yes" : "no");
    StartDialogLibraries();

    switch (Connect(userId)) {
        case gvr::ConnectOutcome::Connected:
            PlayInVr(userId);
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
        Notify(g_vrAllowed ? "gta5psvr: opening the PS VR connect screen" : "gta5psvr: safe mode, VR is off");
        if (SleepSeconds(config::kBootGraceSeconds) && !g_vrAllowed) {
            ReportOnly();
        } else if (g_vrAllowed) {
            EnterStage(Stage::None);  // the game got through its start
            Run();
        }
    }
    __atomic_store_n(&g_done, 1, __ATOMIC_RELEASE);
    scePthreadExit(nullptr);
    return nullptr;
}

// Says on screen where the main thread is stuck, since a blocked system call cannot report itself.
void* WatchThread(void*) {
    gvr::StepWatch watch(config::kStuckAfterUs);
    uint32_t beats = 0;
    while (__atomic_load_n(&g_done, __ATOMIC_ACQUIRE) == 0 && SleepSeconds(1)) {
        // Tells a frozen game from a frozen headset or a sudden end: every second at first, then every minute.
        if (g_vrAllowed && (++beats < 90 || beats % 60 == 0)) {
            char flips[200], pictures[120];
            DescribeFlips(flips, sizeof(flips));
            DescribePictures(pictures, sizeof(pictures));
            Logf("beat: %s | %s | %s", flips, pictures, StepName());
        }
        if (!watch.Update(StepNumber(), sceKernelGetProcessTime())) continue;
        char text[160];
        snprintf(text, sizeof(text), "gta5psvr: STUCK while %s", StepName());
        Notify(text);
        Logf("%s", text);
    }
    scePthreadExit(nullptr);
    return nullptr;
}

}  // namespace

int32_t plugin_load(int32_t, const char*[]) {
    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_loaded, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;

    Notify("made by kole");
    Logf("==== gta5psvr 0.08: plugin_load reached ====");  // proof of loading, even if the popup is missed
    if (!CheckRunningGame()) return 0;

    SetLogSync(GetKernel().sync);
    g_lastRun = ReadLastRun();
    g_logTail = ReadLogTail();
    g_vrAllowed = g_lastRun.stage == Stage::None && VrSwitchedOn();
    Logf("VR %s, last run: stage %c %s", g_vrAllowed ? "on" : "off", static_cast<char>(g_lastRun.stage), g_lastRun.step);
    if (g_vrAllowed) {
        // This has to happen before the game runs: it takes its memory and opens its screen first thing.
        InstallCrashHandler();
        EnterStage(Stage::Reserve);
        NoteStep("starting the game with memory set aside");
        ReserveVrMemory();
        InstallGameHooks();
    }

    (void)StartThread(&WatchThread, "gta5psvr_watch", 128 * 1024, config::kThreadPriority);  // optional
    // Sony's dialog and headset code runs on this one, so it gets a roomy stack.
    if (!StartThread(&MainThread, "gta5psvr_main", 512 * 1024, config::kThreadPriority)) {
        Notify("gta5psvr: could not start its thread");
        return -1;
    }
    return 0;
}

int32_t plugin_unload(int32_t, const char*[]) {
    RequestStop();
    return 0;
}
