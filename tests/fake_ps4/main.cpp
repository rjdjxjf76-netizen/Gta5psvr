// Runs the compiled plugin through every situation the connect screen has to survive.
//   fake_ps4 out/gta5psvr.elf [-v] [part of a scenario name]
// What this proves: the plugin's own code, as compiled for the PS4, does the right calls in the right order.
// What it cannot prove: that Sony's libraries accept them inside GTA V. Only a console can.

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "fake_console.hpp"

namespace {

constexpr uint32_t kOkOnly = 0;
constexpr uint32_t kYesNo = 1;
constexpr uint32_t kOkCancel = 3;

int g_failures = 0;

#define EXPECT(condition)                                                      \
    do {                                                                       \
        if (!(condition)) {                                                    \
            printf("    FAIL line %d: %s\n", __LINE__, #condition);            \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

struct Case {
    Scenario scenario;
    std::function<void(const Record&)> check;
};

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

int CountPopups(const Record& r, const char* part) {
    int count = 0;
    for (const Popup& popup : r.popups) count += Has(popup.text, part) ? 1 : 0;
    return count;
}

const Shown* Screen(const Record& r, size_t index) {
    static const Shown none{"nothing", kNever, kNever, "", 99};
    return index < r.screens.size() ? &r.screens[index] : &none;
}

bool Between(uint64_t value, uint64_t low, uint64_t high) { return value >= low && value <= high; }

// The first thing a player sees, in nearly every scenario: the first screen within 20 s of starting the game.
void ExpectScreenEarly(const Record& r) { EXPECT(Between(Screen(r, 0)->openedUs, 5 * kSecond, 20 * kSecond)); }

// The scenarios without a pretend GTA V end here: the headset is open, but there is no picture to put into it.
void ExpectReadyBox(const Record& r, size_t index) {
    EXPECT(Screen(r, index)->kind == "box");
    EXPECT(Screen(r, index)->buttons == kOkOnly);
    EXPECT(Has(Screen(r, index)->text, "is connected, but the VR picture did not start"));
    EXPECT(Has(Screen(r, index)->text, "0xE0000101"));
    EXPECT(r.headsetOpens == 1);
}

// ---- the picture in the headset

std::vector<PictureRecord> PicturesBetween(const Record& r, uint64_t from, uint64_t to) {
    std::vector<PictureRecord> found;
    for (const PictureRecord& picture : r.pictures) {
        if (Between(picture.atUs, from, to)) found.push_back(picture);
    }
    return found;
}

float Apart(float a, float b) {
    float difference = fabsf(a - b);
    while (difference > 180) difference = fabsf(difference - 360);
    return difference;
}

// VR came up, the picture kept flowing, and nothing went to the TV any more.
void ExpectVr(const Record& r, const Scenario& s) {
    EXPECT(CountPopups(r, "GTA V is in VR now") == 1);
    EXPECT(r.compositorRunning && r.outputRate == 13);
    EXPECT(r.tornPasses == 0);
    const std::vector<PictureRecord> last = PicturesBetween(r, s.runForUs - 10 * kSecond, s.runForUs);
    EXPECT(last.size() >= 250 && last.size() <= 320);  // 30 a second
    EXPECT(r.lastTvFlipUs < s.runForUs - 20 * kSecond);
    EXPECT(r.headsetPasses > 100);
    EXPECT(r.submitDones + 2 >= r.gameFrames);
    EXPECT(r.flipEventsSeen <= r.gameFrames + 20);  // the compositor's flips are none of the game's business
    EXPECT(r.log.size() < 420);  // nothing is logged per frame
    EXPECT(CountPopups(r, "gta5psvr check: ") == 1);
}

// Head look: a fixed point of the game world must not move for the player while only the head turns.
void ExpectStillWorld(const Record& r, uint64_t from, uint64_t to, float worst, float offCentre) {
    const std::vector<PictureRecord> pictures = PicturesBetween(r, from, to);
    EXPECT(pictures.size() > 20);
    if (pictures.empty()) return;
    float moved = 0, off = 0, low = 1000, high = -1000;
    for (const PictureRecord& p : pictures) {
        EXPECT(p.world && p.playing);
        moved = fmaxf(moved, fmaxf(Apart(p.landmarkYaw, pictures[0].landmarkYaw),
                                   Apart(p.landmarkPitch, pictures[0].landmarkPitch)));
        off = fmaxf(off, p.offCentre);
        low = fminf(low, p.yaw);
        high = fmaxf(high, p.yaw);
        EXPECT(fabsf(p.tangentY - 0.4663f) < 0.01f && fabsf(p.tangentX - 0.8290f) < 0.02f);  // 50 degrees, 16:9
    }
    if (moved > worst || off > offCentre) printf("    world moved %.2f, picture off centre by %.2f degrees\n", moved, off);
    EXPECT(moved <= worst);
    EXPECT(off <= offCentre);
    if (to - from >= 10 * kSecond) EXPECT(high - low > 30);  // the head did turn
}

// The picture is a screen that stays where it is.
void ExpectFixedScreen(const Record& r, uint64_t from, uint64_t to) {
    const std::vector<PictureRecord> pictures = PicturesBetween(r, from, to);
    EXPECT(pictures.size() > 20);
    for (const PictureRecord& p : pictures) {
        EXPECT(p.world && p.pitch == 0 && Apart(p.yaw, pictures[0].yaw) < 0.01f);
        EXPECT(fabsf(p.tangentY - 0.45f) < 0.001f);
    }
}

// VR failed or was not started, and GTA V goes on as if nothing had happened.
void ExpectTv(const Record& r, const Scenario& s, const char* text) {
    EXPECT(!r.screens.empty() && Has(r.screens.back().text, text));
    EXPECT(!r.compositorRunning && r.outputRate == 3);
    EXPECT(r.lastTvFlipUs > s.runForUs - kSecond);
    EXPECT(r.gameFrames > (s.runForUs / kSecond - 10) * 25);
}

std::vector<Case> AllCases() {
    std::vector<Case> cases;
    const auto add = [&](const char* name, const std::function<void(Scenario&)>& set,
                         const std::function<void(const Record&)>& check) {
        Case entry;
        entry.scenario.name = name;
        set(entry.scenario);
        entry.check = check;
        cases.push_back(entry);
    };

    add("headset plugged in after a minute",
        [](Scenario& s) {
            s.headset = {{0, kNotDetected}, {58 * kSecond, kNotReady}, {60 * kSecond, kReady}};
            s.boxPresses = {{3 * kSecond, 1}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(r.screens.size() == 2);
            EXPECT(Screen(r, 0)->kind == "official");
            EXPECT(Between(Screen(r, 0)->closedUs, 60 * kSecond, 61 * kSecond));
            ExpectReadyBox(r, 1);
            EXPECT(r.allThreadsEnded);
        });

    add("headset is on already",
        [](Scenario& s) {
            s.headset = {{0, kReady}};
            s.boxPresses = {{3 * kSecond, 1}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(r.screens.size() == 1);
            ExpectReadyBox(r, 0);
            EXPECT(r.allThreadsEnded);
        });

    add("headset is just powering on",
        [](Scenario& s) {
            s.headset = {{0, kNotReady}, {11 * kSecond, kReady}};
            s.boxPresses = {{kSecond, 1}};
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 1);
            ExpectReadyBox(r, 0);
        });

    add("player cancels and plays without VR",
        [](Scenario& s) {
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{2 * kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(r.screens.size() == 2);
            EXPECT(Screen(r, 1)->buttons == kYesNo);
            EXPECT(CountPopups(r, "playing without VR") == 1);
            EXPECT(r.headsetOpens == 0);
            EXPECT(r.allThreadsEnded);
        });

    add("player cancels twice, goes back, connects",
        [](Scenario& s) {
            s.cancelOfficialAfterUs = {5 * kSecond, 4 * kSecond};
            s.boxPresses = {{2 * kSecond, 1}, {2 * kSecond, 1}, {2 * kSecond, 1}};
            s.headset = {{0, kUsbUnplugged}, {50 * kSecond, kReady}};
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 6);
            EXPECT(Screen(r, 0)->kind == "official" && Screen(r, 2)->kind == "official" && Screen(r, 4)->kind == "official");
            ExpectReadyBox(r, 5);
        });

    add("headset turned on while the question is up",
        [](Scenario& s) {
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.headset = {{0, kNotDetected}, {30 * kSecond, kReady}};
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 3);
            EXPECT(Between(Screen(r, 1)->closedUs, 30 * kSecond, 31 * kSecond));
            ExpectReadyBox(r, 2);
        });

    add("PS4 refuses Sony's screen: ours takes over",
        [](Scenario& s) {
            s.official = Official::RefusesOpen;
            s.officialError = static_cast<int32_t>(0x80B8000F);
            s.boxPresses = {{10 * kSecond, 1}};
            s.headset = {{0, kNotDetected}, {60 * kSecond, kReady}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(r.screens.size() == 3);
            EXPECT(Screen(r, 0)->kind == "box" && Screen(r, 0)->buttons == kOkCancel);
            EXPECT(Has(Screen(r, 0)->text, "Connect your PlayStation VR"));
            EXPECT(Has(Screen(r, 0)->text, "0x80b8000f"));
            EXPECT(!Has(Screen(r, 0)->text, "Still waiting"));
            EXPECT(Has(Screen(r, 1)->text, "Still waiting"));
            EXPECT(Between(Screen(r, 1)->closedUs, 60 * kSecond, 61 * kSecond));  // closes by itself
            ExpectReadyBox(r, 2);
        });

    add("Sony's screen is accepted but never appears",
        [](Scenario& s) {
            s.official = Official::Invisible;
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 1);
            EXPECT(Screen(r, 0)->kind == "box" && Has(Screen(r, 0)->text, "Connect your PlayStation VR"));
            EXPECT(Between(Screen(r, 0)->openedUs, 30 * kSecond, 40 * kSecond));
            EXPECT(CountPopups(r, "playing without VR") == 1);
        });

    add("Sony's screen never starts",
        [](Scenario& s) {
            s.official = Official::NeverStarts;
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 1);
            EXPECT(Between(Screen(r, 0)->openedUs, 15 * kSecond, 30 * kSecond));
        });

    add("Sony's screen closes itself at once",
        [](Scenario& s) {
            s.official = Official::ClosesAtOnce;
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(r.screens.size() == 1);
            EXPECT(Screen(r, 0)->buttons == kOkCancel);
        });

    add("Sony's screen claims a headset that is not there",
        [](Scenario& s) {
            s.official = Official::ClaimsReady;
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(r.screens.size() == 1);
            EXPECT(Screen(r, 0)->buttons == kOkCancel);
            EXPECT(r.headsetOpens == 0);
        });

    add("dialogs refused early in the game's start",
        [](Scenario& s) {
            s.dialogsRefusedUntilUs = 14 * kSecond;
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(Screen(r, 0)->kind == "official");
        });

    add("dialogs refused for the first two minutes",
        [](Scenario& s) {
            s.dialogsRefusedUntilUs = 120 * kSecond;
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{kSecond, 2}};
        },
        [](const Record& r) {
            EXPECT(CountPopups(r, "connect your PS VR") >= 2);
            EXPECT(Screen(r, 0)->kind == "official");
            EXPECT(Between(Screen(r, 0)->openedUs, 120 * kSecond, 170 * kSecond));
        });

    add("Sony's screen refused at first, works later",
        [](Scenario& s) {
            s.dialogsRefusedUntilUs = 18 * kSecond;  // our own box opens on a retry, Sony's is asked again after it
            s.boxPresses = {{5 * kSecond, 1}, {kSecond, 1}};
            s.headset = {{0, kNotDetected}, {60 * kSecond, kReady}};
        },
        [](const Record& r) {
            EXPECT(Screen(r, 0)->kind == "box" && Screen(r, 1)->kind == "official");
            ExpectReadyBox(r, 2);
        });

    add("no headset dialog library",
        [](Scenario& s) {
            s.missingLibraries = {"libSceHmdSetupDialog"};
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(r.screens.size() == 1);
        });

    add("one headset dialog function missing",
        [](Scenario& s) {
            s.missingFunctions = {"sceHmdSetupDialogClose"};
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(Screen(r, 0)->kind == "box");
        });

    add("both screens refused: popups",
        [](Scenario& s) {
            s.official = Official::RefusesOpen;
            s.officialError = static_cast<int32_t>(0x80B8000F);
            s.boxError = static_cast<int32_t>(0x80B80009);
            s.headset = {{0, kNotDetected}, {100 * kSecond, kReady}};
        },
        [](const Record& r) {
            EXPECT(r.screens.empty());
            EXPECT(CountPopups(r, "connect your PS VR") >= 2);
            EXPECT(CountPopups(r, "0x80b8000f / 0x80b80009") >= 2);
            EXPECT(CountPopups(r, "0xE0000101") == 1);
            EXPECT(r.headsetOpens == 1);
            EXPECT(r.allThreadsEnded);
        });

    add("too little memory for a dialog: popups",
        [](Scenario& s) { s.flexibleMemory = 256 * 1024; },
        [](const Record& r) {
            EXPECT(r.screens.empty());
            EXPECT(CountPopups(r, "connect your PS VR") == 10);
            EXPECT(r.allThreadsEnded);
        });

    add("optional kernel functions cannot be found",
        [](Scenario& s) {
            s.missingFunctions = {"sceKernelAvailableFlexibleMemorySize", "sceKernelGetSystemSwVersion",
                                  "sceKernelGetCompiledSdkVersion"};
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(Screen(r, 0)->kind == "official");
        });

    add("no headset library: Sony's screen still works",
        [](Scenario& s) {
            s.missingLibraries = {"libSceHmd"};
            s.headset = {{0, kNotDetected}, {40 * kSecond, kReady}};
            s.boxPresses = {{kSecond, 1}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(Screen(r, 0)->kind == "official");
            EXPECT(Has(Screen(r, 1)->text, "could not open it"));
        });

    add("headset cannot be read and Sony's screen is refused",
        [](Scenario& s) {
            s.headsetInfoError = static_cast<int32_t>(0x81110016);
            s.official = Official::RefusesOpen;
            s.officialError = static_cast<int32_t>(0x80B8000F);
            s.boxPresses = {{5 * kSecond, 1}, {kSecond, 1}};
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 2);
            EXPECT(Has(Screen(r, 0)->text, "0x81110016"));
            EXPECT(Has(Screen(r, 1)->text, "could not open it"));
            EXPECT(r.allThreadsEnded);
        });

    add("the game has a dialog of its own open",
        [](Scenario& s) {
            s.gameDialogUntilUs = 70 * kSecond;
            s.headset = {{0, kNotDetected}, {90 * kSecond, kReady}};
            s.boxPresses = {{kSecond, 1}};
        },
        [](const Record& r) {
            EXPECT(Screen(r, 0)->kind == "official");
            EXPECT(Between(Screen(r, 0)->openedUs, 70 * kSecond, 73 * kSecond));
            ExpectReadyBox(r, 1);
        });

    add("the game holds the message library",
        [](Scenario& s) {
            s.gameOwnsMessageLibrary = true;
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(Screen(r, 0)->kind == "box" && Screen(r, 0)->buttons == kOkCancel);
            EXPECT(r.allThreadsEnded);
        });

    add("PS menu in front at first",
        [](Scenario& s) {
            s.inBackgroundUntilUs = 45 * kSecond;
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{kSecond, 2}};
        },
        [](const Record& r) { EXPECT(Between(Screen(r, 0)->openedUs, 45 * kSecond, 47 * kSecond)); });

    add("system status cannot be read",
        [](Scenario& s) {
            s.systemStatusWorks = false;
            s.headset = {{0, kNotDetected}, {30 * kSecond, kReady}};
            s.boxPresses = {{kSecond, 1}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(Screen(r, 0)->kind == "official");
            ExpectReadyBox(r, 1);
        });

    add("system never admits a dialog is on screen",
        [](Scenario& s) {
            s.overlayFlagWorks = false;
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) {
            EXPECT(Screen(r, 0)->kind == "official");
            EXPECT(Screen(r, 1)->kind == "box" && Screen(r, 1)->buttons == kOkCancel);
        });

    add("user service is late",
        [](Scenario& s) {
            s.userKnownFromUs = 14 * kSecond;
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{kSecond, 2}};
        },
        [](const Record& r) { EXPECT(Screen(r, 0)->kind == "official"); });

    add("nobody is signed in",
        [](Scenario& s) {
            s.userKnownFromUs = kNever;
            s.boxPresses = {{5 * kSecond, 2}};
        },
        [](const Record& r) { EXPECT(Screen(r, 0)->kind == "box"); });

    add("the game never started the system dialogs",
        [](Scenario& s) {
            s.commonDialogStartedByGame = false;
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{kSecond, 2}};
        },
        [](const Record& r) {
            ExpectScreenEarly(r);
            EXPECT(Screen(r, 0)->kind == "official");
        });

    add("opening the headset fails at first",
        [](Scenario& s) {
            s.headset = {{0, kReady}};
            s.headsetOpenFailures = 3;
            s.boxPresses = {{kSecond, 1}};
        },
        [](const Record& r) { ExpectReadyBox(r, 0); });

    add("opening the headset never works",
        [](Scenario& s) {
            s.headset = {{0, kReady}};
            s.headsetOpenFailures = 1000;
            s.boxPresses = {{kSecond, 1}};
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 1);
            EXPECT(Has(Screen(r, 0)->text, "could not open it"));
            EXPECT(Has(Screen(r, 0)->text, "0x81110004"));
            EXPECT(r.allThreadsEnded);
        });

    for (const char* title : {"CUSA00411", "CUSA00880"}) {
        for (const char* version : {"01.00", "01.33", "01.57"}) {
            add("other disc or update",
                [&](Scenario& s) {
                    s.name = std::string(title) + " " + version;
                    s.title = title;
                    s.version = version;
                    s.cancelOfficialAfterUs = {5 * kSecond};
                    s.boxPresses = {{kSecond, 2}};
                },
                [](const Record& r) {
                    ExpectScreenEarly(r);
                    EXPECT(Screen(r, 0)->kind == "official");
                });
        }
    }

    add("GoldHEN cannot say which game runs",
        [](Scenario& s) {
            s.procInfoResult = -1;
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{kSecond, 2}};
        },
        [](const Record& r) { EXPECT(Screen(r, 0)->kind == "official"); });

    add("some other game",
        [](Scenario& s) { s.title = "CUSA12345"; },
        [](const Record& r) {
            EXPECT(r.screens.empty() && r.loaded.empty());
            EXPECT(CountPopups(r, "CUSA12345") == 1);
            EXPECT(r.allThreadsEnded);
        });

    add("log folder cannot be written",
        [](Scenario& s) {
            s.logFolderWritable = false;
            s.cancelOfficialAfterUs = {5 * kSecond};
            s.boxPresses = {{kSecond, 2}};
        },
        [](const Record& r) {
            EXPECT(r.log.empty());
            EXPECT(Screen(r, 0)->kind == "official");
        });

    add("player leaves the screen up for two hours",
        [](Scenario& s) { s.runForUs = 7200 * kSecond; },
        [](const Record& r) {
            EXPECT(r.screens.size() == 1);
            EXPECT(Screen(r, 0)->kind == "official" && Screen(r, 0)->closedUs == kNever);
            EXPECT(r.popups.size() == 2);
            EXPECT(r.log.size() < 320);  // no line per frame
        });

    add("player leaves our own box up for two hours",
        [](Scenario& s) {
            s.missingLibraries = {"libSceHmdSetupDialog"};
            s.runForUs = 7200 * kSecond;
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 1 && Screen(r, 0)->closedUs == kNever);
            EXPECT(r.popups.size() == 2);
            EXPECT(r.log.size() < 320);
        });

    for (const char* function : {"sceKernelLoadStartModule", "sceSysmoduleLoadModule", "sceHmdInitialize",
                                 "sceCommonDialogInitialize", "sceHmdSetupDialogInitialize", "sceHmdSetupDialogOpen",
                                 "sceHmdSetupDialogUpdateStatus"}) {
        add("hangs",
            [&](Scenario& s) {
                s.name = std::string("hangs in ") + function;
                s.hangsIn = function;
                s.runForUs = 120 * kSecond;
            },
            [](const Record& r) { EXPECT(CountPopups(r, "STUCK while") == 1); });
    }

    // From here on GTA V runs. The headset is on, the connect screen passes by itself, VR starts at about 11 s.
    const auto addVr = [&](const char* name, const std::function<void(Scenario&)>& set,
                           const std::function<void(const Record&, const Scenario&)>& check) {
        Case entry;
        Scenario& s = entry.scenario;
        s.name = std::string("VR: ") + name;
        s.gameRuns = true;
        s.headset = {{0, kReady}};
        s.boxPresses = {{kSecond, 1}, {kSecond, 1}, {kSecond, 1}};
        s.runForUs = 60 * kSecond;
        set(s);
        entry.check = [check, s](const Record& r) { check(r, s); };
        cases.push_back(entry);
    };

    addVr("head look on version 1.00", [](Scenario&) {},
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              EXPECT(CountPopups(r, "head look is on") == 1);
              ExpectFixedScreen(r, 15 * kSecond, 19 * kSecond);  // the scripts are not running yet
              ExpectStillWorld(r, 30 * kSecond, 60 * kSecond, 0.5f, 6.0f);
              EXPECT(r.pedView == 4);
              EXPECT(r.lastRun == "-\n");
          });
    addVr("the game ignores the camera functions", [](Scenario& s) { s.cameraObeys = false; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 30 * kSecond, 60 * kSecond, 0.5f, 20.0f);
          });
    addVr("the game ignores the camera functions and look is inverted",
          [](Scenario& s) {
              s.cameraObeys = false;
              s.invertedLook = true;
          },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 35 * kSecond, 60 * kSecond, 0.5f, 20.0f);
          });
    addVr("turning with the right stick",
          [](Scenario& s) { s.pad = {{{35 * kSecond, 36 * kSecond}, {0, 255}}}; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 28 * kSecond, 34'900'000, 0.5f, 6.0f);
              ExpectStillWorld(r, 36'200'000, 60 * kSecond, 0.5f, 6.0f);
              const auto before = PicturesBetween(r, 34 * kSecond, 34'900'000);
              const auto after = PicturesBetween(r, 36'200'000, 37 * kSecond);
              // Turning right by 130 degrees moves the world 130 degrees to the left.
              const float turned = before.empty() || after.empty() ? 0 : Apart(after[0].landmarkYaw, before[0].landmarkYaw);
              EXPECT(turned > 120 && turned < 140);
          });
    addVr("pause menu",
          [](Scenario& s) {
              s.paused = {35 * kSecond, 45 * kSecond};
              s.pad = {{{35 * kSecond, 45 * kSecond}, {0, 200}}};
          },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              EXPECT(r.pausedStick == 200);  // the map is moved with the right stick
              ExpectStillWorld(r, 28 * kSecond, 34'900'000, 0.5f, 6.0f);
              ExpectFixedScreen(r, 35'500'000, 44'900'000);
              ExpectStillWorld(r, 45'500'000, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("film scene",
          [](Scenario& s) { s.cutscene = {35 * kSecond, 45 * kSecond}; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectFixedScreen(r, 35'300'000, 44'900'000);
              ExpectStillWorld(r, 45'500'000, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("driving",
          [](Scenario& s) { s.inVehicle = {35 * kSecond, 50 * kSecond}; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 28 * kSecond, 34'900'000, 0.5f, 6.0f);
              for (const PictureRecord& p : PicturesBetween(r, 36 * kSecond, 49 * kSecond)) {
                  EXPECT(p.world && p.offCentre < 6);
              }
              ExpectStillWorld(r, 50'500'000, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("long press on the touch pad recentres the screen",
          [](Scenario& s) {
              s.scriptTable = false;
              s.pad = {{{40 * kSecond, 42 * kSecond}, {0x100000, 128}}};
          },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectFixedScreen(r, 30 * kSecond, 40'900'000);
              ExpectFixedScreen(r, 41'200'000, 60 * kSecond);
              const auto before = PicturesBetween(r, 40 * kSecond, 40'900'000);
              const auto after = PicturesBetween(r, 41'200'000, 42 * kSecond);
              EXPECT(!before.empty() && !after.empty() && Apart(before[0].yaw, after[0].yaw) > 3);
              EXPECT(r.touchPadSeenByGame > 0);
          });
    addVr("the touch pad belongs to the plugin during head look",
          [](Scenario& s) { s.pad = {{{40 * kSecond, 42 * kSecond}, {0x100000, 128}}}; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              EXPECT(r.touchPadSeenByGame == 0);
          });
    for (const char* version : {"01.33", "01.57"}) {
        addVr("newer game version",
              [&](Scenario& s) {
                  s.name += std::string(" ") + version;
                  s.version = version;
                  s.scriptTable = false;
                  s.runForUs = 120 * kSecond;
              },
              [](const Record& r, const Scenario& s) {
                  ExpectVr(r, s);
                  EXPECT(CountPopups(r, "head look only works on game version 1.00") == 1);
                  ExpectFixedScreen(r, 20 * kSecond, 120 * kSecond);
              });
    }
    addVr("no PlayStation Camera", [](Scenario& s) { s.cameraAttached = false; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 40 * kSecond, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("the camera sees the headset late", [](Scenario& s) { s.headSeenFromUs = 45 * kSecond; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              for (const PictureRecord& p : PicturesBetween(r, 20 * kSecond, 44 * kSecond)) EXPECT(!p.world);
              EXPECT(CountPopups(r, "camera cannot see your headset") == 1);
              ExpectStillWorld(r, 47 * kSecond, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("head tracking refused", [](Scenario& s) { s.trackerError = static_cast<int32_t>(0x81260806); },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              EXPECT(CountPopups(r, "no head tracking (tracker start, 0x81260806)") == 1);
              for (const PictureRecord& p : r.pictures) EXPECT(!p.world);
          });
    for (const FlipStyle style : {FlipStyle::ForWorkload, FlipStyle::FlipAndDone, FlipStyle::Cpu}) {
        addVr("other way of flipping",
              [&](Scenario& s) {
                  s.name += " " + std::to_string(static_cast<int>(style));
                  s.flipStyle = style;
              },
              [](const Record& r, const Scenario& s) {
                  ExpectVr(r, s);
                  ExpectStillWorld(r, 30 * kSecond, 60 * kSecond, 0.5f, 6.0f);
              });
    }
    for (const uint32_t packet : {0x68750778u, 0x68750780u, 0x68750781u, 0x12345678u}) {
        addVr("flip packet",
              [&](Scenario& s) {
                  char text[16];
                  snprintf(text, sizeof(text), " %08x", packet);
                  s.name += text;
                  s.flipPacket = packet;
              },
              [packet](const Record& r, const Scenario& s) {
                  ExpectVr(r, s);
                  const bool interrupt = packet == 0x68750780u || packet == 0x68750781u;
                  EXPECT(interrupt ? r.gpuInterrupts > 1000 : r.gpuInterrupts == 0);
              });
    }
    addVr("two display buffers", [](Scenario& s) { s.gameBuffers = 2; },
          [](const Record& r, const Scenario& s) {
              EXPECT(CountPopups(r, "GTA V is in VR now") == 1 && r.compositorRunning);
              ExpectStillWorld(r, 30 * kSecond, s.runForUs, 0.5f, 6.0f);
          });
    for (const uint32_t style : {0u, 1u, 2u, 3u}) {
        for (const uint64_t from : {uint64_t{0}, 10'900'000ul, 11'000'000ul, 11'010'000ul}) {
            const bool counts = style >= 2;
            const uint32_t buffers = 2 + style % 2;
            addVr(counts ? "the game counts flip events" : "the game checks the flip status",
                  [&](Scenario& s) {
                      s.name += ", " + std::to_string(buffers) + " buffers, busy at " + std::to_string(from / 1000) + " ms";
                      s.gameCountsEvents = counts;
                      s.gameBuffers = buffers;
                      if (from != 0) s.gameBusyFromUs = from;
                      s.gameBusyForUs = 200'000;
                      s.gpuFrameUs = 9'000;
                  },
                  [](const Record& r, const Scenario& s) {
                      EXPECT(CountPopups(r, "GTA V is in VR now") == 1 && r.compositorRunning);
                      EXPECT(PicturesBetween(r, s.runForUs - 10 * kSecond, s.runForUs).size() >= 250);
                  });
        }
    }
    addVr("the game counts flip events, VR fails",
          [](Scenario& s) {
              s.gameCountsEvents = true;
              s.compositorInitError = 1;
          },
          [](const Record& r, const Scenario& s) { ExpectTv(r, s, "VR compositor"); });
    addVr("red and blue swapped", [](Scenario& s) { s.gameFormat = 0x80002200u; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 30 * kSecond, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("linear display buffers", [](Scenario& s) { s.gameTiled = false; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 30 * kSecond, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("the CPU cannot read the picture", [](Scenario& s) { s.pictureReadable = false; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 30 * kSecond, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("only the GPU can release the buffer on the TV", [](Scenario& s) { s.labelsWritable = false; },
          [](const Record& r, const Scenario& s) { ExpectVr(r, s); });
    addVr("unknown picture format", [](Scenario& s) { s.gameFormat = 0xC1060000u; },
          [](const Record& r, const Scenario& s) { ExpectTv(r, s, "GTA V's picture format"); });
    for (const auto& [pipe, queue] : {std::pair<uint32_t, uint32_t>{5, 5}, {4, 4}, {6, 7}}) {
        addVr("the game uses our compute queue",
              [&](Scenario& s) {
                  s.name += " " + std::to_string(pipe);
                  s.gameComputePipe = pipe;
                  s.gameComputeQueue = queue;
              },
              [](const Record& r, const Scenario& s) { ExpectVr(r, s); });
    }
    addVr("output mode wants options", [](Scenario& s) { s.modeNeedsOptions = true; },
          [](const Record& r, const Scenario& s) { ExpectVr(r, s); });
    addVr("output mode refused", [](Scenario& s) { s.modeError = static_cast<int32_t>(0x80290001); },
          [](const Record& r, const Scenario& s) {
              ExpectTv(r, s, "VR output mode");
              EXPECT(Has(r.screens.back().text, "0x80290001"));
          });
    addVr("VR buffers refused", [](Scenario& s) { s.vrBufferError = static_cast<int32_t>(0x80290001); },
          [](const Record& r, const Scenario& s) { ExpectTv(r, s, "VR buffers"); });
    addVr("compositor refused", [](Scenario& s) { s.compositorInitError = 1; },
          [](const Record& r, const Scenario& s) { ExpectTv(r, s, "VR compositor"); });
    addVr("compositor refuses every picture",
          [](Scenario& s) { s.compositorStartError = static_cast<int32_t>(0x81110099); },
          [](const Record& r, const Scenario& s) {
              ExpectTv(r, s, "VR picture");
              EXPECT(Has(r.screens.back().text, "0x81110099"));
          });
    const auto hideImports = [](Scenario& s) {
        s.notImported = {"sceVideoOutOpen", "sceVideoOutRegisterBuffers", "sceVideoOutAddFlipEvent", "sceVideoOutSetFlipRate",
                         "sceVideoOutSubmitFlip", "sceVideoOutGetFlipStatus", "sceGnmSubmitAndFlipCommandBuffers",
                         "sceGnmSubmitAndFlipCommandBuffersForWorkload", "sceGnmRequestFlipAndSubmitDone",
                         "sceGnmMapComputeQueue", "scePadReadState", "sceKernelWaitEqueue",
                         "sceKernelAllocateDirectMemory"};
    };
    addVr("nothing shows in the import table: functions are redirected", hideImports,
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 30 * kSecond, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("the game's drawing calls are not found",
          [&](Scenario& s) {
              hideImports(s);
              s.codeProtected = true;
          },
          [](const Record& r, const Scenario& s) {
              ExpectTv(r, s, "GTA V's drawing calls");
              EXPECT(Has(r.screens.back().text, "0xE0000101"));
          });
    addVr("Sony's libraries ask for the SDK version late", [](Scenario& s) { s.sdkReadAtLoad = false; },
          [](const Record& r, const Scenario& s) { ExpectVr(r, s); });
    addVr("the game's code is write-protected: no head look",
          [](Scenario& s) {
              s.codeProtected = true;
              s.sdkReadAtLoad = false;
          },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              EXPECT(CountPopups(r, "no head look (the game's code is write-protected") == 1);
              ExpectFixedScreen(r, 20 * kSecond, 60 * kSecond);
          });
    addVr("the game wants all memory", [](Scenario& s) { s.gameMegabytes = 5050; },
          [](const Record& r, const Scenario& s) {
              ExpectTv(r, s, "memory for VR");
              EXPECT(Has(r.screens.back().text, "0xE0000103"));
          });
    addVr("the game leaves 40 MB", [](Scenario& s) { s.gameMegabytes = 5016; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              EXPECT(CountPopups(r, "no head tracking (memory for head tracking, 0xE0000103)") == 1);
          });
    addVr("the game leaves just enough memory", [](Scenario& s) { s.gameMegabytes = 4950; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              ExpectStillWorld(r, 30 * kSecond, 60 * kSecond, 0.5f, 6.0f);
          });
    addVr("headset switched off and on again",
          [](Scenario& s) {
              s.headset = {{0, kReady}, {30 * kSecond, kNotReady}, {50 * kSecond, kReady}};
              s.runForUs = 90 * kSecond;
          },
          [](const Record& r, const Scenario& s) {
              EXPECT(CountPopups(r, "GTA V is in VR now") == 2);
              EXPECT(CountPopups(r, "back on the TV") == 1);
              EXPECT(PicturesBetween(r, 38 * kSecond, 50 * kSecond).empty());
              EXPECT(r.compositorRunning && r.headsetOpens == 2 && r.tornPasses == 0);
              ExpectStillWorld(r, 60 * kSecond, s.runForUs, 0.5f, 6.0f);
          });
    // Safe mode: the game must not be touched in any way.
    const auto expectSafe = [](const Record& r, const Scenario& s, const char* text) {
        ExpectTv(r, s, "");
        EXPECT(Has(r.screens[0].text, text) && Has(r.screens[0].text, "reg 1 flip 1/1/1/1 wait 1"));
        EXPECT(r.screens.size() == (s.oldLog.empty() ? 1u : 3u) && r.pictures.empty() && r.headsetOpens == 0);
        EXPECT(r.loaded.count("libSceHmd") == 0 && r.loaded.count("libSceVrTracker") == 0);
        EXPECT(r.lastRun == s.lastRun);
        for (const std::string& line : r.log) EXPECT(!Has(line, "] hooks:") && !Has(line, "] memory: 72"));
    };
    const std::string crashed = "==== gta5psvr 0.06: plugin_load reached ====\nhooks: eboot.bin, 3 segments\n"
                                "step: starting head tracking\ncall a\ncall b\ntracker start on pipe 4 queue 4: 0x0\n"
                                "==== gta5psvr 0.07: plugin_load reached ====\ntelling: Last log lines|hooks: x|step: y\n";
    for (const char* record : {"Mstarting the game\n", "Tstarting head tracking\n", "Dstarting the headset compositor\n",
                               "Shooking up the game camera\n"}) {
        addVr("safe after a crash", [&](Scenario& s) {
                  s.name += std::string(" ") + record[0];
                  s.lastRun = record;
                  s.oldLog = crashed;
              },
              [=](const Record& r, const Scenario& s) {
                  expectSafe(r, s, std::string(record + 1).substr(0, strlen(record) - 2).c_str());
                  EXPECT(Has(r.screens[0].text, "tracker start on pipe 4 queue 4"));
              });
    }
    addVr("safe, only the log knows about the crash",
          [&](Scenario& s) {
              s.vrSwitch = false;
              s.lastRun = "-\n";
              s.oldLog = crashed + "==== gta5psvr 0.07: plugin_load reached ====\nVR off\nfinished\n" + std::string(9000, 'x') + "\n";
          },
          [=](const Record& r, const Scenario& s) { expectSafe(r, s, "Step: starting head tracking"); });
    addVr("the crash handler names the place", [](Scenario& s) { s.crashAtUs = 40 * kSecond; },
          [](const Record& r, const Scenario& s) {
              ExpectVr(r, s);
              int signal = 0, from = 0, beats = 0;
              for (const std::string& line : r.log) {
                  signal += Has(line, "CRASH signal 11 at eboot.bin+0x98f489 (0xd8f489), address 0x1234") ? 1 : 0;
                  from += Has(line, "CRASH from eboot.bin+0x900010") ? 1 : 0;
                  beats += Has(line, "beat: flips") ? 1 : 0;
              }
              EXPECT(signal == 1 && from == 1 && beats > 40);
          });
    addVr("a crash line is shown first",
          [&](Scenario& s) {
              s.oldLog = "[0.001] ==== gta5psvr 0.08: plugin_load reached ====\n[0.010] hooks: eboot.bin\n[1.0] title=x\n"
                         "[12.000] step: starting\n[12.100] CRASH signal 11 at libSceHmd.sprx+0x10 (0x1), address 0x0\n"
                         "[12.200] CRASH from x\n";
              s.vrSwitch = false;
          },
          [=](const Record& r, const Scenario& s) {
              expectSafe(r, s, "CRASH signal 11 at libSceHmd.sprx+0x10");
              EXPECT(Has(r.screens.back().text, "CRASH from x"));
          });
    addVr("safe by default", [](Scenario& s) { s.vrSwitch = false; },
          [=](const Record& r, const Scenario& s) { expectSafe(r, s, "No crash record"); });
    return cases;
}

void CheckAlways(const Record& r, const Scenario& scenario) {
    EXPECT(!r.popups.empty() && r.popups[0].text == "made by kole");
    EXPECT(!r.popups.empty() && r.popups[0].atUs <= kSecond + 1);
    if (!r.loaded.empty()) EXPECT(r.priorities.size() >= 2);
    if (scenario.hangsIn.empty()) EXPECT(CountPopups(r, "STUCK") == 0);
    for (const std::string& mistake : r.mistakes) {
        printf("    FAIL mistake: %s\n", mistake.c_str());
        ++g_failures;
    }
    for (const Popup& popup : r.popups) EXPECT(popup.text.size() <= 200);
}

void Print(const Record& r) {
    const auto seconds = [](uint64_t us) { return static_cast<double>(us) / 1e6; };
    for (const Popup& popup : r.popups) printf("    %7.1f s  popup  %s\n", seconds(popup.atUs), popup.text.c_str());
    for (const Shown& shown : r.screens) {
        printf("    %7.1f s  %s until ", seconds(shown.openedUs), shown.kind.c_str());
        if (shown.closedUs == kNever) printf("the end");
        else printf("%.1f s", seconds(shown.closedUs));
        printf("%s%s\n", shown.text.empty() ? "" : "\n--------\n", shown.text.c_str());
        if (!shown.text.empty()) printf("--------\n");
    }
    for (const std::string& line : r.log) printf("      log %s\n", line.c_str());
    if (r.gameFrames > 0) {
        printf("    %u game frames, %u TV flips, %zu pictures to the headset, %u passes (%u torn)\n", r.gameFrames, r.tvFlips,
               r.pictures.size(), r.headsetPasses, r.tornPasses);
    }
}

int RunCase(const std::string& elf, const Case& entry, bool verbose) {
    std::string error;
    const Record record = RunScenario(elf, entry.scenario, error);
    if (!error.empty()) {
        printf("    FAIL %s\n", error.c_str());
        return 1;
    }
    CheckAlways(record, entry.scenario);
    entry.check(record);
    if (verbose || g_failures > 0) Print(record);
    return g_failures > 0 ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    bool verbose = false;
    std::string elf, filter;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-v") == 0) verbose = true;
        else if (elf.empty()) elf = argv[i];
        else filter = argv[i];
    }
    if (elf.empty()) {
        printf("usage: fake_ps4 out/gta5psvr.elf [-v] [part of a scenario name]\n");
        return 2;
    }

    // The plugin keeps state, so every scenario gets a console of its own: a process, two of them at a time.
    int run = 0, failed = 0, active = 0;
    std::map<pid_t, std::string> names;
    const auto finishOne = [&] {
        int status = 0;
        const pid_t child = wait(&status);
        --active;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return;
        ++failed;
        if (WIFSIGNALED(status)) printf("    FAIL %s: killed by signal %d\n", names[child].c_str(), WTERMSIG(status));
    };
    for (const Case& entry : AllCases()) {
        if (!filter.empty() && entry.scenario.name.find(filter) == std::string::npos) continue;
        ++run;
        fflush(stdout);
        if (active >= 2) finishOne();
        const pid_t child = fork();
        if (child == 0) {
            alarm(120);
            static char buffer[1 << 20];
            setvbuf(stdout, buffer, _IOFBF, sizeof(buffer));  // one scenario's lines stay together
            printf("- %s\n", entry.scenario.name.c_str());
            const int result = RunCase(elf, entry, verbose);
            fflush(stdout);
            _exit(result);
        }
        names[child] = entry.scenario.name;
        ++active;
    }
    while (active > 0) finishOne();
    printf("%d scenarios, %d failed\n", run, failed);
    return run > 0 && failed == 0 ? 0 : 1;
}
