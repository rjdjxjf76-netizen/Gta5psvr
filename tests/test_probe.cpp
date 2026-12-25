#include <stdio.h>
#include <string.h>

#include "probe.hpp"
#include "step_watch.hpp"

namespace {

int g_failures = 0;

#define CHECK(condition)                                                \
    do {                                                                \
        if (!(condition)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

struct Fake {
    int32_t initResult = 0;
    int32_t init315Result = 0;
    int32_t openResult = 0x0f000000;
    int32_t infoResult = 0;
    uint32_t status = 0;
    uint32_t width = 1920;
    int inits = 0, inits315 = 0, opens = 0, closes = 0, terminates = 0;
} g;

void WriteInfo(void* out) {
    uint8_t info[32] = {};
    const uint32_t height = 1080;
    memcpy(info + 0, &g.status, 4);
    memcpy(info + 12, &g.width, 4);
    memcpy(info + 16, &height, 4);
    memcpy(out, info, sizeof(info));
}

int32_t Init(const gvr::hmd::InitializeParam*) { ++g.inits; return g.initResult; }
int32_t Init315(const gvr::hmd::InitializeParam*) { ++g.inits315; return g.init315Result; }
int32_t Terminate() { ++g.terminates; return 0; }
int32_t Open(int32_t, int32_t type, int32_t index, void* param) {
    ++g.opens;
    return (type == 0 && index == 0 && param == nullptr) ? g.openResult : -1;
}
int32_t Close(int32_t handle) { ++g.closes; return handle == g.openResult ? 0 : -1; }
int32_t Info(void* out) {
    if (g.infoResult == 0) WriteInfo(out);
    return g.infoResult;
}
int32_t InfoByHandle(int32_t, void* out) { return Info(out); }
int32_t Fov(int32_t, gvr::hmd::FieldOfView* fov) {
    *fov = {1.2f, 1.2f, 1.2f, 1.2f};
    return 0;
}

gvr::hmd::Api FullApi() { return {Init, Init315, Terminate, Open, Close, Info, InfoByHandle, Fov}; }

constexpr int32_t kError = static_cast<int32_t>(0x81110004u);

void ReadyPath() {
    g = {};
    const auto report = gvr::RunHmdProbe(FullApi(), 1);
    CHECK(gvr::HeadsetReady(report));
    CHECK(g.inits == 1 && g.inits315 == 0 && g.closes == 1 && g.terminates == 1);
    CHECK(report.info.bytesWritten == 32);
    CHECK(report.info.width == 1920 && report.info.height == 1080);
    CHECK(report.fovValid);
    char text[200];
    gvr::FormatSummary(report, text, sizeof(text));
    CHECK(strstr(text, "HEADSET READY") != nullptr);
    CHECK(strstr(text, "panel=1920x1080") != nullptr);
}

void AlreadyInitializedIsNotTerminated() {
    g = {};
    g.initResult = gvr::hmd::kErrAlreadyInitialized;
    const auto report = gvr::RunHmdProbe(FullApi(), 1);
    CHECK(gvr::HeadsetReady(report));
    CHECK(g.terminates == 0 && g.inits315 == 0);
}

void FallsBackTo315() {
    g = {};
    g.initResult = kError;
    const auto report = gvr::RunHmdProbe(FullApi(), 1);
    CHECK(report.init315Result == 0);
    CHECK(g.terminates == 1);
}

void InitFailureStopsEarly() {
    g = {};
    g.initResult = kError;
    g.init315Result = kError;
    const auto report = gvr::RunHmdProbe(FullApi(), 1);
    CHECK(g.opens == 0 && g.closes == 0 && g.terminates == 0);
    CHECK(!gvr::HeadsetReady(report));
    char text[200];
    gvr::FormatSummary(report, text, sizeof(text));
    CHECK(strstr(text, "BLOCKED AT INIT") != nullptr);
}

void OpenFailureReleasesInit() {
    g = {};
    g.openResult = kError;
    const auto report = gvr::RunHmdProbe(FullApi(), 1);
    CHECK(g.closes == 0 && g.terminates == 1);
    CHECK(!gvr::HeadsetReady(report));
    char text[200];
    gvr::FormatSummary(report, text, sizeof(text));
    CHECK(strstr(text, "BLOCKED AT OPEN") != nullptr);
    CHECK(strstr(text, "open=0x81110004") != nullptr);
}

void NotReadyAndImplausible() {
    g = {};
    g.status = 2;
    CHECK(!gvr::HeadsetReady(gvr::RunHmdProbe(FullApi(), 1)));
    g = {};
    g.width = 0;
    const auto report = gvr::RunHmdProbe(FullApi(), 1);
    CHECK(!report.info.valid && !gvr::HeadsetReady(report));
    g = {};
    g.infoResult = kError;
    CHECK(!gvr::RunHmdProbe(FullApi(), 1).info.valid);
}

void MissingFunctionCallsNothing() {
    g = {};
    auto api = FullApi();
    api.open = nullptr;
    const auto report = gvr::RunHmdProbe(api, 1);
    CHECK(!report.apiComplete && g.inits == 0);
}

void SmallBuffersStayTerminated() {
    g = {};
    char text[8];
    memset(text, 'x', sizeof(text));
    gvr::FormatSummary(gvr::RunHmdProbe(FullApi(), 1), text, sizeof(text));
    CHECK(text[7] == '\0');
    const uint8_t tiny[4] = {};
    CHECK(!gvr::DecodeDeviceInfo(tiny, sizeof(tiny), 0).valid);
}

void Target() {
    CHECK(gvr::IsSupportedTitle("CUSA00419"));
    CHECK(gvr::IsSupportedTitle("CUSA00411"));
    CHECK(gvr::IsSupportedTitle("CUSA00880"));
    CHECK(!gvr::IsSupportedTitle("CUSA00001"));
    CHECK(!gvr::IsSupportedTitle(""));
    CHECK(!gvr::IsSupportedTitle(nullptr));
}

void StuckStepIsReportedOnce() {
    gvr::StepWatch watch(100);
    CHECK(!watch.Update(1, 1000));
    CHECK(!watch.Update(1, 1099));
    CHECK(watch.Update(1, 1100));
    CHECK(!watch.Update(1, 5000));  // once per step
    CHECK(!watch.Update(2, 5001));  // progress resets it
    CHECK(!watch.Update(2, 5100));
    CHECK(watch.Update(2, 5101));
}

}  // namespace

int main() {
    StuckStepIsReportedOnce();
    ReadyPath();
    AlreadyInitializedIsNotTerminated();
    FallsBackTo315();
    InitFailureStopsEarly();
    OpenFailureReleasesInit();
    NotReadyAndImplausible();
    MissingFunctionCallsNothing();
    SmallBuffersStayTerminated();
    Target();
    printf(g_failures == 0 ? "all probe tests passed\n" : "%d failures\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
