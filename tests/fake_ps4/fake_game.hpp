// A pretend GTA V and the parts of the console it draws with: video output with real flip timing, a GPU that executes
// the packets the plugin writes, event queues, direct memory, Sony's headset compositor and head tracker. The game
// calls the system through an import table and runs scripts through a function table, like the real one.
#pragma once

#include <stdint.h>

#include <map>
#include <string>
#include <vector>

#include "fake_console.hpp"

struct GameContext {
    VirtualTime* time;
    const Scenario* scenario;
    Record* record;
    void (*mistake)(const std::string& text);
    HeadsetStatus (*headset)();
    bool (*headsetOpen)(int32_t handle);
};

// Before plugin_load: maps the game's program and "loads" the libraries it depends on.
void PrepareGame(const GameContext& context);
// After plugin_load: the game starts running.
void StartGame();
// Fills the record's picture statistics.
void FinishGame();

// A library was loaded: it appears in the module list.
void AddLibraryModule(int32_t handle, const std::string& name);

// Functions by library, and the kernel's.
const std::map<std::string, std::map<std::string, void*>>& GameLibraries();
const std::map<std::string, void*>& GameKernelFunctions();

int32_t FakeSdkVersion(int32_t* out);
