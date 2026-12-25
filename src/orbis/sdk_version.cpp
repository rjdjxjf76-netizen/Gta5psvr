#include "sdk_version.hpp"

#include "config.hpp"
#include "io.hpp"
#include "kernel.hpp"
#include "near_hook.hpp"

namespace gvr::orbis {

namespace {

void* g_newSdkThread = nullptr;
int32_t (*g_readReal)(int32_t* version) = nullptr;  // null = the system function is not redirected

int32_t AlwaysNew(int32_t* version) {
    if (version == nullptr) return GetKernel().getSdkVersion(version);
    *version = static_cast<int32_t>(config::kVrSdkVersion);
    return 0;
}

int32_t NewForOneThread(int32_t* version) {
    void* const thread = __atomic_load_n(&g_newSdkThread, __ATOMIC_ACQUIRE);
    if (thread != nullptr && version != nullptr && GetKernel().threadSelf() == thread) return AlwaysNew(version);
    int32_t (*const real)(int32_t*) = __atomic_load_n(&g_readReal, __ATOMIC_ACQUIRE);
    return real != nullptr ? real(version) : GetKernel().getSdkVersion(version);
}

bool RedirectOnce() {
    static bool tried = false;
    if (!tried) {
        tried = true;
        NearHook hook;
        if (!InstallNearHook(reinterpret_cast<void*>(GetKernel().getSdkVersion), reinterpret_cast<void*>(&NewForOneThread),
                             hook, reinterpret_cast<void**>(&g_readReal))) {
            Logf("SDK version function not redirected: %s", hook.problem);
        }
    }
    return __atomic_load_n(&g_readReal, __ATOMIC_ACQUIRE) != nullptr;
}

void SwapIn(const char* prefix, int32_t (*replacement)(int32_t*)) {
    Module module;
    if (GetKernel().getSdkVersion == nullptr || !FindModule(prefix, module)) return;
    PointerSwap swap = {"sceKernelGetCompiledSdkVersion", reinterpret_cast<void*>(GetKernel().getSdkVersion),
                        reinterpret_cast<void*>(replacement), 0};
    const int replaced = SwapPointers(module, &swap, 1);
    Logf("%s sees SDK 0x%x: %d pointers", module.name, static_cast<unsigned>(config::kVrSdkVersion), replaced);
}

}  // namespace

void ShowNewSdkTo(const char* modulePrefix) { SwapIn(modulePrefix, &AlwaysNew); }

NewSdkForThisThread::NewSdkForThisThread(const char* sharedModule) {
    if (GetKernel().threadSelf == nullptr || GetKernel().getSdkVersion == nullptr) return;
    if (!RedirectOnce() && sharedModule != nullptr) SwapIn(sharedModule, &NewForOneThread);
    __atomic_store_n(&g_newSdkThread, GetKernel().threadSelf(), __ATOMIC_RELEASE);
}

NewSdkForThisThread::~NewSdkForThisThread() { __atomic_store_n(&g_newSdkThread, nullptr, __ATOMIC_RELEASE); }

}  // namespace gvr::orbis
