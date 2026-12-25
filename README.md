# gta5psvr

A VR mod for GTA V on PS4 with PSVR1, built as a GoldHEN plugin. Made by kole.
Discs `CUSA00419` (USA), `CUSA00411` (EU) and `CUSA00880`.

> **Build 6 crashed GTA V and locked up a console. Do not use it.** From version 0.07 on, VR is off: the plugin only
> shows what the crashed attempt was doing. VR is tried only if an empty file `/data/GoldHEN/gta5psvr.vr` exists, and
> after a crash it stays off until `/data/GoldHEN/gta5psvr.last` is deleted. The cause of the crash is not known yet,
> so do not create that file for normal play.

## What this build does when VR is switched on

1. Puts up the **"connect your PlayStation VR" screen** until the headset is on, or you choose to play without VR.
2. Takes GTA V's finished frames and shows them **in the headset** through Sony's own VR compositor, at 120 Hz.
3. **Game version 1.00:** switches to first person and turns the game camera with your head.
   Every other version: the game on a big screen that stays put while you look around.

The picture is the same for both eyes: there is no 3D depth yet.

| Part | State |
| --- | --- |
| Connect screen, opening the headset | **Seen working on a console** (CUSA00419 1.00, build 5). |
| Picture in the headset, head look | **Not confirmed on a console yet.** Whether Sony's compositor and tracker accept GTA V as a VR app, and whether enough memory is left, can only be seen there. Every step that is refused puts the game back on the TV and shows a code. |
| The compiled plugin | Its real machine code runs through 117 situations against a fake PS4 with a pretend GTA V (`tests/fake_ps4`) before every release. |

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
| About 10 s | Sony's "connect your PlayStation VR" screen, unless the headset is on already. |
| Headset on | Popup "starting the VR picture". The TV may go black for a moment: the output switches to 120 Hz. |
| A second later | GTA V in the headset, popup "GTA V is in VR now!". |
| Once you are in the game (1.00) | Popup "head look is on". |
| 40 s after the first picture | Popup "gta5psvr check: ..." with numbers that help when something looks wrong. |

If you cancel Sony's screen, a box asks whether to go back to it or play without VR. If the PS4 refuses it, the plugin
shows its own box instead, and popups if that is refused too.

## Playing

- Look around with your head. The camera must see the headset; without a camera its own sensors have to do.
- The right stick turns you. While you hold L1, D-pad left or D-pad down it works the game's wheels as usual.
- Hold the touch pad for a second to recentre: the fixed screen, or "straight ahead" in a vehicle.
- Menus, films and loading screens appear on a fixed screen.
- Headset off: the game goes back to the TV after 5 s. Headset on again: back to VR.
- A small flickering square in the top left corner is intended. It tells the plugin which camera a frame was drawn with.

## If something goes wrong

A box "the VR picture did not start" names the step and a code. Please send both.

| Failed at | Usual reason |
| --- | --- |
| `GTA V's drawing calls` `0xE0000101` | The game's calls into the system were not found. |
| `GTA V's picture` `0xE0000102` | The game showed no frames the plugin could see. |
| `memory for VR` `0xE0000103` | GTA V left too little memory (24 MB needed, 100 MB with head tracking). |
| `GTA V's picture format` | The code is the format; it needs support in the plugin. |
| `VR output mode`, `VR buffers` `0x8029....` | The video output refused the VR mode or the buffers. |
| `VR compositor`, `VR display buffers`, `VR picture` `0x8111....` | Sony's headset library refused. |

Popup "no head tracking (step, code)": the picture works, but as a flat screen that follows your head.

If the game crashes, the plugin remembers what it was doing, shows it at the next start, and stays in safe mode.

The connect screen's own box ends with `(info A / B)`: A is why Sony's screen was not used (`0x80b8....` = the system's
dialog error, `0xe0000001` to `5` = it opened but never started / closed itself / did not appear / claimed a headset
that is not there / could not be loaded), B is what the headset library said (`0x1` off, `0x2` not found, `0x3` USB
cable of the PS VR box missing).

- Popup `STUCK while ...`: that system call never came back.
- The log is `/data/GoldHEN/gta5psvr.log` (or `/data/gta5psvr.log`). Every line has a time and is forced onto the disk.
  `call X` is written before each risky system call: if it is the last line, X never came back. `beat:` is written
  every second in VR: flips, frames given to the GPU and finished, pictures shown and refused. `CRASH` lines name the
  library and address of a crash and the calls that led there.
- After a crash the next start shows the step, the crash line, the last 8 log lines, how often each drawing call appears
  in the game (`reg`, `flip`, `wait`) and the free memory.

### Second way to force the prompt

If the PS4 refuses Sony's screen, the reason may be that GTA V is not marked as a VR game. `param.sfo` has a bit for
"PlayStation VR required", with which the PS4 itself asks for the headset when an app starts:

    python3 tools/sfo_vr_flag.py require param.sfo

Copy the file over FTP, keep the `.bak`, put it back, reboot, jailbreak again. The expected place is
`/system_data/priv/appmeta/CUSA00419/param.sfo`. **Not verified:** whether the system reads the flag from that copy.

## How it works

- **Finding the game's calls:** at load, before the game runs, the plugin replaces the addresses of a few system
  functions in GTA V's own import table (`game_hooks.cpp`). No offsets, so it fits every game version.
- **Memory:** it sets 100 MB aside before the game takes its own. If GTA V then fails to get memory, the block is given
  back and the request repeated (`vr_memory.cpp`).
- **Taking the picture:** the game's "submit and flip" becomes "submit", with a packet that reports when the GPU is
  done. A stand-in answers the game's questions about its flips, so it keeps its own pace (`game_video.cpp`).
- **Showing it:** the display buffer goes to `sceHmdReprojectionStart` as a texture, with the field of view and the
  direction the game camera had (`vr_session.cpp`, `vr_display.cpp`). The compositor keeps the world still between
  frames.
- **Head look (1.00):** one script function that runs every frame is hooked, and the camera functions are called from
  there (`game_script.cpp`). If the game ignores them, the right stick is used to follow the head (`head_look.cpp`).
- **SDK version:** Sony's VR libraries are told the game was built with SDK 5.50, because they treat older games
  differently (`sdk_version.cpp`).

The only game address is the script function table of version 1.00 in `src/core/config.hpp`. Everything found there is
checked before it is used.

## Build

Every push builds and tests. Local (Linux, clang and lld):

    export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis/PS4Toolchain
    export GOLDHEN_SDK=/path/to/GoldHEN_Plugins_SDK   # run `make` in it first
    make

Tests:

    cmake -S . -B build-host && cmake --build build-host
    ./build-host/probe_tests && ./build-host/picture_tests
    ./build-host/fake_ps4 out/gta5psvr.elf            # -v shows the timeline of each situation
    python3 -m unittest discover -s tests

The fake PS4 loads the compiled plugin and runs it next to a pretend GTA V with a GPU that executes the packets, a
video output with flips and labels, Sony's compositor and tracker, and a head that keeps moving. It checks, for example,
that a fixed point of the game world stays within half a degree while the head turns. It cannot prove that Sony's
libraries accept the calls inside GTA V.

## Where the facts come from

- [ALVR-PS4](https://github.com/nicolas-riera/ALVR-PS4) (MIT, Copyright (c) 2026 Nicolas Riera): structs, values and call
  order for the VR output mode, the compositor, the camera and the tracker. Its author checked them on a PS4 and a PS4
  Pro with firmware 11.00 and GoldHEN.
- [PS4-GTA-V-Native-Caller](https://github.com/2much4u/PS4-GTA-V-Native-Caller) (MIT, Copyright (c) 2016 Carlos Pizarro,
  Copyright (c) 2017 2much4u): script function table and hashes of game version 1.00.
- [shadPS4](https://github.com/shadps4-emu/shadPS4): GPU packets, texture descriptors, flip and event behaviour, headset
  and dialog signatures, error codes.
- [OpenOrbis](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain) and
  [GoldHEN Plugins SDK](https://github.com/GoldHEN/GoldHEN_Plugins_SDK): kernel and controller structs, disassembler.

## Known limits and next steps

- The first-person view covers about 79 x 50 degrees, so there is black above and below it. A wider view comes next.
- 30 pictures a second from the game; the compositor smooths head turns, not movement.
- Then: 3D depth, head look on newer game versions, motion controllers.
