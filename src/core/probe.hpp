// The headset probe as plain logic over a table of function pointers, so it runs on a PC against fakes.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "hmd_abi.hpp"

namespace gvr {

// Marks a call that never happened. No Sony error code has this value.
inline constexpr int32_t kNotCalled = INT32_MIN;

struct DeviceInfo {
    int32_t result = kNotCalled;
    bool valid = false;  // call succeeded and the panel size is plausible
    uint32_t status = 0;
    int32_t userId = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t latency90 = 0;
    uint16_t latency120 = 0;
    uint8_t hmuMount = 0;
    size_t bytesWritten = 0;  // last byte the library changed, plus one
    uint8_t raw[hmd::kInfoKnownSize] = {};
};

struct ProbeReport {
    bool apiComplete = false;
    int32_t initResult = kNotCalled;
    int32_t init315Result = kNotCalled;
    int32_t openResult = kNotCalled;  // >= 0 is the handle
    int32_t closeResult = kNotCalled;
    int32_t terminateResult = kNotCalled;
    int32_t fovResult = kNotCalled;
    bool fovValid = false;
    hmd::FieldOfView fov = {};
    DeviceInfo info;
    DeviceInfo handleInfo;
};

[[nodiscard]] bool HasRequiredFunctions(const hmd::Api& api);

[[nodiscard]] DeviceInfo DecodeDeviceInfo(const uint8_t* buffer, size_t size, int32_t result);

enum class Headset { Unknown, Ready, NotReady, NotDetected, UsbUnplugged };

[[nodiscard]] Headset HeadsetFromInfo(const DeviceInfo& info);

// Initializes, queries, opens, queries, then releases everything it acquired.
[[nodiscard]] ProbeReport RunHmdProbe(const hmd::Api& api, int32_t userId);

[[nodiscard]] bool HeadsetReady(const ProbeReport& report);

// One short line for the on-screen popup.
void FormatSummary(const ProbeReport& report, char* out, size_t size);

// "-" for a call that never happened, otherwise hex.
void FormatCode(int32_t code, char* out, size_t size);

// true for any known GTA V title ID, whatever the game version.
[[nodiscard]] bool IsSupportedTitle(const char* titleId);

}  // namespace gvr
