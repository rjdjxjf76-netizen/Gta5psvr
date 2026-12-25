#include "vr_memory.hpp"

#include "io.hpp"
#include "kernel.hpp"

namespace gvr::orbis {

namespace {

constexpr int32_t kOnion = 0;   // write-back: CPU and GPU
constexpr int32_t kGarlic = 3;  // write-combined: GPU
constexpr int32_t kCpuAndGpu = 0x33;
constexpr size_t kMegabyte = 1024 * 1024;
constexpr size_t kAlign = 2 * kMegabyte;

// Two display buffers of 10 MB and 2 MB for the compositor; the tracker adds 48 MB of garlic and 24 MB of onion
// (ALVR-PS4's measurements for tracker profile 0).
constexpr size_t kPictureGarlic = 22 * kMegabyte;
constexpr size_t kPictureOnion = 2 * kMegabyte;
constexpr size_t kTrackingGarlic = 50 * kMegabyte;
constexpr size_t kTrackingOnion = 26 * kMegabyte;

struct Block {
    int32_t type;
    const char* name;
    int64_t physical = -1;
    size_t size = 0;
    uint8_t* address = nullptr;
    size_t used = 0;
};
Block g_garlic{kGarlic, "garlic"};
Block g_onion{kOnion, "onion"};
Lock g_lock;
bool g_open = false;

int32_t (*g_gameAllocate)(int64_t, int64_t, size_t, size_t, int32_t, int64_t*) = nullptr;
int32_t (*g_gameAllocateMain)(size_t, size_t, int32_t, int64_t*) = nullptr;

// As far up as possible, below `end` (0 = the end of memory), out of the way of whatever the game asks for.
bool Allocate(Block& block, size_t size, int64_t end) {
    const Kernel& k = GetKernel();
    if (k.allocateDirect == nullptr || k.directSize == nullptr) return false;
    const int64_t total = static_cast<int64_t>(k.directSize());
    if (end <= 0) end = total;
    const int64_t top = (end - static_cast<int64_t>(size)) & ~static_cast<int64_t>(kAlign - 1);
    int64_t physical = -1;
    int32_t result = top > 0 ? k.allocateDirect(top, end, size, kAlign, block.type, &physical) : -1;
    if (result < 0) result = k.allocateDirect(0, total, size, kAlign, block.type, &physical);
    Logf("memory: %zu MB of %s: 0x%x at 0x%llx", size / kMegabyte, block.name, static_cast<unsigned>(result),
         static_cast<unsigned long long>(physical));
    if (result < 0) return false;
    block.physical = physical;
    block.size = size;
    return true;
}

void Release(Block& block) {
    const Kernel& k = GetKernel();
    if (block.size != 0 && block.address == nullptr && k.releaseDirect != nullptr) {
        (void)k.releaseDirect(block.physical, block.size);
        block.physical = -1;
        block.size = 0;
    }
}

bool Map(Block& block) {
    if (block.address != nullptr) return true;
    const Kernel& k = GetKernel();
    if (block.size == 0 || k.mapDirect == nullptr) return false;
    void* address = nullptr;
    const int32_t result = k.mapDirect(&address, block.size, kCpuAndGpu, 0, block.physical, kAlign);
    if (result < 0 || address == nullptr) {
        Logf("memory: mapping %s failed: 0x%x", block.name, static_cast<unsigned>(result));
        return false;
    }
    block.address = static_cast<uint8_t*>(address);
    return true;
}

bool Get(size_t garlic, size_t onion) {
    Guard guard(g_lock);
    if (g_garlic.size < garlic) Release(g_garlic);
    if (g_onion.size < onion) Release(g_onion);
    if (g_garlic.size == 0 && !Allocate(g_garlic, garlic, 0)) return false;
    if (g_onion.size == 0 && !Allocate(g_onion, onion, g_garlic.physical)) {
        Release(g_garlic);
        return false;
    }
    if (g_garlic.size < garlic || g_onion.size < onion || !Map(g_garlic) || !Map(g_onion)) return false;
    g_open = true;
    return true;
}

// false = there was nothing to give, or it would not have been enough.
bool GiveReserveToGame(size_t wanted) {
    Guard guard(g_lock);
    const size_t reserved = g_garlic.size + g_onion.size;
    if (g_open || reserved == 0) return false;
    if (wanted > reserved + (static_cast<size_t>(FreeDirectMegabytes()) + 1) * kMegabyte) return false;
    Release(g_garlic);
    Release(g_onion);
    return true;
}

int32_t GameAllocate(int64_t from, int64_t to, size_t size, size_t align, int32_t type, int64_t* physical) {
    GVR_GAME_ONLY(g_gameAllocate(from, to, size, align, type, physical));
    const int32_t result = g_gameAllocate(from, to, size, align, type, physical);
    if (result >= 0 || !GiveReserveToGame(size)) return result;
    Logf("memory: the game needed %zu MB more, so it got the VR reserve", size / kMegabyte);
    return g_gameAllocate(from, to, size, align, type, physical);
}

int32_t GameAllocateMain(size_t size, size_t align, int32_t type, int64_t* physical) {
    GVR_GAME_ONLY(g_gameAllocateMain(size, align, type, physical));
    const int32_t result = g_gameAllocateMain(size, align, type, physical);
    if (result >= 0 || !GiveReserveToGame(size)) return result;
    Logf("memory: the game needed %zu MB more, so it got the VR reserve", size / kMegabyte);
    return g_gameAllocateMain(size, align, type, physical);
}

void* Take(Block& block, size_t size, size_t align) {
    if (align < 256) align = 256;
    const size_t start = (block.used + align - 1) / align * align;
    if (block.address == nullptr || start + size > block.size) return nullptr;
    block.used = start + size;
    return block.address + start;
}

}  // namespace

HookList MemoryHooks() {
    static GameHook hooks[] = {
        MakeHook("libkernel", "sceKernelAllocateDirectMemory", GameAllocate, g_gameAllocate),
        MakeHook("libkernel", "sceKernelAllocateMainDirectMemory", GameAllocateMain, g_gameAllocateMain),
    };
    return {hooks, sizeof(hooks) / sizeof(hooks[0])};
}

void ReserveVrMemory() {
    Logf("memory: %u MB free at start", FreeDirectMegabytes());
    Guard guard(g_lock);
    if (!Allocate(g_garlic, kPictureGarlic + kTrackingGarlic, 0)) return;
    if (!Allocate(g_onion, kPictureOnion + kTrackingOnion, g_garlic.physical)) Release(g_garlic);
}

VrMemory OpenVrMemory(bool wantTracking) {
    Logf("memory: %u MB free now", FreeDirectMegabytes());
    if (wantTracking && Get(kPictureGarlic + kTrackingGarlic, kPictureOnion + kTrackingOnion)) {
        return VrMemory::PictureAndTracking;
    }
    return Get(kPictureGarlic, kPictureOnion) ? VrMemory::PictureOnly : VrMemory::None;
}

void* TakeGarlic(size_t size, size_t align) { return Take(g_garlic, size, align); }
void* TakeOnion(size_t size, size_t align) { return Take(g_onion, size, align); }

void ResetVrMemory() {
    g_garlic.used = kDisplayBytes;
    g_onion.used = 0;
}

void* DisplayMemory() { return g_garlic.size < kDisplayBytes ? nullptr : g_garlic.address; }

unsigned FreeDirectMegabytes() {
    const Kernel& k = GetKernel();
    int64_t physical = 0;
    size_t size = 0;
    if (k.availableDirect == nullptr || k.directSize == nullptr ||
        k.availableDirect(0, static_cast<int64_t>(k.directSize()), kAlign, &physical, &size) < 0) {
        return 0;
    }
    return static_cast<unsigned>(size / kMegabyte);
}

}  // namespace gvr::orbis
