# gta5psvr

A VR mod for GTA V on PS4 with PSVR1, built as a GoldHEN plugin. Made by kole.
Discs `CUSA00419` (USA), `CUSA00411` (EU) and `CUSA00880`, any game update.

## What this build does

When GTA V starts, it puts up the **"connect your PlayStation VR" screen** and keeps it up until the headset is on or
you choose to play without VR. Then it opens the headset and says so.

**It does not show GTA V in the headset yet.** It hooks nothing, patches nothing and reads no game memory.

| Part | State |
| --- | --- |
| Connect screen and headset logic (`src/core`) | Tested as described below. |
| The compiled plugin | Its real machine code runs through 49 situations in a fake PS4 (`tests/fake_ps4`) before every release. |
| `param.sfo` tool | Tested on a PC against synthetic files, not against the real GTA file. |
| On a console | **Not confirmed yet.** Whether Sony's screen opens in a game that is not marked as a VR game is unknown, so there are two fallbacks. |

## Install

1. Copy `gta5psvr.prx` from the Releases page to `/data/GoldHEN/plugins/`.
2. Add to `/data/GoldHEN/plugins.ini` (use your own disc's ID):

       [CUSA00419]
       /data/GoldHEN/plugins/gta5psvr.prx=1

3. Close GTA V completely and start it again.

## What you should see

| When | What |
| --- | --- |
| At once | Popup "made by kole". |
| About 5 s | Popup "opening the PS VR connect screen". |
| About 10 s | Sony's own "connect your PlayStation VR" screen, as in real VR games. It closes by itself when the headset is on. |
| If the PS4 refuses that one, or it does not appear within 25 s | Our own box, "Connect your PlayStation VR", with OK (check again) and Cancel (play without VR). It also closes by itself. |
| If the PS4 refuses both | A popup every 30 to 45 s, and both screens are tried again each time. |
| Headset on | Box "PlayStation VR connected and ready!". With the headset on from the start, this is the only screen. |

If you cancel Sony's screen, a box asks whether to go back to it or play without VR.

## If something goes wrong

Our own box ends with `(info A / B)`: A is why Sony's screen was not used, B is what the headset library said.

| Code | Meaning |
| --- | --- |
| A `-` | Sony's screen was fine. |
| A `0x80b8....` | The system's own dialog error, for example `0x80b8000f` = not supported. |
| A `0xe0000001` / `2` / `3` / `4` / `5` | It opened but never started / closed itself at once / did not appear / claimed a headset that is not there / its library could not be loaded. |
| B `0x1` / `0x2` / `0x3` | Headset off / not found / PS VR box not plugged in by USB. |
| B `0x8111....` | Headset library error. |

- Popup `STUCK while ...`: that system call never came back.
- Nothing after "made by kole": send the log.
- The log is `/data/GoldHEN/gta5psvr.log` (or `/data/gta5psvr.log`). Its first line is written the moment the plugin
  loads, so no log at all means GoldHEN never loaded it.

### Second way to force the prompt

If the PS4 refuses Sony's screen, the reason may be that GTA V is not marked as a VR game. `param.sfo` has a bit for
"PlayStation VR required", with which the PS4 itself asks for the headset when an app starts:

    python3 tools/sfo_vr_flag.py require param.sfo

Copy the file over FTP, keep the `.bak`, put it back, reboot, jailbreak again. The expected place is
`/system_data/priv/appmeta/CUSA00419/param.sfo`. **Not verified:** whether the system reads the flag from that copy.

## Build

Every push builds and tests. Local (Linux, clang and lld):

    export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis/PS4Toolchain
    export GOLDHEN_SDK=/path/to/GoldHEN_Plugins_SDK   # run `make` in it first
    make

Tests:

    cmake -S . -B build-host && cmake --build build-host
    ./build-host/probe_tests
    ./build-host/fake_ps4 out/gta5psvr.elf            # -v shows the timeline of each situation
    python3 -m unittest discover -s tests

The fake PS4 loads the compiled plugin, gives it stand-ins for Sony's libraries that check every parameter, and plays
a scripted player and headset. It proves the plugin makes the right calls in the right order. It cannot prove that
Sony's libraries accept them inside GTA V.

## Where the facts come from

- [ALVR-PS4](https://github.com/nicolas-riera/ALVR-PS4) (MIT): how homebrew drives a PSVR, checked by its author on a
  PS4 and a PS4 Pro with firmware 11.00 and GoldHEN. Its `docs/psvr-technical-reference.md` covers the setup dialog,
  the video mode, the compositor and the tracker.
- [shadPS4](https://github.com/shadps4-emu/shadPS4): `libSceHmd` and dialog signatures, error codes.
- [OpenOrbis](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain): message dialog layout, library ids.

## Next: GTA V in the headset (not done)

ALVR-PS4 documents the calls that were missing, `sceHmdReprojectionStart` included. The plan:

1. Register two VR buffers on the game's video output, switch it to 120 Hz, start the compositor.
2. Take GTA's finished frame at the flip and hand it to the compositor, first as a flat screen, then per eye.
3. Run the headset tracker and turn head movement into camera movement.
4. Depth-based 3D, then motion controllers.
