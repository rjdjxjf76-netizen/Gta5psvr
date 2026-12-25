// Popups and a log file.
#pragma once

#include <stdint.h>

namespace gvr::orbis {

// On-screen notification, cut at 200 characters. Never call it per frame.
void Notify(const char* text);

// From then on every log line is forced onto the disk, so that it survives a crash or a console that is switched off.
void SetLogSync(int32_t (*sync)(int32_t file));

// The next line is a system call that may never come back.
void Calling(const char* function);

// Appends one line, with the time since the game started, to /data/GoldHEN/gta5psvr.log (or /data/gta5psvr.log). Opens and closes the file each time.
__attribute__((format(printf, 1, 2))) void Logf(const char* fmt, ...);

}  // namespace gvr::orbis
