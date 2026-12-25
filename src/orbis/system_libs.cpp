#include "system_libs.hpp"

#include <stdio.h>

#include "config.hpp"

namespace gvr::orbis {

namespace {

int32_t LoadByPath(const char* name) {
    const char* const word = sceKernelGetFsSandboxRandomWord();
    if (word == nullptr) return -1;
    char path[256];
    snprintf(path, sizeof(path), "/%s/common/lib/%s.sprx", word, name);
    return static_cast<int32_t>(sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, nullptr));
}

struct Sysmodule {
    int32_t (*load)(uint16_t id) = nullptr;
    int32_t (*loadInternal)(uint32_t id) = nullptr;
};

const Sysmodule& GetSysmodule() {
    static Sysmodule api;
    static bool tried = false;
    if (!tried) {
        tried = true;
        const int32_t module = LoadByPath("libSceSysmodule");
        Logf("libSceSysmodule: 0x%x", static_cast<unsigned>(module));
        Resolve(module, "sceSysmoduleLoadModule", api.load);
        Resolve(module, "sceSysmoduleLoadModuleInternal", api.loadInternal);
    }
    return api;
}

}  // namespace

int32_t LoadSystemLibrary(const char* name, uint32_t sysmoduleId) {
    if (sysmoduleId != config::kSysmoduleNone) {
        const Sysmodule& sysmodule = GetSysmodule();
        const bool internal = (sysmoduleId & config::kSysmoduleInternalFlag) != 0;
        if (internal && sysmodule.loadInternal != nullptr) {
            Logf("%s through sysmodule: 0x%x", name, static_cast<unsigned>(sysmodule.loadInternal(sysmoduleId)));
        } else if (!internal && sysmodule.load != nullptr) {
            Logf("%s through sysmodule: 0x%x", name,
                 static_cast<unsigned>(sysmodule.load(static_cast<uint16_t>(sysmoduleId))));
        }
    }
    const int32_t module = LoadByPath(name);
    Logf("%s by path: 0x%x", name, static_cast<unsigned>(module));
    return module;
}

}  // namespace gvr::orbis
