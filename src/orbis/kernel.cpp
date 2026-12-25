#include "kernel.hpp"

#include <stdio.h>
#include <string.h>

#include "config.hpp"
#include "io.hpp"
#include "system_libs.hpp"

namespace gvr::orbis {

namespace {

constexpr int32_t kUsualKernelHandle = 0x2001;  // libkernel's handle in PS4 homebrew
constexpr size_t kPage = 0x4000;
constexpr int32_t kRead = 1, kWrite = 2, kExecute = 4;

struct RawModuleInfo {  // OpenOrbis OrbisKernelModuleInfo
    size_t size;
    char name[256];
    struct {
        void* address;
        uint32_t size;
        int32_t protection;
    } segments[4];
    uint32_t segmentCount;
    uint8_t fingerprint[20];
};
static_assert(sizeof(RawModuleInfo) == 352);

int32_t FindKernelModule() {
    void* probe = nullptr;
    if (sceKernelDlsym(kUsualKernelHandle, "sceKernelMprotect", &probe) >= 0 && probe != nullptr) {
        return kUsualKernelHandle;
    }
    return LoadSystemLibrary("libkernel", config::kSysmoduleNone);
}

bool EndsWith(const char* text, const char* end) {
    const size_t length = strlen(text), tail = strlen(end);
    return length >= tail && strcmp(text + length - tail, end) == 0;
}

template <class Accept>
bool SearchModules(const Accept& accept, Module& out) {
    const Kernel& k = GetKernel();
    if (k.getModuleList == nullptr || k.getModuleInfo == nullptr) return false;
    constexpr size_t kMost = 256;
    uint32_t handles[kMost];
    size_t count = 0;
    if (k.getModuleList(handles, kMost, &count) < 0 || count > kMost) return false;
    for (size_t i = 0; i < count; ++i) {
        if (DescribeModule(static_cast<int32_t>(handles[i]), out) && accept(out)) return true;
    }
    return false;
}

}  // namespace

int32_t KernelModule() {
    static int32_t handle = 0;
    if (handle == 0) handle = FindKernelModule();
    return handle;
}

const Kernel& GetKernel() {
    static Kernel k = {};
    static bool ready = false;
    if (ready) return k;
    ready = true;
    const int32_t m = KernelModule();
    Resolve(m, "sceKernelGetModuleList", k.getModuleList);
    Resolve(m, "sceKernelGetModuleInfo", k.getModuleInfo);
    Resolve(m, "sceKernelMprotect", k.protect);
    Resolve(m, "sceKernelQueryMemoryProtection", k.queryProtection);
    Resolve(m, "sceKernelAllocateDirectMemory", k.allocateDirect);
    Resolve(m, "sceKernelAllocateMainDirectMemory", k.allocateMainDirect);
    Resolve(m, "sceKernelMapDirectMemory", k.mapDirect);
    Resolve(m, "sceKernelReleaseDirectMemory", k.releaseDirect);
    Resolve(m, "sceKernelGetDirectMemorySize", k.directSize);
    Resolve(m, "sceKernelAvailableDirectMemorySize", k.availableDirect);
    Resolve(m, "sceKernelMmap", k.map);
    Resolve(m, "sceKernelMunmap", k.unmap);
    Resolve(m, "sceKernelAddUserEventEdge", k.addUserEvent);
    Resolve(m, "sceKernelDeleteUserEvent", k.deleteUserEvent);
    Resolve(m, "sceKernelTriggerUserEvent", k.triggerUserEvent);
    Resolve(m, "sceKernelWaitEqueue", k.waitQueue);
    Resolve(m, "sceKernelReadTsc", k.readTsc);
    Resolve(m, "sceKernelGetCompiledSdkVersion", k.getSdkVersion);
    Resolve(m, "scePthreadSelf", k.threadSelf);
    Resolve(m, "sceKernelFsync", k.sync);
    Resolve(m, "sceKernelRead", k.read);
    Resolve(m, "sceKernelInstallExceptionHandler", k.installHandler);
    Resolve(m, "sceKernelRemoveExceptionHandler", k.removeHandler);
    return k;
}

bool DescribeModule(int32_t handle, Module& out) {
    const Kernel& k = GetKernel();
    if (k.getModuleInfo == nullptr || handle < 0) return false;
    RawModuleInfo raw;
    memset(&raw, 0, sizeof(raw));
    raw.size = sizeof(raw);
    if (k.getModuleInfo(static_cast<uint32_t>(handle), &raw) < 0 || raw.segmentCount > 4) return false;
    out = Module{};
    out.handle = handle;
    raw.name[sizeof(raw.name) - 1] = '\0';
    strncpy(out.name, raw.name, sizeof(out.name) - 1);
    out.segmentCount = raw.segmentCount;
    for (uint32_t i = 0; i < raw.segmentCount; ++i) {
        out.segments[i] = {static_cast<uint8_t*>(raw.segments[i].address), raw.segments[i].size,
                           raw.segments[i].protection};
    }
    return true;
}

bool FindGameModule(Module& out) {
    // The program itself is listed first; its name is normally eboot.bin.
    if (SearchModules([](const Module& m) { return strcmp(m.name, "eboot.bin") == 0; }, out)) return true;
    return SearchModules([](const Module& m) { return !EndsWith(m.name, "prx"); }, out);
}

bool FindModule(const char* prefix, Module& out) {
    const size_t length = strlen(prefix);
    return SearchModules([=](const Module& m) { return strncmp(m.name, prefix, length) == 0; }, out);
}

bool Writable(const void* address) {
    const Kernel& k = GetKernel();
    void* first = nullptr;
    void* last = nullptr;
    int32_t protection = 0;
    return k.queryProtection != nullptr &&
           k.queryProtection(const_cast<void*>(address), &first, &last, &protection) >= 0 && (protection & kWrite) != 0;
}

bool Readable(const void* address, size_t size) {
    const Kernel& k = GetKernel();
    if (k.queryProtection == nullptr || address == nullptr) return false;
    uintptr_t at = reinterpret_cast<uintptr_t>(address);
    const uintptr_t end = at + size;
    while (at < end) {
        void* first = nullptr;
        void* last = nullptr;
        int32_t protection = 0;
        if (k.queryProtection(reinterpret_cast<void*>(at), &first, &last, &protection) < 0) return false;
        const uintptr_t next = reinterpret_cast<uintptr_t>(last);
        if ((protection & kRead) == 0 || next <= at) return false;
        at = next;
    }
    return true;
}

int SwapPointers(const Module& module, PointerSwap* swaps, size_t count, size_t most) {
    const Kernel& k = GetKernel();
    if (k.protect == nullptr) return 0;
    uint64_t lowest = UINT64_MAX, highest = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint64_t value = reinterpret_cast<uint64_t>(swaps[i].from);
        if (value == 0) continue;
        if (value < lowest) lowest = value;
        if (value > highest) highest = value;
    }
    if (highest == 0) return 0;

    // The import table is one block near the start of the data. Reading further than needed would touch the game's
    // zeroed memory for nothing.
    constexpr size_t kAfterLastHit = 1024 * 1024;
    int replaced = 0;
    size_t sinceHit = 0;
    for (uint32_t s = 0; s < module.segmentCount; ++s) {
        const Segment& segment = module.segments[s];
        if ((segment.protection & kExecute) != 0 || segment.address == nullptr) continue;
        auto* const words = reinterpret_cast<uint64_t*>((reinterpret_cast<uintptr_t>(segment.address) + 7) & ~7ull);
        const size_t limit = segment.size < most ? segment.size : most;
        uintptr_t writablePage = 0;
        for (size_t i = 0; i + 1 <= limit / 8; ++i) {
            const uint64_t value = __atomic_load_n(&words[i], __ATOMIC_RELAXED);
            sinceHit += 8;
            if (replaced > 0 && sinceHit > kAfterLastHit) return replaced;
            if (value < lowest || value > highest) continue;
            for (size_t h = 0; h < count; ++h) {
                if (reinterpret_cast<uint64_t>(swaps[h].from) != value || value == 0) continue;
                if (swaps[h].to == nullptr) {
                    ++swaps[h].slots;
                    ++replaced;
                    sinceHit = 0;
                    break;
                }
                const uintptr_t page = reinterpret_cast<uintptr_t>(&words[i]) & ~(kPage - 1);
                if (page != writablePage) {
                    const int32_t result = k.protect(reinterpret_cast<void*>(page), kPage, kRead | kWrite);
                    int32_t protection = 0;
                    void* first = nullptr;
                    void* last = nullptr;
                    if (result < 0 && (k.queryProtection == nullptr ||
                                       k.queryProtection(&words[i], &first, &last, &protection) < 0 ||
                                       (protection & kWrite) == 0)) {
                        Logf("  %s: its table is read-only (0x%x)", swaps[h].name, static_cast<unsigned>(result));
                        break;
                    }
                    writablePage = page;
                }
                __atomic_store_n(&words[i], reinterpret_cast<uint64_t>(swaps[h].to), __ATOMIC_RELEASE);
                ++swaps[h].slots;
                ++replaced;
                sinceHit = 0;
                break;
            }
        }
    }
    return replaced;
}

void NameAddress(const void* address, char* out, size_t size) {
    const auto* const at = static_cast<const uint8_t*>(address);
    Module module;
    const bool found = SearchModules([at](const Module& m) {
        for (uint32_t i = 0; i < m.segmentCount; ++i) {
            const Segment& s = m.segments[i];
            if (at >= s.address && at < s.address + s.size) return true;
        }
        return false;
    }, module);
    if (!found) {
        snprintf(out, size, "?");
        return;
    }
    snprintf(out, size, "%s+0x%llx", module.name, static_cast<unsigned long long>(at - module.segments[0].address));
}

bool StartThread(void* (*entry)(void*), const char* name, size_t stackBytes, int priority) {
    OrbisPthreadAttr attr;
    const bool haveAttr = scePthreadAttrInit(&attr) == 0;
    if (haveAttr) {
        (void)scePthreadAttrSetstacksize(&attr, stackBytes);
        (void)scePthreadAttrSetaffinity(&attr, config::kThreadCores);
    }
    OrbisPthread thread;
    const int32_t result = scePthreadCreate(&thread, haveAttr ? &attr : nullptr, entry, nullptr, name);
    if (haveAttr) (void)scePthreadAttrDestroy(&attr);
    if (result != 0) {
        Logf("%s: scePthreadCreate failed 0x%x", name, static_cast<unsigned>(result));
        return false;
    }
    const int32_t set = scePthreadSetprio(thread, priority);
    Logf("%s started, set priority: 0x%x", name, static_cast<unsigned>(set));
    return true;
}

}  // namespace gvr::orbis
