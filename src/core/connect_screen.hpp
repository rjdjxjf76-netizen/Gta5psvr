// The forced "connect your PS VR" screen: Sony's own setup dialog first, our message box if that one is refused or
// does not show, again and again until the headset is ready or the player chooses to play without VR.
// Plain logic over function pointers, so it runs on a PC against fakes.
#pragma once

#include <stdint.h>

#include "dialog_abi.hpp"
#include "probe.hpp"

namespace gvr {

struct SetupDialogApi {
    int32_t (*initialize)() = nullptr;
    int32_t (*open)(const dialog::HmdSetupParam* param) = nullptr;
    int32_t (*updateStatus)() = nullptr;
    int32_t (*getResult)(dialog::HmdSetupResult* result) = nullptr;
    int32_t (*close)() = nullptr;
    int32_t (*terminate)() = nullptr;
};

struct MessageDialogApi {
    int32_t (*initialize)() = nullptr;
    int32_t (*open)(const dialog::MessageParam* param) = nullptr;
    int32_t (*updateStatus)() = nullptr;
    int32_t (*getResult)(dialog::MessageResult* result) = nullptr;
    int32_t (*close)() = nullptr;
    int32_t (*terminate)() = nullptr;
};

enum class Answer { No, Yes, Unknown };

// All function pointers must be set. The two dialog tables may be incomplete: that screen is then skipped.
struct ConnectHost {
    SetupDialogApi setup;
    MessageDialogApi message;
    Headset (*headset)() = nullptr;
    int32_t (*headsetCode)() = nullptr;  // last error code or status behind headset(), for the text on screen
    Answer (*dialogInUse)() = nullptr;   // the game has a system dialog open
    Answer (*inBackground)() = nullptr;  // PS menu or another app in front
    Answer (*overlayShown)() = nullptr;  // the system draws something over the game
    uint64_t (*nowUs)() = nullptr;
    bool (*sleepUs)(uint32_t us) = nullptr;     // false = stop asked for
    void (*step)(const char* name) = nullptr;   // what is about to happen, a string literal
    void (*alive)() = nullptr;                  // still progressing inside that step
    void (*log)(const char* line) = nullptr;
};

enum class ConnectOutcome { Connected, PlayWithoutVr, NoScreen, Stopped };

struct ConnectReport {
    ConnectOutcome outcome = ConnectOutcome::Stopped;
    int officialShown = 0;  // how often each screen was accepted by the system
    int messageShown = 0;
    int32_t officialError = kNotCalled;  // why a screen was given up on
    int32_t messageError = kNotCalled;
};

// Blocks its thread until there is an outcome. userId < 0 (nobody signed in) skips Sony's screen, which needs a user.
[[nodiscard]] ConnectReport RunConnectScreen(const ConnectHost& host, int32_t userId);

// One box with an OK button. false = it could not be shown.
[[nodiscard]] bool ShowNotice(const ConnectHost& host, const char* text);

// The text of our own connect box. Kept short enough for a 256-byte limit.
void FormatConnectText(Headset headset, int boxesBefore, int32_t officialError, int32_t headsetCode, char* out, size_t size);

}  // namespace gvr
