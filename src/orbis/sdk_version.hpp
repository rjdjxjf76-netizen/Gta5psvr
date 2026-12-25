// GTA V was built with an SDK from before PlayStation VR existed, and Sony's VR libraries treat such apps differently
// (libSceHmd gives them a 2D screen of size zero, for one). Only for those libraries, the plugin answers "SDK 5.50",
// the version ALVR-PS4 uses the same libraries with. The game itself and everything else still see the real one.
#pragma once

#include <stdint.h>

namespace gvr::orbis {

// For a library only the plugin uses, once it is loaded: covers the threads it starts on its own.
void ShowNewSdkTo(const char* modulePrefix);

// While the object exists, everything this thread calls sees the new version. Libraries read it when they are loaded,
// so this has to surround the loading as well. `sharedModule`: a library the game uses too, for the case that the
// system function cannot be redirected.
class NewSdkForThisThread {
public:
    explicit NewSdkForThisThread(const char* sharedModule = nullptr);
    ~NewSdkForThisThread();
    NewSdkForThisThread(const NewSdkForThisThread&) = delete;
    NewSdkForThisThread& operator=(const NewSdkForThisThread&) = delete;
};

}  // namespace gvr::orbis
