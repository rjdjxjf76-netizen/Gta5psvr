// Runs the compiled plugin through every situation the connect screen has to survive.
//   fake_ps4 out/gta5psvr.elf [-v] [part of a scenario name]
// What this proves: the plugin's own code, as compiled for the PS4, does the right calls in the right order.
// What it cannot prove: that Sony's libraries accept them inside GTA V. Only a console can.

#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <functional>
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

void ExpectReadyBox(const Record& r, size_t index) {
    EXPECT(Screen(r, index)->kind == "box");
    EXPECT(Screen(r, index)->buttons == kOkOnly);
    EXPECT(Has(Screen(r, index)->text, "connected and ready"));
    EXPECT(r.headsetOpens == 1);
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
            EXPECT(CountPopups(r, "connected and ready") == 1);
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
            EXPECT(r.log.size() < 200);  // no line per frame
        });

    add("player leaves our own box up for two hours",
        [](Scenario& s) {
            s.missingLibraries = {"libSceHmdSetupDialog"};
            s.runForUs = 7200 * kSecond;
        },
        [](const Record& r) {
            EXPECT(r.screens.size() == 1 && Screen(r, 0)->closedUs == kNever);
            EXPECT(r.popups.size() == 2);
            EXPECT(r.log.size() < 200);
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
    return cases;
}

void CheckAlways(const Record& r, const Scenario& scenario) {
    EXPECT(!r.popups.empty() && r.popups[0].text == "made by kole");
    EXPECT(!r.popups.empty() && r.popups[0].atUs <= kSecond + 1);
    EXPECT(r.priorities.size() == 2);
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

    int run = 0, failed = 0;
    for (const Case& entry : AllCases()) {
        if (!filter.empty() && entry.scenario.name.find(filter) == std::string::npos) continue;
        ++run;
        fflush(stdout);
        const pid_t child = fork();  // the plugin keeps state, so every scenario gets a console of its own
        if (child == 0) {
            alarm(60);
            printf("- %s\n", entry.scenario.name.c_str());
            const int result = RunCase(elf, entry, verbose);
            fflush(stdout);
            _exit(result);
        }
        int status = 0;
        waitpid(child, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            ++failed;
            if (WIFSIGNALED(status)) printf("    FAIL killed by signal %d\n", WTERMSIG(status));
        }
    }
    printf("%d scenarios, %d failed\n", run, failed);
    return run > 0 && failed == 0 ? 0 : 1;
}
