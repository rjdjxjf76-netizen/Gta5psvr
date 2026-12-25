// Borrowed from the hitman3 plugin: the same notification request layout, and kernel file calls
// because stdio writes fail inside a game process.

#include "io.hpp"

#include <orbis/libkernel.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

struct NotifyRequest {
    int32_t type;
    int32_t reqId;
    int32_t priority;
    int32_t msgId;
    int32_t targetId;
    int32_t userId;
    int32_t unk1;
    int32_t unk2;
    int32_t appId;
    int32_t errorNum;
    int32_t unk3;
    uint8_t useIconImageUri;
    char message[1024];
    char iconUri[1024];
    char unk[1024];
};

static_assert(offsetof(NotifyRequest, message) == 45);
static_assert(sizeof(NotifyRequest) == 3120);

extern "C" int32_t GvrSendNotificationRequest(int32_t device, void* request, size_t size,
                                              int32_t blocking) __asm__("sceKernelSendNotificationRequest");

constexpr const char* kIcon = "cxml://psnotification/tex_icon_system";
constexpr const char* kLogPath = "/data/GoldHEN/gta5psvr.log";
constexpr const char* kLogFallback = "/data/gta5psvr.log";

// FreeBSD open flags
constexpr int32_t kOpenFlags = 0x0001 /* write only */ | 0x0008 /* append */ | 0x0200 /* create */;

int32_t (*g_sync)(int32_t file) = nullptr;

bool AppendTo(const char* path, const char* line, size_t length) {
    const int32_t fd = sceKernelOpen(path, kOpenFlags, 0777);
    if (fd < 0) return false;
    const bool ok = static_cast<int64_t>(sceKernelWrite(fd, line, length)) == static_cast<int64_t>(length);
    if (g_sync != nullptr) (void)g_sync(fd);
    (void)sceKernelClose(fd);
    return ok;
}

}  // namespace

namespace gvr::orbis {

void Notify(const char* text) {
    if (text == nullptr) return;
    NotifyRequest request;
    memset(&request, 0, sizeof(request));
    request.targetId = -1;
    request.useIconImageUri = 1;
    snprintf(request.message, 201, "%s", text);
    snprintf(request.iconUri, sizeof(request.iconUri), "%s", kIcon);
    (void)GvrSendNotificationRequest(0, &request, sizeof(request), 0);
}

void SetLogSync(int32_t (*sync)(int32_t file)) { g_sync = sync; }

void Calling(const char* function) { Logf("call %s", function); }

void Logf(const char* fmt, ...) {
    char line[512];
    const auto ms = static_cast<unsigned long long>(sceKernelGetProcessTime() / 1000);
    const int stamp = snprintf(line, 32, "[%llu.%03llu] ", ms / 1000, ms % 1000);
    va_list args;
    va_start(args, fmt);
    const int text = vsnprintf(line + stamp, sizeof(line) - 1 - static_cast<size_t>(stamp), fmt, args);
    va_end(args);
    if (text < 0) return;
    const int written = stamp + text;

    size_t length = static_cast<size_t>(written);
    if (length > sizeof(line) - 2) length = sizeof(line) - 2;
    line[length++] = '\n';
    if (!AppendTo(kLogPath, line, length)) (void)AppendTo(kLogFallback, line, length);
}

}  // namespace gvr::orbis
