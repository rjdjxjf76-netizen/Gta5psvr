#include "probe.hpp"

#include <stdio.h>
#include <string.h>

#include "config.hpp"

namespace gvr {

namespace {

constexpr uint32_t kMaxPanelSide = 8192;
constexpr float kMaxFovTangent = 10.0f;

template <class T>
T ReadAt(const uint8_t* buffer, size_t offset) {
    T value;
    memcpy(&value, buffer + offset, sizeof(value));
    return value;
}

// false for NaN and infinity too, because every comparison with NaN fails.
bool PlausibleTangent(float value) { return value > 0.0f && value < kMaxFovTangent; }

DeviceInfo QueryGlobal(const hmd::Api& api) {
    uint8_t buffer[hmd::kInfoBufferSize];
    memset(buffer, hmd::kInfoFill, sizeof(buffer));
    const int32_t result = api.getInfo(buffer);
    return DecodeDeviceInfo(buffer, sizeof(buffer), result);
}

DeviceInfo QueryByHandle(const hmd::Api& api, int32_t handle) {
    uint8_t buffer[hmd::kInfoBufferSize];
    memset(buffer, hmd::kInfoFill, sizeof(buffer));
    const int32_t result = api.getInfoByHandle(handle, buffer);
    return DecodeDeviceInfo(buffer, sizeof(buffer), result);
}

}  // namespace

bool HasRequiredFunctions(const hmd::Api& api) {
    return (api.initialize != nullptr || api.initialize315 != nullptr) && api.open != nullptr &&
           api.close != nullptr && api.getInfo != nullptr;
}

DeviceInfo DecodeDeviceInfo(const uint8_t* buffer, size_t size, int32_t result) {
    DeviceInfo info;
    info.result = result;
    if (buffer == nullptr || size < hmd::kInfoKnownSize) return info;

    for (size_t i = size; i > 0; --i) {
        if (buffer[i - 1] != hmd::kInfoFill) {
            info.bytesWritten = i;
            break;
        }
    }
    memcpy(info.raw, buffer, sizeof(info.raw));
    if (result != 0 || info.bytesWritten == 0) return info;

    info.status = ReadAt<uint32_t>(buffer, hmd::kInfoStatus);
    info.userId = ReadAt<int32_t>(buffer, hmd::kInfoUserId);
    info.width = ReadAt<uint32_t>(buffer, hmd::kInfoWidth);
    info.height = ReadAt<uint32_t>(buffer, hmd::kInfoHeight);
    info.latency90 = ReadAt<uint16_t>(buffer, hmd::kInfoLatency90);
    info.latency120 = ReadAt<uint16_t>(buffer, hmd::kInfoLatency120);
    info.hmuMount = ReadAt<uint8_t>(buffer, hmd::kInfoHmuMount);

    // A headset that is not ready may legitimately report no panel, so only a ready one must have a size.
    const bool sized = info.width > 0 && info.width <= kMaxPanelSide && info.height > 0 && info.height <= kMaxPanelSide;
    info.valid = info.status != hmd::kStatusReady || sized;
    return info;
}

Headset HeadsetFromInfo(const DeviceInfo& info) {
    if (info.result != 0 || !info.valid) return Headset::Unknown;
    switch (info.status) {
        case 0:
            return Headset::Ready;
        case 1:
            return Headset::NotReady;
        case 2:
            return Headset::NotDetected;
        case 3:
            return Headset::UsbUnplugged;
        default:
            return Headset::Unknown;
    }
}

ProbeReport RunHmdProbe(const hmd::Api& api, int32_t userId) {
    ProbeReport report;
    report.apiComplete = HasRequiredFunctions(api);
    if (!report.apiComplete) return report;

    bool initialized = false;
    bool ownsInit = false;
    const auto tryInit = [&](hmd::InitializeFn init, int32_t& result) {
        if (initialized || init == nullptr) return;
        hmd::InitializeParam param = {};
        result = init(&param);
        ownsInit = result == 0;
        initialized = ownsInit || result == hmd::kErrAlreadyInitialized;
    };
    tryInit(api.initialize, report.initResult);
    tryInit(api.initialize315, report.init315Result);
    if (!initialized) return report;

    report.info = QueryGlobal(api);

    report.openResult = api.open(userId, 0, 0, nullptr);
    if (report.openResult >= 0) {
        const int32_t handle = report.openResult;
        if (api.getInfoByHandle != nullptr) report.handleInfo = QueryByHandle(api, handle);
        if (api.getFov != nullptr) {
            hmd::FieldOfView fov = {};
            report.fovResult = api.getFov(handle, &fov);
            report.fov = fov;
            report.fovValid = report.fovResult == 0 && PlausibleTangent(fov.tanOut) && PlausibleTangent(fov.tanIn) &&
                              PlausibleTangent(fov.tanTop) && PlausibleTangent(fov.tanBottom);
        }
        report.closeResult = api.close(handle);
    }

    if (ownsInit && api.terminate != nullptr) report.terminateResult = api.terminate();
    return report;
}

bool HeadsetReady(const ProbeReport& report) {
    if (report.openResult < 0) return false;  // includes kNotCalled
    const DeviceInfo& info = report.handleInfo.valid ? report.handleInfo : report.info;
    return info.valid && info.status == hmd::kStatusReady;
}

void FormatCode(int32_t code, char* out, size_t size) {
    if (out == nullptr || size == 0) return;
    if (code == kNotCalled) {
        snprintf(out, size, "-");
    } else {
        snprintf(out, size, "0x%x", static_cast<unsigned>(code));
    }
}

void FormatSummary(const ProbeReport& report, char* out, size_t size) {
    if (out == nullptr || size == 0) return;
    if (!report.apiComplete) {
        snprintf(out, size, "gta5psvr: headset library functions missing");
        return;
    }
    char init[16];
    char init315[16];
    char open[16];
    FormatCode(report.initResult, init, sizeof(init));
    FormatCode(report.init315Result, init315, sizeof(init315));
    FormatCode(report.openResult, open, sizeof(open));

    const DeviceInfo& info = report.handleInfo.valid ? report.handleInfo : report.info;
    const char* verdict = "OPENED, HEADSET NOT READY";
    if (report.openResult == kNotCalled) {
        verdict = "BLOCKED AT INIT";
    } else if (report.openResult < 0) {
        verdict = "BLOCKED AT OPEN";
    } else if (HeadsetReady(report)) {
        verdict = "HEADSET READY";
    } else if (!info.valid) {
        verdict = "OPENED, NO DEVICE INFO";
    }

    if (info.valid) {
        snprintf(out, size, "gta5psvr: %s init=%s/%s open=%s status=%u panel=%ux%u", verdict, init, init315, open,
                 static_cast<unsigned>(info.status), static_cast<unsigned>(info.width),
                 static_cast<unsigned>(info.height));
    } else {
        snprintf(out, size, "gta5psvr: %s init=%s/%s open=%s", verdict, init, init315, open);
    }
}

bool IsSupportedTitle(const char* titleId) {
    if (titleId == nullptr) return false;
    for (const char* id : config::kTitleIds) {
        if (strcmp(titleId, id) == 0) return true;
    }
    return false;
}

}  // namespace gvr
