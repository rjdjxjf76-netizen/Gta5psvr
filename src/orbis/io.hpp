// Popups and a log file.
#pragma once

namespace gvr::orbis {

// On-screen notification, cut at 200 characters. Never call it per frame.
void Notify(const char* text);

// Appends one line to /data/GoldHEN/gta5psvr.log (or /data/gta5psvr.log). Opens and closes the file each time.
__attribute__((format(printf, 1, 2))) void Logf(const char* fmt, ...);

}  // namespace gvr::orbis
