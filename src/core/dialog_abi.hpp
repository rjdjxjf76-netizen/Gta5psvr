// System dialog types and codes. Where they come from:
//  - Headset setup dialog ("connect your PlayStation VR"): nicolas-riera/ALVR-PS4 (MIT), client/src/hmd_setup.cpp and
//    docs/psvr-technical-reference.md. That project reports it verified on a PS4 and a PS4 Pro, firmware 11.00 with
//    GoldHEN, in an app whose param.sfo marks it as a VR app.
//  - Message dialog: OpenOrbis include/orbis/_types/{common_dialog,msg_dialog}.h, as homebrew such as Apollo uses it.
//  - Error codes and the system service status: shadPS4 (commondialog.h, systemservice.h).
// NOT verified inside GTA V, which is not marked as a VR app. That is why there is a fallback for each screen.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gvr::dialog {

struct BaseParam {
    uint64_t size;
    uint8_t reserved[36];
    uint32_t magic;
};
static_assert(sizeof(BaseParam) == 0x30);

inline constexpr uint32_t kMagic = 0xC0D1A109u;

// The magic depends on the parameter's own address: fill it in place and do not move it afterwards.
inline void FillBase(BaseParam& base) {
    base.size = sizeof(BaseParam);
    base.magic = kMagic + static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&base));
}

// ---- headset setup dialog (libSceHmdSetupDialog)

struct HmdSetupParam {
    BaseParam base;
    uint64_t size;
    int32_t userId;  // a signed-in user
    uint8_t disableHandoverScreen;
    uint8_t reserved[40];  // the library wants zeros
    uint8_t pad[3];
};
static_assert(offsetof(HmdSetupParam, userId) == 0x38);
static_assert(offsetof(HmdSetupParam, reserved) == 0x3D);
static_assert(sizeof(HmdSetupParam) == 0x68);

struct HmdSetupResult {
    int32_t result;  // 0 headset ready, 1 cancelled by the player
    uint8_t reserved[32];
};
static_assert(sizeof(HmdSetupResult) == 0x24);

// ---- message dialog (libSceMsgDialog)

struct MessageUserParam {
    uint32_t buttonType;
    uint32_t pad;
    const char* text;
    const void* buttons;
    uint8_t reserved[24];
};
static_assert(sizeof(MessageUserParam) == 0x30);

struct MessageParam {
    BaseParam base;
    uint64_t size;
    uint32_t mode;
    uint32_t pad;
    const MessageUserParam* user;
    const void* progress;
    const void* system;
    int32_t userId;
    uint8_t reserved[40];
    uint32_t pad2;
};
static_assert(offsetof(MessageParam, user) == 0x40);
static_assert(offsetof(MessageParam, userId) == 0x58);
static_assert(sizeof(MessageParam) == 0x88);

struct MessageResult {
    uint32_t mode;
    int32_t result;  // 0 a button was pressed, 1 cancelled
    int32_t button;
    uint8_t reserved[32];
};
static_assert(sizeof(MessageResult) == 0x2C);

inline constexpr uint32_t kModeUserMessage = 1;
inline constexpr uint32_t kButtonsOk = 0;
inline constexpr uint32_t kButtonsYesNo = 1;
inline constexpr uint32_t kButtonsOkCancel = 3;
inline constexpr int32_t kButtonOkOrYes = 1;

// ---- shared

inline constexpr int32_t kStatusRunning = 2;
inline constexpr int32_t kStatusFinished = 3;

inline constexpr int32_t kErrAlreadySystemInitialized = static_cast<int32_t>(0x80B80002u);
inline constexpr int32_t kErrAlreadyInitialized = static_cast<int32_t>(0x80B80004u);
inline constexpr int32_t kErrBusy = static_cast<int32_t>(0x80B80008u);

// Our own codes, outside Sony's 0x80B8xxxx range, for ways a dialog can fail without an error.
inline constexpr int32_t kErrNeverStarted = static_cast<int32_t>(0xE0000001u);
inline constexpr int32_t kErrClosedAtOnce = static_cast<int32_t>(0xE0000002u);
inline constexpr int32_t kErrNotVisible = static_cast<int32_t>(0xE0000003u);
inline constexpr int32_t kErrSaidReadyButIsNot = static_cast<int32_t>(0xE0000004u);
inline constexpr int32_t kErrMissingFunctions = static_cast<int32_t>(0xE0000005u);

}  // namespace gvr::dialog
