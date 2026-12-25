#include "fake_game.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

#include "rotation.hpp"

namespace {

using gvr::Angles;
using gvr::FromAngles;
using gvr::Quat;

constexpr int32_t Code(uint32_t value) { return static_cast<int32_t>(value); }
constexpr int32_t kInvalid = Code(0x80020016);
constexpr int32_t kNoMemory = Code(0x80020023);
constexpr int32_t kTimedOut = Code(0x8002003C);
constexpr int32_t kNotFound = Code(0x80020002);

GameContext c;
std::mutex g_mutex;  // guards everything below; never held while sleeping

uint64_t Now() { return c.time->Now(); }

template <class Fn>
void Spawn(Fn function) {
    c.time->ThreadStarted();
    std::thread([function] {
        function();
        c.time->ThreadEnded();
    }).detach();
}

// ---- modules

constexpr uint64_t kProgram = 0x400000;
constexpr uint64_t kCodeSize = 0x2C00000;
constexpr uint64_t kImports = kProgram + kCodeSize;  // read-only after loading, like the real one may be
constexpr uint64_t kImportsSize = 0x8000;
constexpr uint64_t kData = kImports + kImportsSize;
constexpr uint64_t kDataSize = 0x800000;
constexpr uint64_t kNativeTable = 0x3644A28;

struct FakeModule {
    int32_t handle;
    std::string name;
    std::vector<std::pair<void*, std::pair<uint32_t, int32_t>>> segments;
};
std::vector<FakeModule> g_modules;
std::map<std::string, size_t> g_importIndex;  // name -> slot
alignas(0x4000) uint8_t g_libraryData[16][0x4000];
std::map<std::string, uint32_t> g_sdkAtLoad;
std::map<std::string, void**> g_sdkSlot;  // where each Sony library keeps its pointer to sceKernelGetCompiledSdkVersion

template <class Fn>
Fn Import(const char* name) {
    void* const* const table = reinterpret_cast<void* const*>(kImports + 0x100);
    return reinterpret_cast<Fn>(__atomic_load_n(&table[g_importIndex.at(name)], __ATOMIC_ACQUIRE));
}

uint32_t SdkSeenBy(const std::string& library) {
    if (c.scenario->sdkReadAtLoad && library != "libSceVideoOut") return g_sdkAtLoad.at(library);
    int32_t version = 0;
    void* const function = __atomic_load_n(g_sdkSlot.at(library), __ATOMIC_ACQUIRE);
    reinterpret_cast<int32_t (*)(int32_t*)>(function)(&version);
    return static_cast<uint32_t>(version);
}

int32_t GetModuleList(uint32_t* handles, size_t capacity, size_t* count) {
    if (capacity < g_modules.size()) return kNoMemory;
    for (size_t i = 0; i < g_modules.size(); ++i) handles[i] = static_cast<uint32_t>(g_modules[i].handle);
    *count = g_modules.size();
    return 0;
}

int32_t GetModuleInfo(uint32_t handle, uint8_t* info) {
    uint64_t size = 0;
    memcpy(&size, info, 8);
    if (size != 352) return kInvalid;
    for (const FakeModule& module : g_modules) {
        if (static_cast<uint32_t>(module.handle) != handle) continue;
        strncpy(reinterpret_cast<char*>(info + 8), module.name.c_str(), 255);
        for (size_t i = 0; i < module.segments.size(); ++i) {
            memcpy(info + 264 + i * 16, &module.segments[i].first, 8);
            memcpy(info + 264 + i * 16 + 8, &module.segments[i].second.first, 4);
            memcpy(info + 264 + i * 16 + 12, &module.segments[i].second.second, 4);
        }
        const auto count = static_cast<uint32_t>(module.segments.size());
        memcpy(info + 328, &count, 4);
        return 0;
    }
    return Code(0x80020003);
}

// ---- memory

struct Range {
    uint64_t start, end;
    int32_t protection;
};
std::vector<Range> g_ranges;  // what sceKernelQueryMemoryProtection knows
struct Direct {
    int64_t start, end;
};
std::vector<Direct> g_direct;
int64_t DirectTotal() { return static_cast<int64_t>(c.scenario->directMegabytes) << 20; }

void Know(const void* address, uint64_t size, int32_t protection) {
    const auto start = reinterpret_cast<uint64_t>(address);
    g_ranges.push_back({start, start + size, protection});
}

int32_t QueryProtection(void* address, void** start, void** end, int32_t* protection) {
    std::lock_guard lock(g_mutex);
    const auto at = reinterpret_cast<uint64_t>(address);
    for (const Range& range : g_ranges) {
        if (at < range.start || at >= range.end) continue;
        *start = reinterpret_cast<void*>(range.start);
        *end = reinterpret_cast<void*>(range.end);
        *protection = range.protection;
        return 0;
    }
    return kInvalid;
}

int32_t Protect(void* address, size_t size, int32_t protection) {
    if ((reinterpret_cast<uint64_t>(address) & 0x3FFF) != 0) c.mistake("mprotect of a partial page");
    if (c.scenario->codeProtected && (protection & 4) != 0) return Code(0x8002000D);
    const int native = ((protection & 1) != 0 ? PROT_READ : 0) | ((protection & 2) != 0 ? PROT_WRITE : 0) |
                       ((protection & 4) != 0 ? PROT_EXEC : 0);
    return mprotect(address, size, native) == 0 ? 0 : kInvalid;
}

int32_t Map(void* address, size_t size, int32_t protection, int32_t flags, int32_t file, int64_t, void** out) {
    if (flags != 0x1002 || file != -1 || protection != 7) c.mistake("odd sceKernelMmap");
    void* const got = mmap(address, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (got == MAP_FAILED) return kNoMemory;
    *out = got;
    return 0;
}
int32_t Unmap(void* address, size_t size) { return munmap(address, size) == 0 ? 0 : kInvalid; }

size_t DirectSize() { return static_cast<size_t>(DirectTotal()); }

int32_t AllocateDirect(int64_t from, int64_t to, size_t size, size_t align, int32_t type, int64_t* physical) {
    if ((size & 0x3FFF) != 0 || (align != 0 && (align & (align - 1)) != 0) || (type != 0 && type != 3)) {
        c.mistake("odd direct memory request");
        return kInvalid;
    }
    std::lock_guard lock(g_mutex);
    if (align == 0) align = 0x4000;
    std::sort(g_direct.begin(), g_direct.end(), [](const Direct& a, const Direct& b) { return a.start < b.start; });
    int64_t at = (from + static_cast<int64_t>(align) - 1) / static_cast<int64_t>(align) * static_cast<int64_t>(align);
    for (const Direct& used : g_direct) {
        if (used.end <= at) continue;
        if (used.start >= at + static_cast<int64_t>(size)) break;
        at = (used.end + static_cast<int64_t>(align) - 1) / static_cast<int64_t>(align) * static_cast<int64_t>(align);
    }
    if (at + static_cast<int64_t>(size) > std::min(to, DirectTotal())) return kNoMemory;
    g_direct.push_back({at, at + static_cast<int64_t>(size)});
    *physical = at;
    return 0;
}
int32_t AllocateMainDirect(size_t size, size_t align, int32_t type, int64_t* physical) {
    return AllocateDirect(0, DirectTotal(), size, align, type, physical);
}
int32_t ReleaseDirect(int64_t physical, size_t size) {
    std::lock_guard lock(g_mutex);
    for (size_t i = 0; i < g_direct.size(); ++i) {
        if (g_direct[i].start == physical && g_direct[i].end == physical + static_cast<int64_t>(size)) {
            g_direct.erase(g_direct.begin() + static_cast<long>(i));
            return 0;
        }
    }
    c.mistake("released direct memory that was not allocated");
    return kInvalid;
}
int32_t AvailableDirect(int64_t, int64_t, size_t, int64_t* physical, size_t* size) {
    std::lock_guard lock(g_mutex);
    std::sort(g_direct.begin(), g_direct.end(), [](const Direct& a, const Direct& b) { return a.start < b.start; });
    int64_t at = 0;
    *size = 0;
    const auto consider = [&](int64_t start, int64_t end) {
        if (end - start > static_cast<int64_t>(*size)) {
            *size = static_cast<size_t>(end - start);
            *physical = start;
        }
    };
    for (const Direct& used : g_direct) {
        consider(at, used.start);
        at = std::max(at, used.end);
    }
    consider(at, DirectTotal());
    return *size > 0 ? 0 : kNoMemory;
}
int32_t MapDirect(void** address, size_t size, int32_t protection, int32_t, int64_t, size_t align) {
    if (protection != 0x33) c.mistake("direct memory mapped without GPU access");
    void* const got = mmap(nullptr, size + align, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (got == MAP_FAILED) return kNoMemory;
    const uint64_t at = (reinterpret_cast<uint64_t>(got) + align - 1) / align * align;
    *address = reinterpret_cast<void*>(at);
    std::lock_guard lock(g_mutex);
    Know(*address, size, 0x33);
    return 0;
}

// ---- event queues

struct Event {
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    uint32_t fflags;
    int64_t data;
    void* userData;
};
struct Registered {
    Event event;
    bool pending;
};
std::map<uint64_t, std::vector<Registered>> g_queues;

int32_t CreateQueue(uint64_t* queue, const char*) {
    std::lock_guard lock(g_mutex);
    *queue = 0x900 + g_queues.size();
    g_queues[*queue] = {};
    return 0;
}
int32_t AddEvent(uint64_t queue, uint64_t ident, int16_t filter, void* userData) {
    std::lock_guard lock(g_mutex);
    const auto found = g_queues.find(queue);
    if (found == g_queues.end()) return Code(0x80020009);
    for (const Registered& r : found->second) {
        if (r.event.ident == ident && r.event.filter == filter) return 0;
    }
    found->second.push_back({{ident, filter, 1, 0, 0, userData}, false});
    return 0;
}
int32_t DeleteEvent(uint64_t queue, uint64_t ident, int16_t filter) {
    std::lock_guard lock(g_mutex);
    auto& events = g_queues[queue];
    for (size_t i = 0; i < events.size(); ++i) {
        if (events[i].event.ident == ident && events[i].event.filter == filter) {
            events.erase(events.begin() + static_cast<long>(i));
            return 0;
        }
    }
    return kNotFound;
}
int32_t AddUserEvent(uint64_t queue, int32_t id) { return AddEvent(queue, static_cast<uint64_t>(id), -11, nullptr); }
int32_t DeleteUserEvent(uint64_t queue, int32_t id) { return DeleteEvent(queue, static_cast<uint64_t>(id), -11); }
int32_t TriggerUserEvent(uint64_t queue, int32_t id, void* userData) {
    std::lock_guard lock(g_mutex);
    for (Registered& r : g_queues[queue]) {
        if (r.event.ident == static_cast<uint64_t>(id) && r.event.filter == -11) {
            r.event.userData = userData;
            r.pending = true;
            return 0;
        }
    }
    c.mistake("triggered a user event nobody registered");
    return kNotFound;
}
int32_t WaitQueue(uint64_t queue, Event* events, int32_t capacity, int32_t* count, uint32_t* timeoutUs) {
    const uint64_t start = Now();
    for (;;) {
        {
            std::lock_guard lock(g_mutex);
            *count = 0;
            for (Registered& r : g_queues[queue]) {
                if (!r.pending || *count >= capacity) continue;
                events[(*count)++] = r.event;
                r.pending = false;
            }
            if (*count > 0) return 0;
        }
        if (timeoutUs != nullptr && Now() - start >= *timeoutUs) return kTimedOut;
        c.time->Sleep(500);
    }
}

// ---- video output

struct Attribute {
    uint32_t format;
    int32_t tiling, aspect;
    uint32_t width, height, pitch, option, reserved0;
    uint64_t reserved1;
};
struct Slot {
    uint8_t* address = nullptr;
    Attribute attribute = {};
    int group = -1;
};
struct Status {
    uint64_t count, processTime, tsc;
    int64_t argument;
    uint64_t submitTsc, reserved0;
    int32_t gpuPending, pending, current;
    uint32_t reserved1;
};
struct Flip {
    int32_t index;
    int64_t argument;
    bool fromCompositor;
};

bool g_videoOpen = false;
Slot g_slots[16];
int g_groups = 0;
Status g_status = {0, 0, 0, -1, 0, 0, 0, 0, -1, 0};
std::deque<Flip> g_flipQueue;
int32_t g_flipRate = 0;
uint64_t g_labels[16];
uint64_t g_rate = 3;
uint64_t g_vblanks = 0;
bool g_compositorRuns = false;
uint64_t g_lastGameFlipUs = 0;

int32_t VideoOpen(int32_t, int32_t bus, int32_t, const void*) {
    std::lock_guard lock(g_mutex);
    if (g_videoOpen || bus != 0) return Code(0x80290009);
    g_videoOpen = true;
    return 1;
}
int32_t VideoClose(int32_t) { return 0; }
int32_t VideoRegister(int32_t handle, int32_t first, void* const* addresses, int32_t count, const Attribute* attribute) {
    const bool vr = attribute->option == 7;
    if (vr && SdkSeenBy("libSceVideoOut") < 0x04500000) return Code(0x80290001);
    if (!vr && SdkSeenBy("libSceVideoOut") >= 0x04500000) c.mistake("the game was shown the wrong SDK version");
    if (vr && c.scenario->vrBufferError != 0) return c.scenario->vrBufferError;
    std::lock_guard lock(g_mutex);
    if (handle != 1 || first < 0 || first + count > 16) return Code(0x80290001);
    if (attribute->option != 0 && !vr) return Code(0x80290001);
    if (vr && (attribute->format != 0x80000000u || attribute->tiling != 0 || attribute->pitch != 1920 || count != 2)) {
        c.mistake("VR buffers with an attribute the compositor refuses");
    }
    for (int i = first; i < first + count; ++i) {
        if (g_slots[i].address != nullptr) return Code(0x80290010);
    }
    for (int i = 0; i < count; ++i) {
        g_slots[first + i] = {static_cast<uint8_t*>(addresses[i]), *attribute, g_groups};
        g_labels[first + i] = 0;
    }
    return g_groups++;
}
int32_t VideoUnregister(int32_t, int32_t group) {
    std::lock_guard lock(g_mutex);
    if (g_compositorRuns) c.mistake("buffers unregistered while the compositor runs");
    for (Slot& slot : g_slots) {
        if (slot.address != nullptr && slot.group == group) slot = Slot{};
    }
    return 0;
}
int32_t VideoAddFlipEvent(uint64_t queue, int32_t, void* userData) { return AddEvent(queue, 6, -13, userData); }
int32_t VideoDeleteFlipEvent(uint64_t queue, int32_t) { return DeleteEvent(queue, 6, -13); }
int32_t VideoSetFlipRate(int32_t, int32_t rate) {
    std::lock_guard lock(g_mutex);
    g_flipRate = rate;
    return 0;
}

// Call with g_mutex held.
int32_t QueueFlip(int32_t index, int64_t argument, bool fromCompositor, bool eop) {
    if (index >= 0 && (index > 15 || g_slots[index].address == nullptr)) return Code(0x80290002);
    if (g_flipQueue.size() >= 16) return Code(0x80290012);
    if (!fromCompositor && g_compositorRuns) c.mistake("the game flipped while the headset compositor owns the screen");
    g_flipQueue.push_back({index, argument, fromCompositor});
    ++g_status.pending;
    if (eop) ++g_status.gpuPending;
    if (!fromCompositor) {
        ++c.record->tvFlips;
        g_lastGameFlipUs = Now();
        c.record->lastTvFlipUs = g_lastGameFlipUs;
    }
    return 0;
}
int32_t VideoSubmitFlip(int32_t, int32_t index, int32_t, int64_t argument) {
    std::lock_guard lock(g_mutex);
    return QueueFlip(index, argument, false, false);
}
int32_t VideoGetFlipStatus(int32_t, Status* status) {
    std::lock_guard lock(g_mutex);
    *status = g_status;
    return 0;
}
int32_t VideoIsFlipPending(int32_t) {
    std::lock_guard lock(g_mutex);
    return g_status.pending;
}
int32_t VideoWaitVblank(int32_t) {
    const uint64_t before = __atomic_load_n(&g_vblanks, __ATOMIC_ACQUIRE);
    while (__atomic_load_n(&g_vblanks, __ATOMIC_ACQUIRE) == before) c.time->Sleep(500);
    return 0;
}
int32_t VideoGetLabels(int32_t, uint64_t** labels) {
    *labels = g_labels;
    return 16;
}
int32_t VideoGetResolution(int32_t, uint8_t* out) {
    std::lock_guard lock(g_mutex);
    const int32_t size[4] = {1920, 1080, 1920, 1080};
    memcpy(out, size, sizeof(size));
    memcpy(out + 16, &g_rate, 8);
    return 0;
}
int32_t VideoConfigureMode(int32_t handle, uint32_t reserved, const uint8_t* mode, const void* options, uint32_t size,
                           uint32_t optionSize) {
    uint32_t modeSize = 0;
    uint64_t rate = 0, resolution = 0;
    memcpy(&modeSize, mode, 4);
    memcpy(&rate, mode + 8, 8);
    memcpy(&resolution, mode + 16, 8);
    if (handle != 1 || reserved != 0 || size != 0x20 || modeSize != 0x20 || optionSize != 0x10 ||
        resolution != 0xFFFFFFFFC1FFFFFFull) {
        c.mistake("odd output mode");
        return Code(0x80290001);
    }
    if (rate == 13 && c.scenario->modeError != 0) return c.scenario->modeError;
    if (rate == 13 && c.scenario->modeNeedsOptions && options == nullptr) return Code(0x80290001);
    if (SdkSeenBy("libSceVideoOut") < 0x04500000) return Code(0x80290001);
    if (g_compositorRuns) c.mistake("output mode changed while the compositor runs");
    Spawn([rate] {
        c.time->Sleep(150'000);
        std::lock_guard lock(g_mutex);
        g_rate = rate;
        c.record->outputRate = rate;
    });
    return 0;
}

void VideoThread() {
    int previous = -1;
    for (;;) {
        c.time->Sleep(g_rate == 13 ? 8341 : 16683);
        std::lock_guard lock(g_mutex);
        __atomic_add_fetch(&g_vblanks, 1, __ATOMIC_RELEASE);
        if (g_flipQueue.empty() || g_vblanks % static_cast<uint64_t>(g_flipRate + 1) != 0) continue;
        const Flip flip = g_flipQueue.front();
        g_flipQueue.pop_front();
        ++g_status.count;
        --g_status.pending;
        g_status.gpuPending = 0;
        g_status.argument = flip.argument;
        g_status.current = flip.index;
        if (previous >= 0 && previous != flip.index) g_labels[previous] = 0;
        previous = flip.index;
        for (auto& [id, events] : g_queues) {
            for (Registered& r : events) {
                if (r.event.filter != -13) continue;
                const int64_t before = r.pending ? r.event.data >> 12 & 15 : 0;
                r.event.data = flip.argument << 16 | std::min<int64_t>(before + 1, 15) << 12;
                r.pending = true;
            }
        }
    }
}

// ---- GPU

struct Rect {
    float x, y, w, h;
    int r, g, b;
};
struct FrameTruth {
    Angles camera;
    float fov = 50;
    bool playing = false;
    std::vector<Rect> rects;
};
std::map<uint32_t, FrameTruth> g_frames;  // by game frame number
int64_t g_content[16];                    // which frame a display buffer holds; -1 = being drawn right now
std::deque<std::vector<std::pair<uint32_t*, uint32_t>>> g_gpuWork;

constexpr uint32_t kDraw = 0xD3A30001u, kWaitLabel = 0xD3A30002u, kRealFlip = 0xD3A30003u;

void DrawFrame(uint32_t frame, uint32_t buffer) {
    {
        std::lock_guard lock(g_mutex);
        g_content[buffer] = -1;
    }
    c.time->Sleep(c.scenario->gpuFrameUs);
    std::lock_guard lock(g_mutex);
    const Slot& slot = g_slots[buffer];
    const FrameTruth& truth = g_frames[frame];
    auto* const pixels = reinterpret_cast<uint32_t*>(slot.address);
    for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x) {
            uint32_t red = 90, green = 120, blue = 60;
            for (const Rect& rect : truth.rects) {
                const float u = (static_cast<float>(x) + 0.5f) / 1920, v = (static_cast<float>(y) + 0.5f) / 1080;
                if (fabsf(u - rect.x) > rect.w / 2 || fabsf(v - rect.y) > rect.h / 2) continue;
                red = static_cast<uint32_t>(rect.r);
                green = static_cast<uint32_t>(rect.g);
                blue = static_cast<uint32_t>(rect.b);
            }
            const uint32_t pixel = slot.attribute.format == 0x80002200u ? blue << 16 | green << 8 | red
                                                                        : red << 16 | green << 8 | blue;
            const uint32_t tile = (x & 1) | (x >> 1 & 1) << 1 | (y & 1) << 2 | (x >> 2 & 1) << 3 | (y >> 1 & 1) << 4 |
                                  (y >> 2 & 1) << 5;
            pixels[slot.attribute.tiling == 0 ? tile : y * slot.attribute.pitch + x] = 0xFF000000u | pixel;
        }
    }
    g_content[buffer] = frame;
}

void Execute(const uint32_t* words, uint32_t count) {
    uint32_t at = 0;
    while (at < count) {
        const uint32_t* w = words + at;
        if (w[0] >> 30 != 3) {
            c.mistake("the GPU met a broken packet");
            return;
        }
        const uint32_t length = (w[0] >> 16 & 0x3FFF) + 2;
        const uint32_t opcode = w[0] >> 8 & 0xFF;
        if (at + length > count) {
            c.mistake("a packet runs past its command buffer");
            return;
        }
        const auto write = [](uint64_t address, uint64_t value, bool wide) {
            if (wide) __atomic_store_n(reinterpret_cast<uint64_t*>(address), value, __ATOMIC_RELEASE);
            else __atomic_store_n(reinterpret_cast<uint32_t*>(address), static_cast<uint32_t>(value), __ATOMIC_RELEASE);
        };
        if (opcode == 0x10 && w[1] == kDraw) {
            DrawFrame(w[2], w[3]);
        } else if (opcode == 0x10 && w[1] == kWaitLabel) {
            const uint64_t start = Now();
            bool told = false;
            while (__atomic_load_n(&g_labels[w[2]], __ATOMIC_ACQUIRE) != 0) {
                c.time->Sleep(500);
                if (!told && Now() - start > 1'000'000) {
                    told = true;
                    c.mistake("the GPU waited over a second for a display buffer: a real console resets it");
                }
            }
        } else if (opcode == 0x10 && w[1] == kRealFlip) {
            std::lock_guard lock(g_mutex);
            g_labels[w[2]] = 1;
            int64_t argument = 0;
            memcpy(&argument, w + 3, 8);
            if (QueueFlip(static_cast<int32_t>(w[2]), argument, false, true) < 0) c.mistake("the driver could not flip");
        } else if (opcode == 0x47) {
            const uint64_t address = w[2] | static_cast<uint64_t>(w[3] & 0xFFFF) << 32;
            const uint32_t select = w[3] >> 29;
            if (select == 2) write(address, w[4] | static_cast<uint64_t>(w[5]) << 32, true);
            if (select == 1) write(address, w[4], false);
            if ((w[3] >> 24 & 3) != 0) ++c.record->gpuInterrupts;
        } else if (opcode == 0x37) {
            write(w[2] | static_cast<uint64_t>(w[3]) << 32, w[4], false);
        } else if (opcode != 0x10) {
            c.mistake("the GPU met an unknown packet");
        }
        at += length;
    }
}

void GpuThread() {
    for (;;) {
        std::vector<std::pair<uint32_t*, uint32_t>> work;
        {
            std::lock_guard lock(g_mutex);
            if (!g_gpuWork.empty()) {
                work = g_gpuWork.front();
                g_gpuWork.pop_front();
            }
        }
        if (work.empty()) c.time->Sleep(500);
        for (const auto& [words, count] : work) Execute(words, count);
    }
}

int32_t Submit(uint32_t count, void** draw, uint32_t* sizes, void**, uint32_t*) {
    std::vector<std::pair<uint32_t*, uint32_t>> work;
    for (uint32_t i = 0; i < count; ++i) work.push_back({static_cast<uint32_t*>(draw[i]), sizes[i] / 4});
    std::lock_guard lock(g_mutex);
    g_gpuWork.push_back(work);
    return 0;
}
int32_t SubmitFor(uint64_t workload, uint32_t count, void** draw, uint32_t* sizes, void** constant, uint32_t* constantSizes) {
    if (workload != 77) c.mistake("the workload number got lost");
    return Submit(count, draw, sizes, constant, constantSizes);
}
int32_t SubmitAndFlip(uint32_t count, void** draw, uint32_t* sizes, void** constant, uint32_t* constantSizes, uint32_t,
                      uint32_t index, uint32_t, int64_t argument) {
    uint32_t* const tail = static_cast<uint32_t*>(draw[count - 1]) + sizes[count - 1] / 4 - 64;
    if (tail[0] != 0xC03E1000u) return Code(0x80D11000);
    tail[1] = kRealFlip;
    tail[2] = index;
    memcpy(tail + 3, &argument, 8);
    return Submit(count, draw, sizes, constant, constantSizes);
}
int32_t SubmitAndFlipFor(uint64_t workload, uint32_t count, void** draw, uint32_t* sizes, void** constant,
                         uint32_t* constantSizes, uint32_t handle, uint32_t index, uint32_t mode, int64_t argument) {
    if (workload != 77) c.mistake("the workload number got lost");
    return SubmitAndFlip(count, draw, sizes, constant, constantSizes, handle, index, mode, argument);
}
std::atomic<uint32_t> g_submitDones{0};
int32_t SubmitDone() {
    ++g_submitDones;
    return 0;
}
int32_t FlipAndDone(uint32_t* words, uint32_t bytes, uint32_t handle, uint32_t index, uint32_t mode, int64_t argument) {
    words[0] = 0xC03E1000u;
    void* draw[1] = {words};
    uint32_t sizes[1] = {bytes};
    const int32_t result = SubmitAndFlip(1, draw, sizes, nullptr, nullptr, handle, index, mode, argument);
    return result < 0 ? result : SubmitDone();
}
int32_t MapCompute(uint32_t pipe, uint32_t queue, void*, uint32_t, void*) {
    return pipe < 7 && queue < 8 ? static_cast<int32_t>(pipe * 8 + queue + 1) : Code(0x80D17000);
}

// ---- head tracking

Angles HeadAt(uint64_t us) {
    const float t = static_cast<float>(us) / 1e6f;
    return {10 + 35 * sinf(0.8f * t), 15 * sinf(0.5f * t), 8 * sinf(0.3f * t)};
}

bool g_trackerOn = false, g_cameraOn = false;
int32_t g_trackedHandle = 0;
uint64_t g_lastCameraFrame = 0;

int32_t CameraIsAttached(int32_t) { return c.scenario->cameraAttached ? 1 : 0; }
int32_t CameraOpen(int32_t user, int32_t, int32_t, void*) {
    if (user != 0xFF) c.mistake("the camera is opened as the system user");
    return 0x55;
}
int32_t CameraConfig(int32_t, const uint32_t* config) {
    if (config[0] != 0x68 || config[1] != 4) c.mistake("odd camera configuration");
    return SdkSeenBy("libSceCamera") >= 0x05500000 ? 0 : Code(0x802E000D);
}
int32_t CameraSync(int32_t, void*) { return 0; }
int32_t CameraStart(int32_t, void*) {
    g_cameraOn = true;
    return 0;
}
int32_t CameraFrame(int32_t, uint32_t* frame) {
    if (frame[0] != 0x248 || frame[1] != 0x11) c.mistake("odd camera frame request");
    const uint64_t number = Now() / 16683;
    memcpy(frame + 4, &number, 8);
    return g_cameraOn ? 0 : Code(0x802E0008);
}
int32_t CameraStop(int32_t) {
    g_cameraOn = false;
    return 0;
}
int32_t CameraClose(int32_t) { return 0; }

int32_t TrackerQuery(const uint32_t* query, uint32_t* answer) {
    if (query[0] != 0x40 || query[1] != 0 || answer[0] != 0x40) c.mistake("odd tracker memory query");
    if (SdkSeenBy("libSceVrTracker") < 0x05500000) return Code(0x81260802);
    const uint32_t sizes[6] = {8u << 20, 0x10000, 48u << 20, 0x10000, 16u << 20, 0x10000};
    memcpy(answer + 1, sizes, sizeof(sizes));
    return 0;
}
int32_t TrackerInit(const uint8_t* setup) {
    uint32_t words[32];
    memcpy(words, setup, 0x80);
    uint64_t onion = 0, garlic = 0, work = 0;
    memcpy(&onion, setup + 0x48, 8);
    memcpy(&garlic, setup + 0x58, 8);
    memcpy(&work, setup + 0x68, 8);
    if (words[0] != 0x80 || onion == 0 || garlic == 0 || work == 0 || (onion & 0xFFFF) != 0 || (garlic & 0xFFFF) != 0) {
        c.mistake("odd tracker setup");
        return Code(0x81260803);
    }
    if (words[30] == c.scenario->gameComputePipe && words[31] == c.scenario->gameComputeQueue) {
        c.mistake("the tracker took the game's compute queue");
    }
    if (c.scenario->trackerError != 0) return c.scenario->trackerError;
    g_trackerOn = true;
    return 0;
}
int32_t TrackerTerm() {
    if (g_trackedHandle != 0) c.mistake("tracker stopped with the headset registered");
    g_trackerOn = false;
    return 0;
}
int32_t TrackerRegister(uint32_t type, int32_t handle) {
    if (type != 0 || !c.headsetOpen(handle)) return Code(0x81260807);
    g_trackedHandle = handle;
    return 0;
}
int32_t TrackerUnregister(int32_t handle) {
    if (handle != g_trackedHandle) c.mistake("unregistered a headset that was not registered");
    g_trackedHandle = 0;
    return 0;
}
int32_t TrackerSensors(const uint32_t* param) {
    if (param[0] != 0x20) c.mistake("odd sensor update");
    return 0;
}
int32_t TrackerTime(uint64_t* out) {
    *out = Now() + 5'000'000'000ull;  // the tracker's clock is its own
    return 0;
}
int32_t TrackerSubmit(const uint32_t* param) {
    if (param[0] != 0x288) c.mistake("odd tracker submit");
    uint64_t number = 0;
    memcpy(&number, param + 16 + 4, 8);
    if (number == g_lastCameraFrame) return Code(0x81260811);
    g_lastCameraFrame = number;
    return 0;
}
int32_t TrackerWait(const uint32_t*) {
    c.time->Sleep(1500);
    return 0;
}
int32_t TrackerProcess(const uint32_t*) {
    c.time->Sleep(1000);
    return 0;
}
int32_t TrackerResult(const uint32_t* query, uint8_t* out) {
    if (query[0] != 0x38 || static_cast<int32_t>(query[1]) != g_trackedHandle || !g_trackerOn) return Code(0x81260805);
    const uint64_t now = Now();
    const bool seen = c.scenario->cameraAttached && now >= c.scenario->headSeenFromUs;
    memset(out, 0, 0x5F0);
    const uint64_t timestamp = now + 5'000'000'000ull;
    memcpy(out + 16, &timestamp, 8);
    const uint32_t state[3] = {seen ? 1u : 0u, seen ? 9u : 0u, seen || !c.scenario->cameraAttached ? 9u : 0u};
    memcpy(out + 52, state, sizeof(state));
    const Quat q = FromAngles(HeadAt(now));
    memcpy(out + 0x90, &q, 16);
    return 0;
}

// ---- headset compositor

struct Picture {
    bool world = false;
    uint32_t texture[8] = {};
    float block[4] = {};
    Quat pose;
    uint64_t timestamp = 0;
};
Picture g_latest;
bool g_havePicture = false;
int g_compositorState = 0;  // 1 initialized, 2 has buffers
int32_t g_vrSlots[2] = {-1, -1};
uint64_t g_lastPose = 0;
uint64_t g_lastFrameNumber = 0;

uint64_t OnionSize() { return 0x810; }
uint64_t GarlicSize() { return 0x100000; }
uint64_t BufferAlign() { return 0x100; }

int32_t CompositorInit(const uint8_t* setup, uint32_t type, void* reserved) {
    uint64_t q[7];
    memcpy(q, setup, sizeof(q));
    uint32_t pipe = 0, queue = 0;
    memcpy(&pipe, setup + 32, 4);
    memcpy(&queue, setup + 36, 4);
    if (q[0] == 0 || q[1] == 0 || q[0] == q[1] || q[3] == 0 || q[3] > 0x3F || pipe > 6 || queue > 7 || q[5] != 0 ||
        q[6] != 0 || reserved != nullptr) {
        c.mistake("odd compositor setup");
        return Code(0x81110008);
    }
    if (pipe == c.scenario->gameComputePipe && queue == c.scenario->gameComputeQueue) {
        c.mistake("the compositor took the game's compute queue");
    }
    if (SdkSeenBy("libSceHmd") < 0x04500000) return Code(0x81110010);
    if (c.scenario->compositorInitError != 0 || type != 1) return Code(0x81110011);
    std::lock_guard lock(g_mutex);
    if (g_rate != 13) c.mistake("compositor started before the output was in VR mode");
    g_compositorState = 1;
    return 0;
}
int32_t CompositorBuffers(int32_t handle, int32_t a, int32_t b, void*) {
    std::lock_guard lock(g_mutex);
    if (handle != 1 || g_compositorState != 1) return Code(0x81110012);
    for (const int32_t i : {a, b}) {
        if (i < 0 || i > 15 || g_slots[i].attribute.option != 7) return Code(0x81110013);
    }
    g_vrSlots[0] = a;
    g_vrSlots[1] = b;
    g_compositorState = 2;
    return 0;
}

int SlotOf(const uint32_t* texture) {
    const uint64_t address = (static_cast<uint64_t>(texture[1] & 0x3F) << 32 | texture[0]) << 8;
    for (int i = 0; i < 16; ++i) {
        if (reinterpret_cast<uint64_t>(g_slots[i].address) == address) return i;
    }
    return -1;
}

int32_t CompositorStart(Picture& picture, uint64_t frame) {
    if (g_compositorState != 2) return Code(0x81110014);
    if (c.scenario->compositorStartError != 0) return c.scenario->compositorStartError;
    if (g_havePicture && frame <= g_lastFrameNumber) c.mistake("compositor frame numbers must rise");
    g_lastFrameNumber = frame;
    if (picture.world) {
        if (picture.timestamp < g_lastPose) c.mistake("head poses handed over out of order");
        g_lastPose = picture.timestamp;
        const float length = picture.pose.x * picture.pose.x + picture.pose.y * picture.pose.y +
                             picture.pose.z * picture.pose.z + picture.pose.w * picture.pose.w;
        if (fabsf(length - 1) > 0.01f) c.mistake("head pose is not a rotation");
    }
    const int slot = SlotOf(picture.texture);
    if (slot < 0) {
        c.mistake("the picture is not one of the game's buffers");
        return Code(0x81110015);
    }
    if (g_content[slot] < 0) c.mistake("a half-drawn picture went to the headset");

    // What the player sees of a landmark in the game world, compared with where it was before.
    PictureRecord seen;
    seen.atUs = Now();
    seen.world = picture.world;
    seen.frame = g_content[slot];
    if (picture.world) {
        const Angles hung = gvr::ToAngles(picture.pose);
        seen.yaw = hung.yaw;
        seen.pitch = hung.pitch;
        seen.tangentX = 0.5f / picture.block[0];
        seen.tangentY = 0.5f / picture.block[1];
        const FrameTruth& truth = g_frames[static_cast<uint32_t>(std::max<int64_t>(seen.frame, 0))];
        seen.playing = truth.playing;
        const Quat toPlayer = gvr::Multiply(picture.pose, gvr::Inverse(FromAngles(truth.camera)));
        const Quat landmark = gvr::Multiply(gvr::Multiply(toPlayer, Quat{0, 0, -1, 0}), gvr::Inverse(toPlayer));
        seen.landmarkYaw = atan2f(-landmark.x, -landmark.z) * 57.29578f;
        seen.landmarkPitch = asinf(gvr::Clamp(landmark.y, -1, 1)) * 57.29578f;
        const Angles head = HeadAt(Now());
        seen.offCentre = std::max(fabsf(gvr::Wrap(hung.yaw - head.yaw)), fabsf(hung.pitch - head.pitch));
    }
    c.record->pictures.push_back(seen);
    g_latest = picture;
    g_havePicture = true;
    g_compositorRuns = true;
    return 0;
}

int32_t CompositorStartFlat(const uint8_t* param, uint64_t frame, void*) {
    uint64_t q[10];
    memcpy(q, param, sizeof(q));
    if (q[0] == 0 || q[1] == 0 || q[4] == 0 || q[6] != 0 || q[7] != 0 || q[8] != 0 || q[9] != 0) c.mistake("odd 2D picture");
    std::lock_guard lock(g_mutex);
    Picture picture;
    memcpy(picture.texture, reinterpret_cast<const void*>(q[0]), 32);
    return CompositorStart(picture, frame);
}
int32_t CompositorStartStereo(const uint8_t* param, const uint8_t* pose, uint64_t frame, void*) {
    uint64_t q[16];
    memcpy(q, param, sizeof(q));
    const auto time = static_cast<uint32_t>(q[8]);
    if (q[0] == 0 || q[1] == 0 || q[2] == 0 || q[7] == 0 || (q[7] & 7) != 0 || time < 2000 || time > 6999 || q[10] > 1 ||
        (q[11] & ~0xF000000Full) != 0 || q[12] != 0 || q[13] != 0 || q[14] != 0 || q[15] != 0) {
        c.mistake("odd 3D picture");
        return Code(0x81110008);
    }
    std::lock_guard lock(g_mutex);
    Picture picture;
    picture.world = true;
    memcpy(picture.texture, reinterpret_cast<const void*>(q[0]), 32);
    memcpy(picture.block, param + 24, 16);
    memcpy(&picture.pose, pose + 12, 16);
    memcpy(&picture.timestamp, pose + 32, 8);
    if (memcmp(param + 24, param + 40, 16) != 0) c.mistake("the eyes got different views of one picture");
    return CompositorStart(picture, frame);
}
int32_t CompositorStop() {
    std::lock_guard lock(g_mutex);
    g_compositorRuns = false;
    g_havePicture = false;
    return 0;
}
int32_t CompositorUnset() {
    if (g_compositorRuns) c.mistake("display buffers taken from a running compositor");
    g_compositorState = 1;
    return 0;
}
int32_t CompositorFinalize() {
    g_compositorState = 0;
    return 0;
}

void CompositorThread() {
    for (uint64_t pass = 0;; ++pass) {
        c.time->Sleep(8341);
        std::lock_guard lock(g_mutex);
        if (!g_compositorRuns || g_compositorState != 2) continue;
        ++c.record->headsetPasses;
        const int slot = SlotOf(g_latest.texture);
        if (slot >= 0 && g_content[slot] < 0) ++c.record->tornPasses;
        if (g_flipQueue.size() < 4) (void)QueueFlip(g_vrSlots[pass % 2], static_cast<int64_t>(0x7000000 + pass), true, false);
    }
}

// ---- the game's scripts

struct NativeCall {
    uint64_t* result;
    uint32_t count, pad;
    uint64_t* arguments;
};
struct NativeBlock {
    NativeBlock* next;
    void* functions[7];
    uint64_t count;
    uint64_t hashes[7];
};

struct World {
    uint32_t frame = 0;
    Angles camera{40, 0, 0};
    float fov = 50;
    float ped = 30;
    Angles vehicle{-60, 8, 3};
    int pedView = 1, vehicleView = 1;
    bool asked = false;
    float relativeHeading = 0, relativePitch = 0;
    uint8_t stickX = 128, stickY = 128;
    std::vector<Rect> rects;
};
World w;

bool Inside(const std::pair<uint64_t, uint64_t>& span) { return Now() >= span.first && Now() < span.second; }
bool Paused() { return Inside(c.scenario->paused); }
bool InCutscene() { return Inside(c.scenario->cutscene); }
bool InVehicle() { return Inside(c.scenario->inVehicle); }

float FloatAt(const NativeCall* call, int i) {
    float value;
    memcpy(&value, &call->arguments[i], 4);
    return value;
}
void Return(NativeCall* call, int32_t value) { memcpy(call->result, &value, 4); }
void ReturnFloat(NativeCall* call, float value) { memcpy(call->result, &value, 4); }
void ReturnAngles(NativeCall* call, const Angles& a) {
    const float raw[6] = {a.pitch, 0, a.roll, 0, a.yaw, 0};
    memcpy(call->result, raw, sizeof(raw));
}

using Handler = void (*)(NativeCall*);
const std::vector<std::pair<uint64_t, Handler>>& Natives() {
    static const std::vector<std::pair<uint64_t, Handler>> natives = {
        {0xFC8202EFC642E6F2, [](NativeCall* n) { Return(n, static_cast<int32_t>(w.frame)); }},
        {0xD80958FC74E988A6, [](NativeCall* n) { Return(n, 5); }},
        {0x997ABD671D25CA0B, [](NativeCall* n) { Return(n, InVehicle()); }},
        {0x9A9112A0FE9A4713, [](NativeCall* n) { Return(n, 9); }},
        {0xE83D4F9BA2A38914, [](NativeCall* n) { ReturnFloat(n, w.ped < 0 ? w.ped + 360 : w.ped); }},
        {0xAFBD61CC738D9EB9, [](NativeCall* n) { ReturnAngles(n, w.vehicle); }},
        {0xB0034A223497FFCB, [](NativeCall* n) { Return(n, Paused()); }},
        {0xD3C2E180A40F031E, [](NativeCall* n) { Return(n, InCutscene()); }},
        {0xD9D2CFFF49FAB35F, [](NativeCall* n) { Return(n, 0); }},
        {0x39B5D1B10383F0C8, [](NativeCall* n) { Return(n, !InCutscene() && !InVehicle()); }},
        {0x5B4E4C817FCC2DFB,
         [](NativeCall* n) {
             if (n->count != 1 || static_cast<int32_t>(n->arguments[0]) != 2) c.mistake("wrong rotation order");
             ReturnAngles(n, w.camera);
         }},
        {0x80EC114669DAEFF4, [](NativeCall* n) { ReturnFloat(n, w.fov); }},
        {0xB4EC2312F4E5B1F1,
         [](NativeCall* n) {
             w.relativeHeading = FloatAt(n, 0);
             w.asked = true;
         }},
        {0x6D0858B8EDFD2B7D, [](NativeCall* n) { w.relativePitch = FloatAt(n, 0); }},
        {0x8D4D46230B2C353A, [](NativeCall* n) { Return(n, w.pedView); }},
        {0x5A4F9EDF1673F704, [](NativeCall* n) { w.pedView = static_cast<int32_t>(n->arguments[0]); }},
        {0xA4FF579AC0E3AAAE, [](NativeCall* n) { Return(n, w.vehicleView); }},
        {0xAC253D7842768F48, [](NativeCall* n) { w.vehicleView = static_cast<int32_t>(n->arguments[0]); }},
        {0x3A618A217E5154F0,
         [](NativeCall* n) {
             if (n->count != 8) c.mistake("wrong number of rectangle arguments");
             w.rects.push_back({FloatAt(n, 0), FloatAt(n, 1), FloatAt(n, 2), FloatAt(n, 3),
                                static_cast<int32_t>(n->arguments[4]), static_cast<int32_t>(n->arguments[5]),
                                static_cast<int32_t>(n->arguments[6])});
         }},
    };
    return natives;
}

constexpr uint64_t kOnlineHash = 0xF25D331DC2627BBC;
constexpr uint64_t kOnlineCode = 0xD8F480;
int32_t OnlineBody() { return 0; }
std::atomic<bool> g_scriptsReady{false};

void FillNativeTable() {
    auto** const table = reinterpret_cast<NativeBlock**>(kNativeTable);
    static std::deque<NativeBlock> blocks;
    const auto add = [&](uint64_t hash, uint64_t code) {
        NativeBlock*& head = table[hash & 0xFF];
        if (head == nullptr || head->count == 7) {
            blocks.push_back(NativeBlock{head, {}, 0, {}});
            Know(&blocks.back(), sizeof(NativeBlock), 3);
            head = &blocks.back();
        }
        head->functions[head->count] = reinterpret_cast<void*>(code);
        head->hashes[head->count++] = hash;
    };
    std::lock_guard lock(g_mutex);
    uint64_t random = 12345;
    for (int i = 0; i < 5000; ++i) {
        random = random * 6364136223846793005ull + 1442695040888963407ull;
        add(random, 0xC00000);
        if (i % 250 != 0 || static_cast<size_t>(i / 250) >= Natives().size()) continue;
        const auto& [hash, handler] = Natives()[static_cast<size_t>(i / 250)];
        const uint64_t code = 0xD00000 + static_cast<uint64_t>(i / 250) * 0x40;
        const uint8_t jump[] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};  // mov rax, handler; jmp rax
        memcpy(reinterpret_cast<void*>(code), jump, sizeof(jump));
        memcpy(reinterpret_cast<void*>(code + 2), &handler, 8);
        add(hash, code);
    }
    // push rbx; mov rbx, rdi; call body; mov rcx, [rbx]; mov [rcx], eax; pop rbx; ret
    uint8_t online[] = {0x53, 0x48, 0x89, 0xFB, 0xE8, 0, 0, 0, 0, 0x48, 0x8B, 0x0B, 0x89, 0x01, 0x5B, 0xC3};
    const int32_t distance = 0x40 - 9;
    memcpy(online + 5, &distance, 4);
    memcpy(reinterpret_cast<void*>(kOnlineCode), online, sizeof(online));
    uint8_t body[] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    int32_t (*const target)() = OnlineBody;
    memcpy(body + 2, &target, 8);
    memcpy(reinterpret_cast<void*>(kOnlineCode + 0x40), body, sizeof(body));
    add(kOnlineHash, kOnlineCode);
    g_scriptsReady = true;
}

void RunScripts() {
    if (!g_scriptsReady || Paused()) return;
    for (int i = 0; i < 3; ++i) {
        uint64_t slots[8] = {};
        alignas(16) uint8_t raw[0x80] = {};
        auto* const call = reinterpret_cast<NativeCall*>(raw);
        call->result = call->arguments = slots;
        slots[0] = 1234;
        reinterpret_cast<Handler>(kOnlineCode)(call);
        if (static_cast<uint32_t>(slots[0]) != 0) c.mistake("the hooked script function changed its answer");
    }
}

void MoveCamera() {
    const float x = (static_cast<float>(w.stickX) - 128) / 127, y = (static_cast<float>(w.stickY) - 128) / 127;
    if (InCutscene()) {
        w.camera = {gvr::Wrap(w.camera.yaw + 1.5f), 12, 0};
        w.fov = 35;
    } else if (!Paused()) {
        w.fov = 50;
        static Angles inside;
        if (InVehicle()) {
            w.vehicle.yaw = gvr::Wrap(w.vehicle.yaw + 0.4f);
            if (w.asked && c.scenario->cameraObeys) inside = {w.relativeHeading, w.relativePitch, 0};
            inside.yaw -= x * 5;
            inside.pitch = gvr::Clamp(inside.pitch - y * 4, -70, 70);
            w.camera = gvr::ToAngles(gvr::Multiply(FromAngles(w.vehicle), FromAngles(inside)));
        } else {
            if (w.asked && c.scenario->cameraObeys) w.camera = {gvr::Wrap(w.ped + w.relativeHeading), w.relativePitch, 0};
            w.camera = {gvr::Wrap(w.camera.yaw - x * 5),
                        gvr::Clamp(w.camera.pitch + (c.scenario->invertedLook ? y : -y) * 4, -80, 80), 0};
            w.ped = gvr::Wrap(w.ped + gvr::Wrap(w.camera.yaw - w.ped) * 0.2f);
        }
    }
    w.asked = false;
}

// ---- the game's main loop

struct PadData {
    uint32_t buttons;
    uint8_t leftX, leftY, rightX, rightY, l2, r2;
    uint8_t rest[66];
    uint8_t connected;
    uint8_t tail[43];
};
static_assert(sizeof(PadData) == 120);

int32_t PadReadState(int32_t, PadData* data) {
    memset(data, 0, sizeof(*data));
    data->leftX = data->leftY = data->rightX = data->rightY = 128;
    data->connected = 1;
    for (const auto& [span, change] : c.scenario->pad) {
        if (!Inside(span)) continue;
        data->buttons |= change.buttons;
        data->rightX = change.rightX;
    }
    return 0;
}
int32_t PadRead(int32_t handle, PadData* data, int32_t) { return PadReadState(handle, data) == 0 ? 1 : 0; }

void GameThread() {
    const Scenario& s = *c.scenario;
    c.time->Sleep(500'000);

    // Memory first, as games do.
    int64_t physical = 0;
    const size_t want = static_cast<size_t>(s.gameMegabytes) << 20;
    int32_t result = Import<decltype(&AllocateDirect)>("sceKernelAllocateDirectMemory")(
        0, static_cast<int64_t>(DirectSize()), want, 0x200000, 0, &physical);
    if (result < 0) {
        c.mistake("GTA V did not get its memory and would have crashed");
        return;
    }

    const int32_t handle = Import<decltype(&VideoOpen)>("sceVideoOutOpen")(0xFF, 0, 0, nullptr);
    uint64_t queue = 0;
    (void)CreateQueue(&queue, "flips");
    int userData = 0;
    (void)Import<decltype(&VideoAddFlipEvent)>("sceVideoOutAddFlipEvent")(queue, handle, &userData);
    (void)Import<decltype(&VideoSetFlipRate)>("sceVideoOutSetFlipRate")(handle, 1);
    (void)Import<decltype(&MapCompute)>("sceGnmMapComputeQueue")(s.gameComputePipe, s.gameComputeQueue, nullptr, 0, nullptr);

    const uint32_t buffers = s.gameBuffers;
    const size_t each = 0xA00000;
    void* const wanted = reinterpret_cast<void*>(0x50000000);  // below 2^46, as on a PS4
    void* const memory = mmap(wanted, buffers * each, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (memory != wanted) c.mistake("the pretend display buffers do not fit into this process");
    {
        std::lock_guard lock(g_mutex);
        Know(memory, buffers * each, s.pictureReadable ? 0x33 : 0x30);
    }
    void* addresses[8];
    for (uint32_t i = 0; i < buffers; ++i) addresses[i] = static_cast<uint8_t*>(memory) + i * each;
    const Attribute attribute = {s.gameFormat, s.gameTiled ? 0 : 1, 0, 1920, 1080, 1920, 0, 0, 0};
    result = Import<decltype(&VideoRegister)>("sceVideoOutRegisterBuffers")(handle, 0, addresses,
                                                                            static_cast<int32_t>(buffers), &attribute);
    if (result < 0) c.mistake("the game could not register its buffers");

    if (s.scriptTable) {
        Spawn([] {
            const uint64_t from = c.scenario->scriptsFromUs;
            if (Now() < from) c.time->Sleep(from - Now());
            FillNativeTable();
        });
    }

    constexpr uint32_t kPackets = 8 + 64;
    static uint32_t commands[4][kPackets];
    FrameTruth previous;
    bool havePrevious = false;
    int64_t inFlight = 0;
    for (w.frame = 1;; ++w.frame) {
        // Main thread: controller, scripts, camera.
        PadData pad;
        if (Import<decltype(&PadReadState)>("scePadReadState")(0, &pad) == 0) {
            w.stickX = pad.rightX;
            w.stickY = pad.rightY;
            if ((pad.buttons & 0x100000) != 0) ++c.record->touchPadSeenByGame;
            if (Paused()) c.record->pausedStick = pad.rightX;
        }
        w.rects.clear();
        RunScripts();
        MoveCamera();
        FrameTruth truth;
        truth.camera = w.camera;
        truth.fov = w.fov;
        truth.playing = !Paused() && !InCutscene();
        truth.rects = w.rects;
        c.time->Sleep(6000);
        static bool wasBusy = false;
        if (!wasBusy && Now() >= s.gameBusyFromUs) {
            wasBusy = true;
            c.time->Sleep(s.gameBusyForUs);
        }

        // The render thread is one frame behind.
        if (havePrevious) {
            const uint32_t frame = w.frame - 1;
            const uint32_t buffer = frame % buffers;
            {
                std::lock_guard lock(g_mutex);
                g_frames[frame] = previous;
            }
            // Never more than buffers - 1 flips ahead.
            uint64_t waitStart = Now();
            for (;;) {
                Status status;
                if (s.gameCountsEvents) {
                    if (inFlight < static_cast<int64_t>(buffers) - 1) break;
                } else {
                    (void)Import<decltype(&VideoGetFlipStatus)>("sceVideoOutGetFlipStatus")(handle, &status);
                    if (status.argument + static_cast<int64_t>(buffers) - 1 >= static_cast<int64_t>(frame) || frame < buffers) break;
                }
                Event event;
                int32_t count = 0;
                // No time limit: a lost event would freeze the game for good.
                const int32_t waited = Import<decltype(&WaitQueue)>("sceKernelWaitEqueue")(queue, &event, 1, &count, nullptr);
                if (waited == 0 && (event.filter != -13 || event.ident != 6 || event.userData != &userData)) {
                    c.mistake("the game got an event it does not know");
                }
                inFlight = std::max<int64_t>(inFlight - (event.data >> 12 & 15), 0);
                ++c.record->flipEventsSeen;
                if (Now() - waitStart > 5'000'000) {
                    c.mistake("the game waited over 5 seconds for a flip");
                    waitStart = Now();
                }
            }

            uint32_t* const words = commands[frame % 4];
            memset(words, 0, sizeof(commands[0]));
            words[0] = 0xC0021000u;
            words[1] = kWaitLabel;
            words[2] = buffer;
            words[4] = 0xC0021000u;
            words[5] = kDraw;
            words[6] = frame;
            words[7] = buffer;
            words[8] = 0xC03E1000u;
            words[9] = s.flipPacket;
            static uint32_t interruptLabel[2];
            const auto label = reinterpret_cast<uint64_t>(interruptLabel);
            words[10] = static_cast<uint32_t>(label);
            words[11] = static_cast<uint32_t>(label >> 32);
            words[12] = frame;
            words[13] = 0x2F;
            words[14] = 0x3B;
            void* draw[1] = {words};
            uint32_t sizes[1] = {kPackets * 4};
            const auto h = static_cast<uint32_t>(handle);
            switch (s.flipStyle) {
                case FlipStyle::SubmitAndFlip:
                    result = Import<decltype(&SubmitAndFlip)>("sceGnmSubmitAndFlipCommandBuffers")(
                        1, draw, sizes, nullptr, nullptr, h, buffer, 1, frame);
                    break;
                case FlipStyle::ForWorkload:
                    result = Import<decltype(&SubmitAndFlipFor)>("sceGnmSubmitAndFlipCommandBuffersForWorkload")(
                        77, 1, draw, sizes, nullptr, nullptr, h, buffer, 1, frame);
                    break;
                case FlipStyle::FlipAndDone: {
                    sizes[0] = 8 * 4;
                    (void)Submit(1, draw, sizes, nullptr, nullptr);
                    result = Import<decltype(&FlipAndDone)>("sceGnmRequestFlipAndSubmitDone")(words + 8, 64 * 4, h, buffer,
                                                                                               1, frame);
                    break;
                }
                case FlipStyle::Cpu: {
                    sizes[0] = 8 * 4;
                    (void)Submit(1, draw, sizes, nullptr, nullptr);
                    for (;;) {  // waits for its own drawing, as it must before a CPU flip
                        {
                            std::lock_guard lock(g_mutex);
                            if (g_content[buffer] == static_cast<int64_t>(frame)) break;
                        }
                        c.time->Sleep(500);
                    }
                    result = Import<decltype(&VideoSubmitFlip)>("sceVideoOutSubmitFlip")(handle, static_cast<int32_t>(buffer),
                                                                                         1, frame);
                    break;
                }
            }
            if (result < 0) c.mistake("the game's flip was refused");
            ++inFlight;
            (void)SubmitDone();
            c.record->gameFrames = frame;
        }
        previous = truth;
        havePrevious = true;
        c.time->Sleep(4000);
    }
}

template <class Fn>
void* Ptr(Fn* function) {
    return reinterpret_cast<void*>(function);
}

}  // namespace

const std::map<std::string, std::map<std::string, void*>>& GameLibraries() {
    static const std::map<std::string, std::map<std::string, void*>> libraries = {
        {"libSceVideoOut",
         {{"sceVideoOutOpen", Ptr(VideoOpen)},
          {"sceVideoOutClose", Ptr(VideoClose)},
          {"sceVideoOutRegisterBuffers", Ptr(VideoRegister)},
          {"sceVideoOutUnregisterBuffers", Ptr(VideoUnregister)},
          {"sceVideoOutAddFlipEvent", Ptr(VideoAddFlipEvent)},
          {"sceVideoOutDeleteFlipEvent", Ptr(VideoDeleteFlipEvent)},
          {"sceVideoOutSetFlipRate", Ptr(VideoSetFlipRate)},
          {"sceVideoOutSubmitFlip", Ptr(VideoSubmitFlip)},
          {"sceVideoOutGetFlipStatus", Ptr(VideoGetFlipStatus)},
          {"sceVideoOutIsFlipPending", Ptr(VideoIsFlipPending)},
          {"sceVideoOutWaitVblank", Ptr(VideoWaitVblank)},
          {"sceVideoOutGetBufferLabelAddress", Ptr(VideoGetLabels)},
          {"sceVideoOutGetResolutionStatus", Ptr(VideoGetResolution)},
          {"sceVideoOutConfigureOutputMode_", Ptr(VideoConfigureMode)}}},
        {"libSceGnmDriver",
         {{"sceGnmSubmitAndFlipCommandBuffers", Ptr(SubmitAndFlip)},
          {"sceGnmSubmitAndFlipCommandBuffersForWorkload", Ptr(SubmitAndFlipFor)},
          {"sceGnmRequestFlipAndSubmitDone", Ptr(FlipAndDone)},
          {"sceGnmSubmitCommandBuffers", Ptr(Submit)},
          {"sceGnmSubmitCommandBuffersForWorkload", Ptr(SubmitFor)},
          {"sceGnmSubmitDone", Ptr(SubmitDone)},
          {"sceGnmMapComputeQueue", Ptr(MapCompute)}}},
        {"libScePad", {{"scePadReadState", Ptr(PadReadState)}, {"scePadRead", Ptr(PadRead)}}},
        {"libSceHmd",
         {{"sceHmdReprojectionQueryOnionBuffSize", Ptr(OnionSize)},
          {"sceHmdReprojectionQueryOnionBuffAlign", Ptr(BufferAlign)},
          {"sceHmdReprojectionQueryGarlicBuffSize", Ptr(GarlicSize)},
          {"sceHmdReprojectionQueryGarlicBuffAlign", Ptr(BufferAlign)},
          {"sceHmdReprojectionInitialize", Ptr(CompositorInit)},
          {"sceHmdReprojectionSetDisplayBuffers", Ptr(CompositorBuffers)},
          {"sceHmdReprojectionStart2dVr", Ptr(CompositorStartFlat)},
          {"sceHmdReprojectionStart", Ptr(CompositorStartStereo)},
          {"sceHmdReprojectionStop", Ptr(CompositorStop)},
          {"sceHmdReprojectionUnsetDisplayBuffers", Ptr(CompositorUnset)},
          {"sceHmdReprojectionFinalize", Ptr(CompositorFinalize)}}},
        {"libSceCamera",
         {{"sceCameraIsAttached", Ptr(CameraIsAttached)},
          {"sceCameraOpen", Ptr(CameraOpen)},
          {"sceCameraSetConfig", Ptr(CameraConfig)},
          {"sceCameraSetVideoSync", Ptr(CameraSync)},
          {"sceCameraStart", Ptr(CameraStart)},
          {"sceCameraGetFrameData", Ptr(CameraFrame)},
          {"sceCameraStop", Ptr(CameraStop)},
          {"sceCameraClose", Ptr(CameraClose)}}},
        {"libSceVrTracker",
         {{"sceVrTrackerQueryMemory", Ptr(TrackerQuery)},
          {"sceVrTrackerInit", Ptr(TrackerInit)},
          {"sceVrTrackerTerm", Ptr(TrackerTerm)},
          {"sceVrTrackerRegisterDevice", Ptr(TrackerRegister)},
          {"sceVrTrackerUnregisterDevice", Ptr(TrackerUnregister)},
          {"sceVrTrackerUpdateMotionSensorData", Ptr(TrackerSensors)},
          {"sceVrTrackerGetResult", Ptr(TrackerResult)},
          {"sceVrTrackerGetTime", Ptr(TrackerTime)},
          {"sceVrTrackerGpuSubmit", Ptr(TrackerSubmit)},
          {"sceVrTrackerGpuWait", Ptr(TrackerWait)},
          {"sceVrTrackerCpuProcess", Ptr(TrackerProcess)}}},
    };
    return libraries;
}

uint64_t FakeTsc() { return c.time->Now() * 1600; }
void* FakeSelf() {
    static thread_local int self;
    return &self;
}
int32_t FakeSync(int32_t) { return 0; }
void (*g_handlers[32])(int32_t, void*);
int32_t InstallHandler(int32_t signal, void (*handler)(int32_t, void*)) {
    if (g_handlers[signal] != nullptr) return Code(0x80020023);
    g_handlers[signal] = handler;
    return 0;
}
int32_t RemoveHandler(int32_t signal) {
    g_handlers[signal] = nullptr;
    return 0;
}

const std::map<std::string, void*>& GameKernelFunctions() {
    static const std::map<std::string, void*> functions = {
        {"sceKernelGetModuleList", Ptr(GetModuleList)},
        {"sceKernelGetModuleInfo", Ptr(GetModuleInfo)},
        {"sceKernelMprotect", Ptr(Protect)},
        {"sceKernelQueryMemoryProtection", Ptr(QueryProtection)},
        {"sceKernelAllocateDirectMemory", Ptr(AllocateDirect)},
        {"sceKernelAllocateMainDirectMemory", Ptr(AllocateMainDirect)},
        {"sceKernelMapDirectMemory", Ptr(MapDirect)},
        {"sceKernelReleaseDirectMemory", Ptr(ReleaseDirect)},
        {"sceKernelGetDirectMemorySize", Ptr(DirectSize)},
        {"sceKernelAvailableDirectMemorySize", Ptr(AvailableDirect)},
        {"sceKernelMmap", Ptr(Map)},
        {"sceKernelMunmap", Ptr(Unmap)},
        {"sceKernelAddUserEventEdge", Ptr(AddUserEvent)},
        {"sceKernelDeleteUserEvent", Ptr(DeleteUserEvent)},
        {"sceKernelTriggerUserEvent", Ptr(TriggerUserEvent)},
        {"sceKernelWaitEqueue", Ptr(WaitQueue)},
        {"sceKernelReadTsc", Ptr(FakeTsc)},
        {"scePthreadSelf", Ptr(FakeSelf)},
        {"sceKernelFsync", Ptr(FakeSync)},
        {"sceKernelInstallExceptionHandler", Ptr(InstallHandler)},
        {"sceKernelRemoveExceptionHandler", Ptr(RemoveHandler)},
    };
    return functions;
}

void PrepareGame(const GameContext& context) {
    c = context;
    for (int64_t& content : g_content) content = 0;
    if (!c.scenario->gameRuns) return;
    Know(g_labels, sizeof(g_labels), c.scenario->labelsWritable ? 0x33 : 0x30);

    const auto map = [](uint64_t at, uint64_t size) {
        void* const got = mmap(reinterpret_cast<void*>(at), size, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
        if (got != reinterpret_cast<void*>(at)) c.mistake("the pretend game does not fit into this process");
        return got;
    };
    (void)map(kProgram, kCodeSize + kImportsSize + kDataSize);
    *reinterpret_cast<uint8_t*>(0xC00000) = 0xC3;  // ret

    // The import table, somewhere in a read-only page, among other values.
    auto** const table = reinterpret_cast<void**>(kImports + 0x100);
    size_t index = 0;
    uint64_t detour = 0xE00000;
    const auto import = [&](const char* library, const char* name) {
        void* address = std::string(library) == "libkernel" ? GameKernelFunctions().at(name)
                                                            : GameLibraries().at(library).at(name);
        if (c.scenario->notImported.count(name) != 0) {  // reached in a way the plugin cannot see
            // Calls the function from inside the game's code: pop r11; mov [slot], r11; mov rax, address; call rax;
            // jmp [slot]. The arguments on the stack stay where they were.
            uint8_t code[32] = {0x41, 0x5B, 0x4C, 0x89, 0x1D, 23, 0, 0, 0, 0x48, 0xB8, 0, 0, 0,
                                0,    0,    0,    0,    0,    0xFF, 0xD0, 0xFF, 0x25, 5, 0, 0, 0};
            memcpy(code + 11, &address, 8);
            memcpy(reinterpret_cast<void*>(detour), code, sizeof(code));
            address = reinterpret_cast<void*>(detour);
            detour += 48;
        }
        table[index] = address;
        g_importIndex[name] = index;
        index += 3;
    };
    for (const char* name : {"sceVideoOutOpen", "sceVideoOutRegisterBuffers", "sceVideoOutAddFlipEvent",
                             "sceVideoOutSetFlipRate", "sceVideoOutSubmitFlip", "sceVideoOutGetFlipStatus"}) {
        import("libSceVideoOut", name);
    }
    for (const char* name : {"sceGnmSubmitAndFlipCommandBuffers", "sceGnmSubmitAndFlipCommandBuffersForWorkload",
                             "sceGnmRequestFlipAndSubmitDone", "sceGnmMapComputeQueue"}) {
        import("libSceGnmDriver", name);
    }
    import("libScePad", "scePadReadState");
    import("libkernel", "sceKernelWaitEqueue");
    import("libkernel", "sceKernelAllocateDirectMemory");
    (void)mprotect(reinterpret_cast<void*>(kImports), kImportsSize, PROT_READ);

    g_modules.push_back({0, "eboot.bin",
                         {{reinterpret_cast<void*>(kProgram), {static_cast<uint32_t>(kCodeSize), 5}},
                          {reinterpret_cast<void*>(kImports), {static_cast<uint32_t>(kImportsSize), 1}},
                          {reinterpret_cast<void*>(kData), {static_cast<uint32_t>(kDataSize), 3}}}});
    Know(reinterpret_cast<void*>(kProgram), kCodeSize, 5);
    Know(reinterpret_cast<void*>(kImports), kImportsSize, 1);
    Know(reinterpret_cast<void*>(kData), kDataSize, 3);
}

// Called by the console when a library is loaded, and for the game's own ones at the start.
void AddLibraryModule(int32_t handle, const std::string& name) {
    for (const FakeModule& module : g_modules) {
        if (module.handle == handle) return;
    }
    static size_t used = 0;
    uint8_t* const data = g_libraryData[used++ % 16];
    void** const slot = reinterpret_cast<void**>(data + 0x40);
    *slot = Ptr(FakeSdkVersion);
    g_sdkSlot[name] = slot;
    int32_t version = 0;
    (void)FakeSdkVersion(&version);  // the library's own start code
    g_sdkAtLoad[name] = static_cast<uint32_t>(version);
    g_modules.push_back({handle, name + ".sprx", {{data, {0, 5}}, {data, {0x4000, 3}}}});
}

void StartGame() {
    if (!c.scenario->gameRuns) return;
    if (c.scenario->crashAtUs != kNever) {
        Spawn([] {
            c.time->Sleep(c.scenario->crashAtUs - Now());
            uint8_t context[0x500] = {};
            const uint64_t address = 0x1234, code = 0xD8F489, value = 0xD00010;
            uint64_t stack[300] = {};
            stack[2] = value;
            {
                std::lock_guard lock(g_mutex);
                Know(stack, sizeof(stack), 3);
            }
            const uint64_t top = reinterpret_cast<uint64_t>(stack);
            memcpy(context + 0xC8, &address, 8);
            memcpy(context + 0xE0, &code, 8);
            memcpy(context + 0xF8, &top, 8);
            if (g_handlers[11] == nullptr) c.mistake("no crash handler");
            else g_handlers[11](11, context);
            if (g_handlers[11] != nullptr) c.mistake("the crash handler stayed, so the game would never end");
        });
    }
    Spawn(VideoThread);
    Spawn(GpuThread);
    Spawn(CompositorThread);
    Spawn(GameThread);
}

void FinishGame() {
    c.record->submitDones = g_submitDones;
    c.record->pedView = w.pedView;
    c.record->compositorRunning = g_compositorRuns;
    c.record->outputRate = g_rate;
}
