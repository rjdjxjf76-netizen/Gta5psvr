// Kernel functions the headset picture needs, looked up at run time so that none of them can stop the plugin from
// loading, plus the list of loaded modules.
#pragma once

#include <orbis/libkernel.h>
#include <stddef.h>
#include <stdint.h>

namespace gvr::orbis {

struct KernelEvent {  // struct kevent of the PS4 kernel
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    uint32_t fflags;
    int64_t data;
    void* userData;
};
static_assert(sizeof(KernelEvent) == 32);

struct Kernel {
    int32_t (*getModuleList)(uint32_t* handles, size_t capacity, size_t* count);
    int32_t (*getModuleInfo)(uint32_t handle, void* info);
    int32_t (*protect)(const void* address, size_t size, int32_t protection);
    int32_t (*queryProtection)(void* address, void** start, void** end, int32_t* protection);
    int32_t (*allocateDirect)(int64_t from, int64_t to, size_t size, size_t align, int32_t type, int64_t* physical);
    int32_t (*allocateMainDirect)(size_t size, size_t align, int32_t type, int64_t* physical);
    int32_t (*mapDirect)(void** address, size_t size, int32_t protection, int32_t flags, int64_t physical, size_t align);
    int32_t (*releaseDirect)(int64_t physical, size_t size);
    size_t (*directSize)();
    int32_t (*availableDirect)(int64_t from, int64_t to, size_t align, int64_t* physical, size_t* size);
    int32_t (*map)(void* address, size_t size, int32_t protection, int32_t flags, int32_t file, int64_t offset, void** out);
    int32_t (*unmap)(void* address, size_t size);
    int32_t (*addUserEvent)(uint64_t queue, int32_t id);
    int32_t (*deleteUserEvent)(uint64_t queue, int32_t id);
    int32_t (*triggerUserEvent)(uint64_t queue, int32_t id, void* userData);
    int32_t (*waitQueue)(uint64_t queue, KernelEvent* events, int32_t capacity, int32_t* count, uint32_t* timeoutUs);
    uint64_t (*readTsc)();
    int32_t (*getSdkVersion)(int32_t* version);
    void* (*threadSelf)();
    int32_t (*sync)(int32_t file);
    int32_t (*installHandler)(int32_t signal, void (*handler)(int32_t signal, void* context));
    int32_t (*removeHandler)(int32_t signal);
    int64_t (*read)(int32_t file, void* out, size_t size);
};

// Looks everything up on the first call.
[[nodiscard]] const Kernel& GetKernel();

// libkernel's module handle, or < 0.
[[nodiscard]] int32_t KernelModule();

struct Segment {
    uint8_t* address;
    uint32_t size;
    int32_t protection;  // 1 read, 2 write, 4 execute
};

struct Module {
    int32_t handle = -1;
    char name[64] = {};
    Segment segments[4] = {};
    uint32_t segmentCount = 0;
};

// The game's own program.
[[nodiscard]] bool FindGameModule(Module& out);
// The first loaded module whose file name starts with `prefix`.
[[nodiscard]] bool FindModule(const char* prefix, Module& out);
[[nodiscard]] bool DescribeModule(int32_t handle, Module& out);

// By the CPU.
[[nodiscard]] bool Readable(const void* address, size_t size);
[[nodiscard]] bool Writable(const void* address);  // the 8 bytes there

struct PointerSwap {
    const char* name;
    void* from;
    void* to;  // null = only count
    int slots;  // how many copies of the pointer were replaced
};

// Replaces function pointers in a module's writable data. That is where a module keeps the addresses of the
// functions it imports, so this redirects that module's calls, and nobody else's, without patching any code.
// `limit`: how much of each segment to look at, in bytes.
int SwapPointers(const Module& module, PointerSwap* swaps, size_t count, size_t limit = 64 * 1024 * 1024);

// "libSceHmd.sprx+0x1234", or "?" for an address in no module.
void NameAddress(const void* address, char* out, size_t size);

// A short critical section. Waits by sleeping, so a low-priority holder always gets to finish.
class Lock {
public:
    void Take() {
        for (int spins = 0; __atomic_exchange_n(&held_, 1, __ATOMIC_ACQUIRE) != 0; ++spins) {
            if (spins < 50) __builtin_ia32_pause();
            else sceKernelUsleep(50);
        }
    }
    void Give() { __atomic_store_n(&held_, 0, __ATOMIC_RELEASE); }

private:
    int held_ = 0;
};

class Guard {
public:
    explicit Guard(Lock& lock) : lock_(lock) { lock_.Take(); }
    ~Guard() { lock_.Give(); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

private:
    Lock& lock_;
};

// Our own threads. `stop` flags are up to the caller. Lower priority number = runs first.
[[nodiscard]] bool StartThread(void* (*entry)(void*), const char* name, size_t stackBytes, int priority);

}  // namespace gvr::orbis
