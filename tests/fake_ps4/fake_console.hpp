// A small stand-in for the PS4 system: enough of libkernel and of Sony's headset and dialog libraries to run the
// plugin, strict about the parameters it is given, and scripted by a Scenario.
#pragma once

#include <stdint.h>

#include <map>
#include <set>
#include <string>
#include <utility>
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

enum class FlipStyle { SubmitAndFlip, ForWorkload, FlipAndDone, Cpu };

using Span = std::pair<uint64_t, uint64_t>;

struct PadChange {
    uint32_t buttons = 0;
    uint8_t rightX = 128;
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

    // The pretend GTA V (fake_game.cpp)
    bool gameRuns = false;
    size_t directMegabytes = 5056;
    size_t gameMegabytes = 4300;  // taken in one piece at the start
    uint32_t gameBuffers = 3;
    bool gameCountsEvents = false;  // paces itself by flip events alone, without looking at the flip status
    uint64_t gameBusyFromUs = kNever, gameBusyForUs = 0;  // one long frame
    uint32_t gameFormat = 0x80000000u;
    bool gameTiled = true;
    bool pictureReadable = true;  // the CPU may read the display buffers
    bool labelsWritable = true;   // the CPU may write the video output's buffer labels
    FlipStyle flipStyle = FlipStyle::SubmitAndFlip;
    uint32_t flipPacket = 0x68750777u;
    uint64_t gpuFrameUs = 14'000;
    uint32_t gameComputePipe = 2, gameComputeQueue = 1;
    std::set<std::string> notImported;  // called in a way that does not show in the import table
    bool codeProtected = false;         // the kernel refuses writable code
    bool sdkReadAtLoad = true;          // Sony's libraries read the SDK version when they are loaded, not later
    bool scriptTable = true;  // game version 1.00
    uint64_t scriptsFromUs = 20 * kSecond;
    bool cameraObeys = true;  // the camera functions work in first person
    bool invertedLook = false;
    Span paused = {kNever, kNever};
    Span cutscene = {kNever, kNever};
    Span inVehicle = {kNever, kNever};
    std::vector<std::pair<Span, PadChange>> pad;

    bool cameraAttached = true;
    uint64_t headSeenFromUs = 0;
    int32_t trackerError = 0;
    int32_t vrBufferError = 0;
    int32_t modeError = 0;
    bool modeNeedsOptions = false;
    int32_t compositorInitError = 0;
    int32_t compositorStartError = 0;

    std::string lastRun;  // what the crash guard's file says at the start
    std::string oldLog;   // the log as earlier runs left it
    uint64_t crashAtUs = kNever;  // the game's crash signal arrives
    bool vrSwitch = true;  // gta5psvr.vr exists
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

// One picture handed to the headset compositor.
struct PictureRecord {
    uint64_t atUs = 0;
    bool world = false;  // hung in the world, not on the system's flat screen
    bool playing = false;
    int64_t frame = 0;
    float yaw = 0, pitch = 0;
    float tangentX = 0, tangentY = 0;
    float landmarkYaw = 0, landmarkPitch = 0;  // where a fixed point of the game world appears to the player
    float offCentre = 0;                       // degrees between the picture and where the player looks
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

    std::vector<PictureRecord> pictures;
    uint32_t headsetPasses = 0, tornPasses = 0;
    uint32_t tvFlips = 0;
    uint64_t lastTvFlipUs = 0;
    uint32_t gameFrames = 0, submitDones = 0, gpuInterrupts = 0;
    uint32_t touchPadSeenByGame = 0;
    uint32_t flipEventsSeen = 0;
    uint8_t pausedStick = 128;  // the right stick as the game last read it in the pause menu
    int pedView = 0;
    uint64_t outputRate = 0;
    bool compositorRunning = false;
    std::string lastRun;  // the crash guard's file at the end
};

// Runs the plugin through one scenario in this process. Use a fresh process per scenario: the plugin keeps state.
Record RunScenario(const std::string& elfPath, const Scenario& scenario, std::string& error);
