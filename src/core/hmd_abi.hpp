// libSceHmd types and signatures as reverse engineered by the shadPS4 emulator
// (src/core/libraries/hmd/hmd.h, hmd.cpp, hmd_error.h). NOT verified on a console by this project:
// the probe dumps the raw bytes so the layout can be compared.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gvr::hmd {

struct InitializeParam {
    void* reserved0;
    uint8_t reserved[8];
};
static_assert(sizeof(InitializeParam) == 16);

struct FieldOfView {
    float tanOut;
    float tanIn;
    float tanTop;
    float tanBottom;
};
static_assert(sizeof(FieldOfView) == 16);

// Offsets inside the device information output (32 bytes in shadPS4).
inline constexpr size_t kInfoStatus = 0;       // u32
inline constexpr size_t kInfoUserId = 4;       // s32
inline constexpr size_t kInfoWidth = 12;       // u32
inline constexpr size_t kInfoHeight = 16;      // u32
inline constexpr size_t kInfoLatency90 = 20;   // u16
inline constexpr size_t kInfoLatency120 = 22;  // u16
inline constexpr size_t kInfoHmuMount = 24;    // u8
inline constexpr size_t kInfoKnownSize = 32;

// Far more room than the known struct, so a bigger real struct cannot overflow it.
inline constexpr size_t kInfoBufferSize = 512;
inline constexpr uint8_t kInfoFill = 0xCD;

// 0 ready, 1 not ready, 2 not detected, 3 not ready (HMU disconnected)
inline constexpr uint32_t kStatusReady = 0;

inline constexpr int32_t kErrAlreadyInitialized = static_cast<int32_t>(0x81110001u);

using InitializeFn = int32_t (*)(const InitializeParam* param);
using TerminateFn = int32_t (*)();
using OpenFn = int32_t (*)(int32_t userId, int32_t type, int32_t index, void* param);
using CloseFn = int32_t (*)(int32_t handle);
using GetInfoFn = int32_t (*)(void* info);
using GetInfoByHandleFn = int32_t (*)(int32_t handle, void* info);
using GetFovFn = int32_t (*)(int32_t handle, FieldOfView* fov);

struct Api {
    InitializeFn initialize = nullptr;
    InitializeFn initialize315 = nullptr;
    TerminateFn terminate = nullptr;
    OpenFn open = nullptr;
    CloseFn close = nullptr;
    GetInfoFn getInfo = nullptr;
    GetInfoByHandleFn getInfoByHandle = nullptr;
    GetFovFn getFov = nullptr;
};

}  // namespace gvr::hmd
