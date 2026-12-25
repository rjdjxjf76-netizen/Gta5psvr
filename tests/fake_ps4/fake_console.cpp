#include "fake_console.hpp"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <mutex>
#include <thread>

#include "fake_game.hpp"

namespace {

constexpr int32_t Code(uint32_t value) { return static_cast<int32_t>(value); }

constexpr int32_t kEnoent = Code(0x80020002);
constexpr int32_t kEsrch = Code(0x80020003);
constexpr int32_t kNotSystemInitialized = Code(0x80B80001);
constexpr int32_t kAlreadySystemInitialized = Code(0x80B80002);
constexpr int32_t kNotInitialized = Code(0x80B80003);
constexpr int32_t kAlreadyInitialized = Code(0x80B80004);
constexpr int32_t kNotFinished = Code(0x80B80005);
constexpr int32_t kInvalidState = Code(0x80B80006);
constexpr int32_t kBusy = Code(0x80B80008);
constexpr int32_t kParamInvalid = Code(0x80B8000A);
constexpr int32_t kNotRunning = Code(0x80B8000B);
constexpr int32_t kArgNull = Code(0x80B8000D);

constexpr int32_t kUser = 0x10000001;
constexpr int32_t kHeadsetHandle = 0x0f000000;

VirtualTime g_time;
Scenario g_scenario;
Record g_record;
std::mutex g_recordMutex;

void Mistake(const std::string& text) {
    std::lock_guard lock(g_recordMutex);
    g_record.mistakes.push_back(text);
}

void MaybeHang(const char* function) {
    if (g_scenario.hangsIn == function) g_time.BlockForever();
}

// ---- threads

struct FakeAttr {
    size_t stack = 0;
    uint64_t cores = 0;
};

struct FakeThread {
    std::string name;
};

thread_local jmp_buf t_exit;
thread_local bool t_isPluginThread = false;

int32_t AttrInit(void** attr) {
    *attr = new FakeAttr;
    return 0;
}
int32_t AttrDestroy(void** attr) {
    delete static_cast<FakeAttr*>(*attr);
    *attr = nullptr;
    return 0;
}
int32_t AttrSetStackSize(void** attr, size_t size) {
    if (size < 0x4000) Mistake("thread stack below the minimum");
    static_cast<FakeAttr*>(*attr)->stack = size;
    return 0;
}
int32_t AttrSetAffinity(void** attr, uint64_t cores) {
    if (cores == 0 || (cores & ~0x7Full) != 0) Mistake("bad thread core mask");
    static_cast<FakeAttr*>(*attr)->cores = cores;
    return 0;
}

int32_t ThreadCreate(void** thread, void** attr, void* (*entry)(void*), void* argument, const char* name) {
    if (thread == nullptr || entry == nullptr || name == nullptr) return Code(0x80020016);
    if (strlen(name) > 31) Mistake("thread name longer than 31 characters");
    if (attr != nullptr && *attr == nullptr) Mistake("thread attribute used after it was destroyed");
    *thread = new FakeThread{name};
    g_time.ThreadStarted();
    std::thread([entry, argument] {
        t_isPluginThread = true;
        if (setjmp(t_exit) == 0) entry(argument);
        g_time.ThreadEnded();
    }).detach();
    return 0;
}
[[noreturn]] void ThreadExit(void*) {
    if (!t_isPluginThread) abort();
    longjmp(t_exit, 1);
}
int32_t ThreadSetPriority(void* thread, int32_t priority) {
    if (priority < 256 || priority > 767) {
        Mistake("thread priority out of range");
        return Code(0x80020016);
    }
    std::lock_guard lock(g_recordMutex);
    g_record.priorities[static_cast<FakeThread*>(thread)->name] = priority;
    return 0;
}

// ---- kernel

int32_t Usleep(uint32_t us) {
    g_time.Sleep(us);
    return 0;
}
uint64_t GetProcessTime() { return g_time.Now(); }

int32_t SendNotification(int32_t device, const uint8_t* request, size_t size, int32_t) {
    if (device != 0 || size != 3120) Mistake("notification request has the wrong size");
    const char* const text = reinterpret_cast<const char*>(request + 45);
    if (memchr(text, 0, 1024) == nullptr) Mistake("notification text is not terminated");
    std::lock_guard lock(g_recordMutex);
    g_record.popups.push_back({g_time.Now(), text});
    return 0;
}

int32_t Open(const char* path, int32_t flags, int32_t) {
    if (strcmp(path, "/data/GoldHEN/gta5psvr.last") == 0) {  // the crash guard
        std::lock_guard lock(g_recordMutex);
        if (flags == 0) return g_record.lastRun.empty() ? kEnoent : 8;
        if (flags != (0x1 | 0x200 | 0x400)) return Code(0x80020016);
        g_record.lastRun.clear();
        return g_scenario.logFolderWritable ? 8 : Code(0x8002000D);
    }
    if (strcmp(path, "/data/GoldHEN/gta5psvr.vr") == 0) return flags == 0 && g_scenario.vrSwitch ? 10 : kEnoent;
    if (flags == 0) return strcmp(path, "/data/GoldHEN/gta5psvr.log") == 0 && !g_scenario.oldLog.empty() ? 9 : kEnoent;
    if (flags != 0 && flags != (0x1 | 0x200 | 0x400) && flags != (0x1 | 0x8 | 0x200)) {
        g_record.mistakes.push_back("file opened with unexpected flags");
    }
    if (!g_scenario.logFolderWritable) return Code(0x8002000D);
    return strcmp(path, "/data/GoldHEN/gta5psvr.log") == 0 ? 7 : kEnoent;
}
int64_t Read(int32_t fd, char* out, size_t size) {
    if (fd == 9) {
        static size_t at = 0;
        const size_t part = std::min(size, g_scenario.oldLog.size() - at);
        memcpy(out, g_scenario.oldLog.data() + at, part);
        at += part;
        return static_cast<int64_t>(part);
    }
    if (fd != 8) Mistake("read from a file that is not open");
    std::lock_guard lock(g_recordMutex);
    const size_t count = std::min(size, g_record.lastRun.size());
    memcpy(out, g_record.lastRun.data(), count);
    return static_cast<int64_t>(count);
}
int64_t Write(int32_t fd, const void* data, size_t size) {
    if (fd == 8) {
        std::lock_guard lock(g_recordMutex);
        g_record.lastRun.append(static_cast<const char*>(data), size);
        return static_cast<int64_t>(size);
    }
    if (fd != 7) Mistake("write to a file that is not open");
    std::string line(static_cast<const char*>(data), size);
    if (line.empty() || line.back() != '\n') Mistake("log line without a line break");
    std::lock_guard lock(g_recordMutex);
    char stamp[32];
    snprintf(stamp, sizeof(stamp), "%8.2f  ", static_cast<double>(g_time.Now()) / 1e6);
    g_record.log.push_back(stamp + line.substr(0, line.size() - 1));
    return static_cast<int64_t>(size);
}
int32_t Close(int32_t) { return 0; }

int32_t AvailableFlexibleMemory(size_t* out) {
    *out = g_scenario.flexibleMemory;
    return 0;
}

int* ErrnoAddress() {
    static thread_local int value = 0;
    return &value;
}

// GoldHEN.h proc_info
struct __attribute__((packed)) ProcInfo {
    int32_t pid;
    char name[40];
    char path[64];
    char title[16];
    char content[64];
    char version[6];
    uint64_t base;
};
int32_t ProcInfoOf(ProcInfo* out) {
    if (g_scenario.procInfoResult != 0) return g_scenario.procInfoResult;
    memset(out, 0, sizeof(*out));
    out->pid = 77;
    strncpy(out->name, "eboot.bin", sizeof(out->name) - 1);
    memcpy(out->title, g_scenario.title.data(), std::min(g_scenario.title.size(), sizeof(out->title)));
    memcpy(out->version, g_scenario.version.data(), std::min(g_scenario.version.size(), sizeof(out->version)));
    return 0;
}

// ---- headset

HeadsetStatus StatusAt(uint64_t now) {
    HeadsetStatus status = kNotDetected;
    for (const auto& [from, value] : g_scenario.headset) {
        if (now >= from) status = value;
    }
    return status;
}

bool g_hmdStarted = false;
bool g_hmdOpen = false;

int32_t HmdInitialize(const uint8_t* param) {
    MaybeHang("sceHmdInitialize");
    if (param == nullptr) return Code(0x81110008);
    for (int i = 0; i < 16; ++i) {
        if (param[i] != 0) Mistake("sceHmdInitialize parameter is not all zero");
    }
    if (g_scenario.headsetInitError != 0) return g_scenario.headsetInitError;
    if (g_hmdStarted) return Code(0x81110001);
    g_hmdStarted = true;
    return 0;
}
int32_t HmdTerminate() {
    if (!g_hmdStarted) Mistake("sceHmdTerminate without sceHmdInitialize");
    if (g_hmdOpen) Mistake("sceHmdTerminate while the headset is open");
    g_hmdStarted = false;
    return 0;
}
int32_t HmdGetInfo(uint8_t* out) {
    if (!g_hmdStarted) return Code(0x81110002);
    if (g_scenario.headsetInfoError != 0) return g_scenario.headsetInfoError;
    uint32_t words[8] = {};
    words[0] = StatusAt(g_time.Now());
    words[1] = static_cast<uint32_t>(kUser);
    if (words[0] == kReady) {
        words[3] = 1920;
        words[4] = 1080;
        words[5] = 5555u | (4160u << 16);
        words[6] = 1;
    }
    memcpy(out, words, sizeof(words));
    return 0;
}
int32_t HmdOpen(int32_t user, int32_t type, int32_t index, void* param) {
    if (!g_hmdStarted) return Code(0x81110002);
    if (user != kUser || type != 0 || index != 0 || param != nullptr) return Code(0x81110009);
    if (g_scenario.headsetOpenFailures > 0) {
        --g_scenario.headsetOpenFailures;
        return Code(0x81110004);
    }
    if (g_hmdOpen) return Code(0x81110006);
    if (StatusAt(g_time.Now()) != kReady) return Code(0x81110004);
    g_hmdOpen = true;
    ++g_record.headsetOpens;
    return kHeadsetHandle;
}
int32_t HmdClose(int32_t handle) {
    if (!g_hmdOpen || handle != kHeadsetHandle) return Code(0x81110003);
    g_hmdOpen = false;
    return 0;
}
int32_t HmdGetInfoByHandle(int32_t handle, uint8_t* out) {
    return g_hmdOpen && handle == kHeadsetHandle ? HmdGetInfo(out) : Code(0x81110003);
}
int32_t HmdGetFieldOfView(int32_t handle, float* out) {
    if (!g_hmdOpen || handle != kHeadsetHandle) return Code(0x81110003);
    out[0] = 1.2074f;
    out[1] = 1.1813f;
    out[2] = out[3] = 1.2629f;
    return 0;
}

// ---- system dialogs. Only one library may be in use at a time, from its Initialize to its Terminate.

bool g_commonStarted = false;

struct Dialog {
    int32_t status = 0;  // 0 none, 1 initialized, 2 running, 3 finished
    int32_t result = 0;
    int32_t button = 0;
    uint64_t openedUs = 0;
    int shown = -1;  // index into g_record.screens
};
Dialog g_official;
Dialog g_box;
int g_officialCount = 0;
int g_boxCount = 0;

bool GameDialogOpen() { return g_time.Now() < g_scenario.gameDialogUntilUs; }

int32_t CommonInitialize() {
    MaybeHang("sceCommonDialogInitialize");
    if (g_commonStarted) return kAlreadySystemInitialized;
    g_commonStarted = true;
    return 0;
}
bool CommonIsUsed() { return GameDialogOpen() || g_official.status == 2 || g_box.status == 2; }

void Finish(Dialog& dialog, int32_t result, int32_t button) {
    dialog.status = 3;
    dialog.result = result;
    dialog.button = button;
    if (dialog.shown >= 0) g_record.screens[static_cast<size_t>(dialog.shown)].closedUs = g_time.Now();
}

bool BaseIsGood(const uint8_t* param, uint64_t totalSize) {
    uint64_t baseSize = 0, size = 0;
    uint32_t magic = 0;
    memcpy(&baseSize, param, 8);
    memcpy(&magic, param + 0x2C, 4);
    memcpy(&size, param + 0x30, 8);
    bool good = baseSize == 0x30 && size == totalSize;
    good = good && magic == 0xC0D1A109u + static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param));
    for (int i = 8; i < 0x2C; ++i) good = good && param[i] == 0;
    return good;
}

int32_t OfficialInitialize() {
    MaybeHang("sceHmdSetupDialogInitialize");
    if (!g_commonStarted) return kNotSystemInitialized;
    if (g_official.status != 0) return kAlreadyInitialized;
    if (g_box.status != 0 || GameDialogOpen()) return kBusy;
    g_official.status = 1;
    return 0;
}
int32_t OfficialOpen(const uint8_t* param) {
    MaybeHang("sceHmdSetupDialogOpen");
    if (g_official.status != 1 && g_official.status != 3) return kInvalidState;
    if (param == nullptr) return kArgNull;
    int32_t user = 0;
    memcpy(&user, param + 0x38, 4);
    bool good = BaseIsGood(param, 0x68) && user == kUser;
    for (int i = 0x3D; i < 0x68; ++i) good = good && param[i] == 0;
    if (!good) {
        Mistake("sceHmdSetupDialogOpen parameter is wrong");
        return kParamInvalid;
    }
    if (g_time.Now() < g_scenario.inBackgroundUntilUs) Mistake("connect screen opened while in the background");
    if (g_time.Now() < g_scenario.dialogsRefusedUntilUs) return kInvalidState;
    if (g_scenario.official == Official::RefusesOpen) return g_scenario.officialError;

    g_official.status = g_scenario.official == Official::NeverStarts ? 1 : 2;
    g_official.openedUs = g_time.Now();
    g_official.shown = -1;
    if (g_scenario.official == Official::Works && StatusAt(g_time.Now()) != kReady) {
        g_official.shown = static_cast<int>(g_record.screens.size());
        g_record.screens.push_back({"official", g_time.Now(), kNever, "", 0});
    }
    ++g_officialCount;
    return 0;
}
int32_t OfficialUpdate() {
    MaybeHang("sceHmdSetupDialogUpdateStatus");
    if (g_official.status != 2) return g_official.status;
    const uint64_t now = g_time.Now();
    const uint64_t open = now - g_official.openedUs;
    switch (g_scenario.official) {
        case Official::Works: {
            const size_t index = static_cast<size_t>(g_officialCount - 1);
            const auto& cancels = g_scenario.cancelOfficialAfterUs;
            if (StatusAt(now) == kReady) {
                Finish(g_official, 0, 0);
            } else if (index < cancels.size() && open >= cancels[index]) {
                Finish(g_official, 1, 0);
            }
            break;
        }
        case Official::ClosesAtOnce:
            if (open > 0) Finish(g_official, 1, 0);
            break;
        case Official::ClaimsReady:
            if (open > 0) Finish(g_official, 0, 0);
            break;
        case Official::RefusesOpen:
        case Official::NeverStarts:
        case Official::Invisible:
            break;
    }
    return g_official.status;
}
int32_t OfficialGetResult(uint8_t* out) {
    if (g_official.status != 3) return kNotFinished;
    memset(out, 0, 0x24);
    memcpy(out, &g_official.result, 4);
    return 0;
}
int32_t OfficialClose() {
    if (g_official.status != 2) return kNotRunning;
    Finish(g_official, 1, 0);
    return 0;
}
int32_t OfficialTerminate() {
    if (g_official.status == 0) return kNotInitialized;
    if (g_official.status == 2) Mistake("headset dialog shut down while it is running");
    g_official = Dialog{};
    return 0;
}

int32_t BoxInitialize() {
    MaybeHang("sceMsgDialogInitialize");
    if (!g_commonStarted) return kNotSystemInitialized;
    if (g_box.status != 0) return kAlreadyInitialized;
    if (g_official.status != 0 || GameDialogOpen()) return kBusy;
    g_box.status = 1;
    return 0;
}
int32_t BoxOpen(const uint8_t* param) {
    MaybeHang("sceMsgDialogOpen");
    if (g_official.status != 0 || GameDialogOpen()) return kBusy;
    if (g_box.status != 1 && g_box.status != 3) return kInvalidState;
    if (param == nullptr) return kArgNull;
    uint32_t mode = 0, buttons = 0;
    const uint8_t* user = nullptr;
    const char* text = nullptr;
    memcpy(&mode, param + 0x38, 4);
    memcpy(&user, param + 0x40, 8);
    if (!BaseIsGood(param, 0x88) || mode != 1 || user == nullptr) {
        Mistake("sceMsgDialogOpen parameter is wrong");
        return kParamInvalid;
    }
    memcpy(&buttons, user, 4);
    memcpy(&text, user + 8, 8);
    if (text == nullptr || strlen(text) == 0 || strlen(text) >= 255) Mistake("message box text is empty or too long");
    if (g_time.Now() < g_scenario.dialogsRefusedUntilUs) return kInvalidState;
    if (g_scenario.boxError != 0) return g_scenario.boxError;

    g_box.status = 2;
    g_box.openedUs = g_time.Now();
    g_box.shown = static_cast<int>(g_record.screens.size());
    g_record.screens.push_back({"box", g_time.Now(), kNever, text, buttons});
    ++g_boxCount;
    return 0;
}
int32_t BoxUpdate() {
    if (g_box.status != 2) return g_box.status;
    const size_t index = static_cast<size_t>(g_boxCount - 1);
    if (index < g_scenario.boxPresses.size()) {
        const Press& press = g_scenario.boxPresses[index];
        if (g_time.Now() - g_box.openedUs >= press.afterUs) Finish(g_box, press.button == 0 ? 1 : 0, press.button);
    }
    return g_box.status;
}
int32_t BoxGetResult(uint8_t* out) {
    if (g_box.status != 3) return kNotFinished;
    memset(out, 0, 0x2C);
    const uint32_t mode = 1;
    memcpy(out, &mode, 4);
    memcpy(out + 4, &g_box.result, 4);
    memcpy(out + 8, &g_box.button, 4);
    return 0;
}
int32_t BoxClose() {
    if (g_box.status != 2) return kNotRunning;
    Finish(g_box, 0, 0);
    return 0;
}
int32_t BoxTerminate() {
    if (g_box.status == 0) return kNotInitialized;
    if (g_scenario.gameOwnsMessageLibrary) Mistake("shut down the message library the game is using");
    if (g_box.status == 2) Mistake("message box shut down while it is running");
    g_box = Dialog{};
    return 0;
}

// ---- other libraries

int32_t GetInitialUser(int32_t* user) {
    if (g_time.Now() < g_scenario.userKnownFromUs) return Code(0x80960002);
    *user = kUser;
    return 0;
}

int32_t GetSystemStatus(uint8_t* out) {
    if (!g_scenario.systemStatusWorks) return Code(0x80A10003);
    memset(out, 0, 0x8C);
    const bool visible = (g_official.status == 2 && g_official.shown >= 0) || g_box.status == 2;
    out[4] = g_scenario.overlayFlagWorks && visible;
    out[5] = g_time.Now() < g_scenario.inBackgroundUntilUs;
    return 0;
}

int32_t SysmoduleLoad(uint16_t id) {
    MaybeHang("sceSysmoduleLoadModule");
    if (id != 0xD4 && id != 0xEB && id != 0xA4 && id != 0xED) {
        Mistake("unknown sysmodule id");
        return Code(0x805A1000);
    }
    return 0;
}
int32_t SysmoduleLoadInternal(uint32_t id) {
    if (id != 0x80000018u && id != 0x8000001Au) {
        Mistake("unknown internal sysmodule id");
        return Code(0x805A1000);
    }
    return 0;
}

int32_t GetSoftwareVersion(uint8_t* out) {
    uint64_t size = 0;
    memcpy(&size, out, 8);
    if (size != 40) return Code(0x80020016);
    strcpy(reinterpret_cast<char*>(out + 8), " 11.000.021");
    const uint32_t version = 0x11000021;
    memcpy(out + 0x24, &version, 4);
    return 0;
}

template <class Fn>
void* Ptr(Fn* function) {
    return reinterpret_cast<void*>(function);
}

using Exports = std::map<std::string, void*>;
const std::map<std::string, Exports>& OwnLibraries() {
    static const std::map<std::string, Exports> libraries = {
        {"libSceSysmodule",
         {{"sceSysmoduleLoadModule", Ptr(SysmoduleLoad)}, {"sceSysmoduleLoadModuleInternal", Ptr(SysmoduleLoadInternal)}}},
        {"libSceUserService", {{"sceUserServiceGetInitialUser", Ptr(GetInitialUser)}}},
        {"libSceSystemService", {{"sceSystemServiceGetStatus", Ptr(GetSystemStatus)}}},
        {"libSceCommonDialog",
         {{"sceCommonDialogInitialize", Ptr(CommonInitialize)}, {"sceCommonDialogIsUsed", Ptr(CommonIsUsed)}}},
        {"libSceHmd",
         {{"sceHmdInitialize", Ptr(HmdInitialize)},
          {"sceHmdTerminate", Ptr(HmdTerminate)},
          {"sceHmdOpen", Ptr(HmdOpen)},
          {"sceHmdClose", Ptr(HmdClose)},
          {"sceHmdGetDeviceInformation", Ptr(HmdGetInfo)},
          {"sceHmdGetDeviceInformationByHandle", Ptr(HmdGetInfoByHandle)},
          {"sceHmdGetFieldOfView", Ptr(HmdGetFieldOfView)}}},
        {"libSceHmdSetupDialog",
         {{"sceHmdSetupDialogInitialize", Ptr(OfficialInitialize)},
          {"sceHmdSetupDialogOpen", Ptr(OfficialOpen)},
          {"sceHmdSetupDialogUpdateStatus", Ptr(OfficialUpdate)},
          {"sceHmdSetupDialogGetResult", Ptr(OfficialGetResult)},
          {"sceHmdSetupDialogClose", Ptr(OfficialClose)},
          {"sceHmdSetupDialogTerminate", Ptr(OfficialTerminate)}}},
        {"libSceMsgDialog",
         {{"sceMsgDialogInitialize", Ptr(BoxInitialize)},
          {"sceMsgDialogOpen", Ptr(BoxOpen)},
          {"sceMsgDialogUpdateStatus", Ptr(BoxUpdate)},
          {"sceMsgDialogGetResult", Ptr(BoxGetResult)},
          {"sceMsgDialogClose", Ptr(BoxClose)},
          {"sceMsgDialogTerminate", Ptr(BoxTerminate)}}},
    };
    return libraries;
}

const std::map<std::string, Exports>& Libraries() {
    static const std::map<std::string, Exports> libraries = [] {
        std::map<std::string, Exports> all = OwnLibraries();
        for (const auto& [name, exports] : GameLibraries()) all[name].insert(exports.begin(), exports.end());
        return all;
    }();
    return libraries;
}

const char* SandboxWord() { return "qX7vRandom"; }

int32_t LoadStartModule(const char* path, size_t args, const void* argp, uint32_t flags, void* option, void* result) {
    MaybeHang("sceKernelLoadStartModule");
    if (args != 0 || argp != nullptr || flags != 0 || option != nullptr || result != nullptr) Mistake("odd module load");
    const std::string prefix = std::string("/") + SandboxWord() + "/common/lib/";
    const std::string full = path;
    if (full.rfind(prefix, 0) != 0 || full.size() < 6 || full.substr(full.size() - 5) != ".sprx") return kEnoent;
    const std::string name = full.substr(prefix.size(), full.size() - prefix.size() - 5);
    if (g_scenario.missingLibraries.count(name) != 0) return kEnoent;
    int32_t handle = 0x20;
    for (const auto& [library, exports] : Libraries()) {
        if (library == name) {
            g_record.loaded.insert(name);
            AddLibraryModule(handle, name);
            return handle;
        }
        ++handle;
    }
    return kEnoent;
}

int32_t Dlsym(int32_t handle, const char* name, void** out) {
    if (g_scenario.missingFunctions.count(name) != 0) return kEsrch;
    if (handle == 0x2001) {
        const std::string wanted = name;
        if (wanted == "sceKernelGetSystemSwVersion") *out = Ptr(GetSoftwareVersion);
        else if (wanted == "sceKernelGetCompiledSdkVersion") *out = Ptr(FakeSdkVersion);
        else if (wanted == "sceKernelRead") *out = Ptr(Read);
        else if (wanted == "sceKernelAvailableFlexibleMemorySize") *out = Ptr(AvailableFlexibleMemory);
        else if (GameKernelFunctions().count(wanted) != 0) *out = GameKernelFunctions().at(wanted);
        else return kEsrch;
        return 0;
    }
    int32_t candidate = 0x20;
    for (const auto& [library, exports] : Libraries()) {
        if (candidate++ != handle) continue;
        const auto found = exports.find(name);
        if (found == exports.end()) return kEsrch;
        *out = found->second;
        return 0;
    }
    return kEsrch;
}

// Doubles as the list of what the plugin may link against: functions known to be in libkernel or SceLibcInternal on
// every firmware. An import that is not here fails the test, because on a console it could stop the plugin loading.
void* ResolveImport(const std::string& name) {
    static const std::map<std::string, void*> imports = {
        {"snprintf", Ptr(snprintf)},
        {"vsnprintf", Ptr(vsnprintf)},
        {"memset", Ptr(memset)},
        {"memcpy", Ptr(memcpy)},
        {"strcmp", Ptr(static_cast<int (*)(const char*, const char*)>(strcmp))},
        {"strncmp", Ptr(static_cast<int (*)(const char*, const char*, size_t)>(strncmp))},
        {"strlen", Ptr(static_cast<size_t (*)(const char*)>(strlen))},
        {"strncpy", Ptr(strncpy)},
        {"__error", Ptr(ErrnoAddress)},
        {"sceKernelUsleep", Ptr(Usleep)},
        {"sceKernelGetProcessTime", Ptr(GetProcessTime)},
        {"sceKernelSendNotificationRequest", Ptr(SendNotification)},
        {"sceKernelOpen", Ptr(Open)},
        {"sceKernelWrite", Ptr(Write)},
        {"sceKernelClose", Ptr(Close)},
        {"sceKernelGetFsSandboxRandomWord", Ptr(SandboxWord)},
        {"sceKernelLoadStartModule", Ptr(LoadStartModule)},
        {"sceKernelDlsym", Ptr(Dlsym)},
        {"scePthreadAttrInit", Ptr(AttrInit)},
        {"scePthreadAttrDestroy", Ptr(AttrDestroy)},
        {"scePthreadAttrSetstacksize", Ptr(AttrSetStackSize)},
        {"scePthreadAttrSetaffinity", Ptr(AttrSetAffinity)},
        {"scePthreadCreate", Ptr(ThreadCreate)},
        {"scePthreadExit", Ptr(ThreadExit)},
        {"scePthreadSetprio", Ptr(ThreadSetPriority)},
    };
    const auto found = imports.find(name);
    return found == imports.end() ? nullptr : found->second;
}

}  // namespace

int32_t FakeSdkVersion(int32_t* out) {
    *out = 0x01760001;  // older than PlayStation VR
    return 0;
}

Record RunScenario(const std::string& elfPath, const Scenario& scenario, std::string& error) {
    g_scenario = scenario;
    g_record.lastRun = scenario.lastRun;
    PrepareGame({&g_time, &g_scenario, &g_record, &Mistake, [] { return StatusAt(g_time.Now()); },
                 [](int32_t handle) { return g_hmdOpen && handle == kHeadsetHandle; }});
    if (scenario.gameRuns) {  // what the game itself depends on is loaded already
        int32_t handle = 0x20;
        for (const auto& [library, exports] : Libraries()) {
            if (library == "libSceVideoOut" || library == "libSceGnmDriver" || library == "libScePad") {
                AddLibraryModule(handle, library);
            }
            ++handle;
        }
    }
    g_commonStarted = scenario.commonDialogStartedByGame;
    if (scenario.gameOwnsMessageLibrary) g_box.status = 1;

    ElfImage image;
    if (!image.Load(elfPath, ResolveImport, error)) return {};
    if (!image.Redirect("sys_sdk_proc_info", Ptr(ProcInfoOf))) {
        error = "sys_sdk_proc_info not found in the plugin";
        return {};
    }
    const auto load = reinterpret_cast<int32_t (*)(int32_t, const char**)>(image.Find("plugin_load"));
    if (load == nullptr) {
        error = "plugin_load not found";
        return {};
    }
    if (load(0, nullptr) != 0) {
        error = "plugin_load reported a failure";
        return {};
    }
    StartGame();
    const bool ended = g_time.RunUntil(scenario.runForUs);

    std::lock_guard lock(g_recordMutex);
    FinishGame();
    g_record.allThreadsEnded = ended;
    if (ended) {
        if (g_hmdStarted) g_record.mistakes.push_back("libSceHmd left initialized");
        if (g_hmdOpen) g_record.mistakes.push_back("headset left open");
        if (g_official.status != 0) g_record.mistakes.push_back("headset dialog left initialized");
        if (g_box.status != 0 && !scenario.gameOwnsMessageLibrary) {
            g_record.mistakes.push_back("message dialog left initialized");
        }
    }
    return g_record;
}
