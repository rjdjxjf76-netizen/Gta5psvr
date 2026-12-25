#include "connect_screen.hpp"

#include <stdio.h>
#include <string.h>

#include "config.hpp"

namespace gvr {

namespace {

// Handed to the system by address, so they stay put for the life of the process.
dialog::HmdSetupParam g_setupParam;
dialog::MessageParam g_messageParam;
dialog::MessageUserParam g_messageUser;
char g_text[256];

template <class Api>
bool Complete(const Api& api) {
    return api.initialize != nullptr && api.open != nullptr && api.updateStatus != nullptr &&
           api.getResult != nullptr && api.close != nullptr && api.terminate != nullptr;
}

// Room to spare in case the real result is longer than the known part.
template <class Result>
union RoomyResult {
    Result value;
    uint8_t room[256];
};

class ConnectScreen {
public:
    // Refused: the system would not open it. Useless: it opened but did not do its job.
    enum class Closed { HeadsetReady, Yes, No, Busy, Refused, Useless, Stopped };

    ConnectScreen(const ConnectHost& host, int32_t userId) : host_(host), userId_(userId) {}

    bool Notice(const char* text) {
        if (!Complete(host_.message)) return false;
        const Closed closed = ShowMessagePatiently(text, dialog::kButtonsOk, false);
        return closed == Closed::Yes || closed == Closed::No;
    }

    ConnectReport Run() {
        bool official = userId_ >= 0 && Complete(host_.setup);
        bool message = Complete(host_.message);
        if (!official) report_.officialError = dialog::kErrMissingFunctions;
        if (!message) report_.messageError = dialog::kErrMissingFunctions;

        int boxes = 0;
        uint64_t busySinceUs = 0;  // 0 = the system is not turning us away
        for (;;) {
            const Headset headset = SettledHeadset();
            if (stopped_) return Done(ConnectOutcome::Stopped);
            if (headset == Headset::Ready) return Done(ConnectOutcome::Connected);
            if (!official && !message) return Done(ConnectOutcome::NoScreen);
            if (!WaitForOurTurn()) return Done(ConnectOutcome::Stopped);

            if (official) {
                const Closed closed = ShowOfficial(message);
                if (closed == Closed::Stopped) return Done(ConnectOutcome::Stopped);
                if (closed == Closed::Refused) {
                    // It may only be too early. With a box of our own to show, ask again after that box, but quickly.
                    if (!message) official = false;
                    openAttempts_ = 1;
                } else if (closed != Closed::Busy) {
                    busySinceUs = 0;
                    if (closed == Closed::HeadsetReady) {
                        if (OfficialWasRight()) return Done(ConnectOutcome::Connected);
                        if (stopped_) return Done(ConnectOutcome::Stopped);
                        (void)GiveUpOfficial(dialog::kErrSaidReadyButIsNot);
                        official = false;
                    } else if (closed == Closed::No) {
                        const Closed again = message ? AskToGoBack() : Closed::No;
                        if (again == Closed::Stopped) return Done(ConnectOutcome::Stopped);
                        if (again == Closed::HeadsetReady) return Done(ConnectOutcome::Connected);
                        // A question that cannot be shown must not trap the player in a loop.
                        if (again != Closed::Yes) return Done(ConnectOutcome::PlayWithoutVr);
                    } else {
                        official = false;
                    }
                    continue;
                }
                // Busy or refused: our own box may still work, for example when the game holds the message library.
            }

            if (message) {
                char text[sizeof(g_text)];
                FormatConnectText(headset, boxes, report_.officialError, host_.headsetCode(), text, sizeof(text));
                const Closed closed = ShowMessage(text, dialog::kButtonsOkCancel);
                if (closed == Closed::Stopped) return Done(ConnectOutcome::Stopped);
                if (closed != Closed::Busy) {
                    busySinceUs = 0;
                    if (closed == Closed::HeadsetReady) return Done(ConnectOutcome::Connected);
                    if (closed == Closed::No) return Done(ConnectOutcome::PlayWithoutVr);
                    if (closed == Closed::Refused) {
                        message = false;
                    } else {
                        ++boxes;
                        // Checked again at the top. If the headset cannot be asked, the player's word has to do.
                        if (host_.headset() == Headset::Unknown) return Done(ConnectOutcome::Connected);
                    }
                    continue;
                }
            }

            const uint64_t now = host_.nowUs();
            if (busySinceUs == 0) busySinceUs = now;
            if (now - busySinceUs >= config::kBusyLimitUs) return Done(ConnectOutcome::NoScreen);
            if (!Sleep(config::kOpenRetryUs)) return Done(ConnectOutcome::Stopped);
        }
    }

private:
    ConnectReport Done(ConnectOutcome outcome) {
        report_.outcome = outcome;
        return report_;
    }

    bool Sleep(uint32_t us) {
        host_.alive();
        if (host_.sleepUs(us)) return true;
        stopped_ = true;
        return false;
    }

    void Log(const char* what, int32_t code) {
        char line[160];
        snprintf(line, sizeof(line), "%s: 0x%x", what, static_cast<unsigned>(code));
        host_.log(line);
    }

    // A headset that is powering on says "not ready" for a moment: do not flash a screen for that.
    Headset SettledHeadset() {
        const uint64_t start = host_.nowUs();
        Headset headset = host_.headset();
        while (headset == Headset::NotReady && host_.nowUs() - start < config::kPowerOnGraceUs) {
            if (!Sleep(config::kHeadsetPollUs)) break;
            headset = host_.headset();
        }
        return headset;
    }

    // Not while the PS menu is in front, and not on top of a dialog of the game's.
    bool WaitForOurTurn() {
        while (host_.inBackground() == Answer::Yes) {
            if (!Sleep(config::kHeadsetPollUs)) return false;
        }
        // Capped: whether "in use" also covers a dialog library that is merely initialized is not known. The system
        // still answers "busy" if a dialog really is open.
        const uint64_t start = host_.nowUs();
        while (host_.dialogInUse() == Answer::Yes && host_.nowUs() - start < config::kOtherDialogWaitUs) {
            if (!Sleep(config::kHeadsetPollUs)) return false;
        }
        return true;
    }

    // "Busy" goes straight back to the caller, which may have another screen to try.
    template <class TryOpen>
    int32_t OpenWithRetries(int attempts, TryOpen tryOpen) {
        for (int attempt = 1;; ++attempt) {
            host_.alive();
            const int32_t code = tryOpen();
            if (code >= 0 || code == dialog::kErrBusy || attempt >= attempts) return code;
            if (!Sleep(config::kOpenRetryUs)) return code;
        }
    }

    // Asks a dialog to go away and gives it a moment to do so before its library is shut down.
    template <class Api>
    void CloseNow(const Api& api) {
        Log("closing it ourselves", api.close());
        const uint64_t start = host_.nowUs();
        while (host_.nowUs() - start < config::kCloseWaitUs) {
            const int32_t status = api.updateStatus();
            if (status < 0 || status == dialog::kStatusFinished) return;
            if (!Sleep(config::kFrameUs)) return;
        }
    }

    Closed GiveUpOfficial(int32_t code) {
        report_.officialError = code;
        Log("Sony's connect screen given up", code);
        return Closed::Useless;
    }

    Closed ShowOfficial(bool haveFallback) {
        const SetupDialogApi& api = host_.setup;
        host_.step("opening Sony's connect screen");
        const int32_t opened = OpenWithRetries(openAttempts_, [&] {
            const int32_t init = api.initialize();
            Log("sceHmdSetupDialogInitialize", init);
            if (init < 0 && init != dialog::kErrAlreadyInitialized) return init;
            memset(&g_setupParam, 0, sizeof(g_setupParam));
            dialog::FillBase(g_setupParam.base);
            g_setupParam.size = sizeof(g_setupParam);
            g_setupParam.userId = userId_;
            const int32_t open = api.open(&g_setupParam);
            Log("sceHmdSetupDialogOpen", open);
            if (open < 0) (void)api.terminate();
            return open;
        });
        if (stopped_) return Closed::Stopped;
        if (opened < 0) {
            report_.officialError = opened;
            return opened == dialog::kErrBusy ? Closed::Busy : Closed::Refused;
        }

        ++report_.officialShown;
        host_.step("showing Sony's connect screen");
        const uint64_t openedUs = host_.nowUs();
        uint64_t headsetUs = openedUs;
        uint64_t readyUs = 0;
        bool running = false;
        bool overlay = false;
        uint64_t visibleLimitUs = config::kUnsureVisibleUs;
        for (;;) {
            const int32_t status = api.updateStatus();
            if (status < 0) {
                (void)api.terminate();
                return GiveUpOfficial(status);
            }
            if (status == dialog::kStatusFinished) break;
            if (status == dialog::kStatusRunning) running = true;

            const uint64_t now = host_.nowUs();
            const uint64_t elapsed = now - openedUs;
            if (now - headsetUs >= config::kHeadsetPollUs) {
                headsetUs = now;
                if (host_.headset() != Headset::Ready) {
                    readyUs = 0;
                } else if (readyUs == 0) {
                    readyUs = now;
                } else if (now - readyUs >= config::kReadyWaitUs) {
                    host_.log("the headset is ready but Sony's screen stayed open");
                    CloseNow(api);
                    (void)api.terminate();
                    return stopped_ ? Closed::Stopped : Closed::HeadsetReady;
                }
                const Answer shown = host_.overlayShown();
                if (shown == Answer::No) visibleLimitUs = config::kNotVisibleUs;
                if (shown == Answer::Yes && !overlay) {
                    overlay = true;
                    host_.log("the system says it is drawing over the game");
                }
            }
            int32_t problem = 0;
            if (!running && elapsed >= config::kNeverStartedUs) {
                problem = dialog::kErrNeverStarted;
            } else if (haveFallback && !overlay && elapsed >= visibleLimitUs) {
                // Accepted, but nothing says it reached the screen: our own box is the safer bet.
                problem = dialog::kErrNotVisible;
            }
            if (problem != 0) {
                CloseNow(api);
                (void)api.terminate();
                return stopped_ ? Closed::Stopped : GiveUpOfficial(problem);
            }
            if (!Sleep(config::kFrameUs)) {
                (void)api.close();
                (void)api.terminate();
                return Closed::Stopped;
            }
        }

        RoomyResult<dialog::HmdSetupResult> result;
        memset(&result, 0, sizeof(result));
        const int32_t code = api.getResult(&result.value);
        (void)api.terminate();
        Log("Sony's connect screen closed, sceHmdSetupDialogGetResult", code);
        Log("its result", result.value.result);
        if (code < 0) return GiveUpOfficial(code);
        officialWasQuick_ = host_.nowUs() - openedUs < config::kTooQuickUs;
        if (result.value.result == 0) return Closed::HeadsetReady;
        return officialWasQuick_ ? GiveUpOfficial(dialog::kErrClosedAtOnce) : Closed::No;
    }

    // Sony's screen reported a headset. Closing at once is how it behaves when the headset was on already, so that
    // answer only counts if libSceHmd does not contradict it. One the player saw and acted on always counts.
    bool OfficialWasRight() {
        host_.step("checking the headset");
        const uint64_t start = host_.nowUs();
        for (;;) {
            const Headset headset = host_.headset();
            if (headset == Headset::Ready || headset == Headset::Unknown) return true;
            if (host_.nowUs() - start >= config::kReadyWaitUs) break;
            if (!Sleep(config::kHeadsetPollUs)) return false;
        }
        host_.log("Sony's screen says ready, libSceHmd does not");
        return !officialWasQuick_;
    }

    Closed RefuseMessage(int32_t code) {
        report_.messageError = code;
        if (code == dialog::kErrBusy) return Closed::Busy;
        Log("our own box given up", code);
        return Closed::Refused;
    }

    Closed AskToGoBack() {
        return ShowMessagePatiently(
            "No PlayStation VR connected.\n\n"
            "Go back to the connect screen?\n\n"
            "Yes: connect PS VR\n"
            "No: play GTA V without VR",
            dialog::kButtonsYesNo, true);
    }

    // Waits out another dialog for a while instead of reporting "busy" at once.
    Closed ShowMessagePatiently(const char* text, uint32_t buttons, bool closeWhenReady) {
        const uint64_t start = host_.nowUs();
        for (;;) {
            if (!WaitForOurTurn()) return Closed::Stopped;
            const Closed closed = ShowMessage(text, buttons, closeWhenReady);
            if (closed != Closed::Busy || host_.nowUs() - start >= config::kOtherDialogWaitUs) return closed;
            if (!Sleep(config::kOpenRetryUs)) return Closed::Stopped;
        }
    }

    Closed ShowMessage(const char* text, uint32_t buttons, bool closeWhenReady = true) {
        const MessageDialogApi& api = host_.message;
        host_.step("opening our own box");
        bool ours = false;  // the game may have the library initialized already: then it is not ours to shut down
        const int32_t opened = OpenWithRetries(config::kOpenAttempts, [&] {
            const int32_t init = api.initialize();
            Log("sceMsgDialogInitialize", init);
            if (init < 0 && init != dialog::kErrAlreadyInitialized) return init;
            ours = init >= 0;
            snprintf(g_text, sizeof(g_text), "%s", text);
            memset(&g_messageUser, 0, sizeof(g_messageUser));
            g_messageUser.buttonType = buttons;
            g_messageUser.text = g_text;
            memset(&g_messageParam, 0, sizeof(g_messageParam));
            dialog::FillBase(g_messageParam.base);
            g_messageParam.size = sizeof(g_messageParam);
            g_messageParam.mode = dialog::kModeUserMessage;
            g_messageParam.user = &g_messageUser;
            const int32_t open = api.open(&g_messageParam);
            Log("sceMsgDialogOpen", open);
            if (open < 0 && ours) (void)api.terminate();
            return open;
        });
        if (stopped_) return Closed::Stopped;
        if (opened < 0) return RefuseMessage(opened);

        ++report_.messageShown;
        host_.step("showing our own box");
        const uint64_t openedUs = host_.nowUs();
        uint64_t headsetUs = openedUs;
        bool running = false;
        bool headsetReady = false;
        int32_t problem = 0;
        for (;;) {
            const int32_t status = api.updateStatus();
            if (status < 0) {
                problem = status;
                break;
            }
            if (status == dialog::kStatusFinished) break;
            if (status == dialog::kStatusRunning) running = true;

            const uint64_t now = host_.nowUs();
            if (!running && now - openedUs >= config::kNeverStartedUs) {
                CloseNow(api);
                problem = dialog::kErrNeverStarted;
                break;
            }
            if (closeWhenReady && now - headsetUs >= config::kHeadsetPollUs) {
                headsetUs = now;
                if (host_.headset() == Headset::Ready) {
                    headsetReady = true;
                    CloseNow(api);
                    break;
                }
            }
            if (!Sleep(config::kFrameUs)) {
                (void)api.close();
                break;
            }
        }

        RoomyResult<dialog::MessageResult> result;
        memset(&result, 0, sizeof(result));
        int32_t code = 0;
        if (problem == 0 && !headsetReady && !stopped_) code = api.getResult(&result.value);
        if (ours) (void)api.terminate();
        if (stopped_) return Closed::Stopped;
        if (headsetReady) return Closed::HeadsetReady;
        if (problem != 0) return RefuseMessage(problem);
        if (code < 0) return RefuseMessage(code);
        Log("our own box closed, button", result.value.button);
        return result.value.result == 0 && result.value.button == dialog::kButtonOkOrYes ? Closed::Yes : Closed::No;
    }

    const ConnectHost& host_;
    const int32_t userId_;
    ConnectReport report_;
    int openAttempts_ = config::kOpenAttempts;
    bool officialWasQuick_ = false;
    bool stopped_ = false;
};

const char* HeadsetHint(Headset headset) {
    switch (headset) {
        case Headset::NotDetected:
            return "PS VR not found. Check the cables of the PS VR box.";
        case Headset::UsbUnplugged:
            return "The PS VR box is not plugged in by USB.";
        case Headset::NotReady:
            return "PS VR found, but the headset is off. Turn it on.";
        case Headset::Ready:
        case Headset::Unknown:
            break;
    }
    return "Plug in the PS VR and turn the headset on.";
}

}  // namespace

ConnectReport RunConnectScreen(const ConnectHost& host, int32_t userId) { return ConnectScreen(host, userId).Run(); }

bool ShowNotice(const ConnectHost& host, const char* text) { return ConnectScreen(host, -1).Notice(text); }

void FormatConnectText(Headset headset, int boxesBefore, int32_t officialError, int32_t headsetCode, char* out,
                       size_t size) {
    if (out == nullptr || size == 0) return;
    char official[16];
    char code[16];
    FormatCode(officialError, official, sizeof(official));
    FormatCode(headsetCode, code, sizeof(code));
    snprintf(out, size,
             "Connect your PlayStation VR\n\n%s%s\n\nOK: check again\nCancel: play without VR\n\n(info %s / %s)",
             boxesBefore > 0 ? "Still waiting. " : "", HeadsetHint(headset), official, code);
}

}  // namespace gvr
