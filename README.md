# gta5psvr

A VR mod for GTA V on PS4 (`CUSA00419` USA, `CUSA00411` EU, `CUSA00880`; any game version) with PSVR1, built as a GoldHEN plugin.

## Milestone 1: can the game talk to the headset?

The plugin loads the PSVR libraries inside GTA's process, initializes `libSceHmd`, opens the headset, reads its
information, closes it again and reports what each call returned. **It does not draw anything in the headset.**
It hooks nothing, patches nothing and reads no game memory.

| Part | State |
| --- | --- |
| Probe logic (`src/core`) | Tested on a PC against fakes, with AddressSanitizer and UBSan. |
| `param.sfo` tool | Tested on a PC against synthetic files, not against the real GTA file. |
| PS4 code (`src/orbis`) | Type-checked against the OpenOrbis and GoldHEN SDK headers (with PC libc headers) locally; the real build is the workflow. |
| `.prx` | Compiled and linked by the GitHub workflow (see Releases), host tests passed there too. |
| On a console | **Never run.** |

The `libSceHmd` signatures and layouts come from the [shadPS4](https://github.com/shadps4-emu/shadPS4) emulator's
reverse engineering. The log dumps the raw bytes so they can be checked on real hardware.

## Build

Every push builds. Download `gta5psvr.prx` from the repository's Releases page.

Local (Linux, clang and lld):

    export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis/PS4Toolchain
    export GOLDHEN_SDK=/path/to/GoldHEN_Plugins_SDK   # run `make` in it first
    make

PC tests:

    cmake -S . -B build-host && cmake --build build-host && ./build-host/probe_tests
    python3 -m unittest discover -s tests

## Install and run

1. Copy `gta5psvr.prx` to `/data/GoldHEN/plugins/`.
2. Add to `/data/GoldHEN/plugins.ini` (use `[CUSA00411]` for the EU copy):

       [CUSA00419]
       /data/GoldHEN/plugins/gta5psvr.prx=1

3. Connect the PSVR and camera, turn the headset on, start GTA V.
4. "made by kole" pops up when the plugin loads, then `[1]` after 5 s, `[2]` about 15 s later, `[3]`, then the result.
   The headset query is tried up to 3 times, 20 s apart. If a step blocks for 25 s, a `STUCK while ...` popup names it.
5. Keep `/data/GoldHEN/gta5psvr.log` (fallback `/data/gta5psvr.log`). Its first line is written the moment the
   plugin loads, so no log at all means GoldHEN never loaded it: check the path, the section name and that plugins
   are enabled in GoldHEN. Adding `show_load_notification=true` under `[settings]` in `plugins.ini` makes the
   loader itself announce what it loaded.

## Run it twice

**Run A:** as above, game untouched.

**Run B:** with the "PSVR supported" flag set. Copy the game's `param.sfo` to a PC over FTP (expected at
`/system_data/priv/appmeta/CUSA00419/param.sfo`, or `CUSA00411` for EU, not verified here), then:

    python3 tools/sfo_vr_flag.py set param.sfo

Keep the `.bak`, copy the edited file back, reboot, jailbreak again, start the game. Whether the system rereads
this file or keeps a cached copy is unknown. If runs A and B look identical, that is the first suspect.

## Reading the popup

| Popup says | Meaning |
| --- | --- |
| `HEADSET READY` | The process can open and query the headset. |
| `OPENED, HEADSET NOT READY` | Open worked. `status` 1 = not ready, 2 = not detected, 3 = HMU disconnected. |
| `OPENED, NO DEVICE INFO` | Open worked but the query failed or the layout is wrong. Send the log. |
| `BLOCKED AT INIT` / `BLOCKED AT OPEN` | The hex codes say why. `0x811100xx` are HMD errors. |
| `HEADSET LIBRARY REFUSED` | `libSceHmd` would not load into this game. |
| `STUCK while ...` | That system call never returned. |
| nothing after "made by kole" | The threads never ran. Send the log. |

## Next: drawing in the headset (not done)

This needs the `sceHmdReprojection*` functions. [fpPS4](https://github.com/red-prig/fpPS4)
(`src/ps4_libscehmd.pas`) declares arguments for `Initialize`, `SetDisplayBuffers`, `SetUserEventStart/End`,
`Stop`, `Finalize` and the buffer size queries. It does not cover `sceHmdReprojectionStart`, the call that submits a
frame, so that one is still unknown. Two ways to get it:

- Trace a real VR game: hook `sceHmdReprojectionInitialize`, `SetDisplayBuffers`, `SetUserEventStart` and `Start`
  in Hitman 3 VR and log the arguments and the structs they point to.
- Dump a decrypted `libSceHmd.sprx` from the console and read those exports in Ghidra with a PS4 loader, to get
  argument counts and struct sizes.

After that: grab GTA's frame at the flip, then head-look (needs an `eboot.bin` per game version), then depth-based 3D.
