// A small stand-in for the PS4 system: enough of libkernel and of Sony's headset and dialog libraries to run the
// plugin, strict about the parameters it is given, and scripted by a Scenario.
#pragma once

#include <stdint.h>

#include <map>
#include <set>
#include <string>
#include <vector>

#include "elf_image.hpp"
#include "virtual_time.hpp"

constexpr uint64_t kSecond = 1'000'000;
constexpr uint64_t kNever = UINT64_MAX;

enum HeadsetStatus : uint32_t { kReady = 0, kNotReady = 1, kNotDetected = 2, kUsbUnplugged = 3 };

// How Sony's own "connect your PlayStation VR" dialog behaves.
enum class Official {
    Works,
    RefusesOpen,    // Open returns officialError
    NeverStarts,    // Open succeeds, the status stays "initialized"
    Invisible,      // runs without anything on screen
    ClosesAtOnce,   // ends as "cancelled" by itself
    ClaimsReady,    // ends as "headset ready" at once, whatever the headset does
};

struct Press {
    uint64_t afterUs;  // how long the player looks at the box first
    int button;        // 1 = OK / Yes, 2 = Cancel / No, 0 = Circle (cancels the dialog)
};

struct Scenario {
    std::string name;
    std::string title = "CUSA00419";
    std::string version = "01.00";
    int32_t procInfoResult = 0;

    std::map<uint64_t, HeadsetStatus> headset = {{0, kNotDetected}};  // status from each time on
    int32_t headsetInfoError = 0;    // sceHmdGetDeviceInformation fails with this
    int32_t headsetInitError = 0;
    int headsetOpenFailures = 0;     // first opens that fail

    Official official = Official::Works;
    int32_t officialError = 0;
    std::vector<uint64_t> cancelOfficialAfterUs;  // one per time it is shown; missing = the player never cancels
    std::vector<Press> boxPresses;                // one per message box; missing = the player never presses
    int32_t boxError = 0;                         // sceMsgDialogOpen fails with this
    uint64_t dialogsRefusedUntilUs = 0;           // both dialogs fail until then: too early in the game's start

    bool systemStatusWorks = true;
    bool overlayFlagWorks = true;
    uint64_t gameDialogUntilUs = 0;     // the game has a dialog of its own open until then
    bool gameOwnsMessageLibrary = false;
    uint64_t inBackgroundUntilUs = 0;
    uint64_t userKnownFromUs = 0;
    bool commonDialogStartedByGame = true;
    size_t flexibleMemory = 64u * 1024 * 1024;

    std::set<std::string> missingLibraries;   // loading fails
    std::set<std::string> missingFunctions;   // sceKernelDlsym fails
    std::string hangsIn;                      // this function never returns
    bool logFolderWritable = true;

    uint64_t runForUs = 600 * kSecond;
};

struct Popup {
    uint64_t atUs;
    std::string text;
};

struct Shown {
    std::string kind;  // "official" or "box"
    uint64_t openedUs;
    uint64_t closedUs;  // kNever while open
    std::string text;
    uint32_t buttons;
};

struct Record {
    std::vector<Popup> popups;
    std::vector<Shown> screens;
    std::vector<std::string> log;
    std::vector<std::string> mistakes;  // things a real console would punish
    std::set<std::string> loaded;
    std::map<std::string, int> priorities;
    int headsetOpens = 0;
    bool allThreadsEnded = false;
};

// Runs the plugin through one scenario in this process. Use a fresh process per scenario: the plugin keeps state.
Record RunScenario(const std::string& elfPath, const Scenario& scenario, std::string& error);
