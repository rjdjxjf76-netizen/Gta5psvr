#include "game_video.hpp"

#include <orbis/libkernel.h>
#include <stdio.h>
#include <string.h>

#include "config.hpp"
#include "io.hpp"
#include "kernel.hpp"
#include "system_libs.hpp"

namespace gvr::orbis {

namespace {

constexpr int32_t Code(uint32_t value) { return static_cast<int32_t>(value); }

// libSceVideoOut and kernel event constants: shadPS4 video_out.h, equeue.h
constexpr int32_t kFlipQueueFull = Code(0x80290012u);
constexpr int32_t kSubmitFlipQueueFull = Code(0x80D11081u);
constexpr int16_t kFilterUser = -11;
constexpr int16_t kFilterVideoOut = -13;
constexpr uint64_t kVideoOutFlipIdent = 6;
constexpr int32_t kOurFlipEvent = 0x67767234;  // our stand-in for a flip event, unlikely to be the game's own number

constexpr int kSlots = 16;
constexpr int kPipes = 7, kQueues = 8;
constexpr uint64_t kGpuTimeoutUs = 2'000'000;

struct Listener {
    uint64_t queue = 0;
    void* userData = nullptr;
    bool used = false;
    uint32_t unseen = 0;  // flips since the game last got an event
};

Lock g_lock;
VideoState g_state;
GameBuffer g_buffers[kSlots];
int32_t g_flipRate = 0;
Listener g_listeners[4];
bool g_computeUsed[kPipes][kQueues];

bool g_taken = false;     // the game's flips go to g_flips
bool g_draining = false;  // the last real flips are still on their way to the TV
bool g_translate = false; // our events have to be turned into flip events
FlipQueue g_flips;
uint64_t g_submitted = 0;
uint32_t g_scriptTick = 0;
uint64_t g_clearLabel = 0;
volatile uint64_t* g_label = nullptr;  // the GPU writes the number of the last finished frame here
uint32_t* g_ownPackets = nullptr;      // kOwnPackets command buffers for frames without a placeholder
constexpr uint32_t kOwnPackets = 14;   // one more behind them releases the buffer left on the TV
bool g_sawNoPlaceholder = false;

// After the flips went back to the TV, the game must not see older numbers than before.
bool g_catchingUp = false;
bool g_realFlipSent = false;
int64_t g_realFlipArgument = 0;

int32_t (*r_open)(int32_t user, int32_t bus, int32_t index, const void* param) = nullptr;
int32_t (*r_close)(int32_t handle) = nullptr;
int32_t (*r_register)(int32_t handle, int32_t first, void* const* addresses, int32_t count,
                      const gpu::BufferAttribute* attribute) = nullptr;
int32_t (*r_unregister)(int32_t handle, int32_t group) = nullptr;
int32_t (*r_addFlipEvent)(uint64_t queue, int32_t handle, void* userData) = nullptr;
int32_t (*r_deleteFlipEvent)(uint64_t queue, int32_t handle) = nullptr;
int32_t (*r_setFlipRate)(int32_t handle, int32_t rate) = nullptr;
int32_t (*r_submitFlip)(int32_t handle, int32_t index, int32_t mode, int64_t argument) = nullptr;
int32_t (*r_getFlipStatus)(int32_t handle, FlipStatus* status) = nullptr;
int32_t (*r_isFlipPending)(int32_t handle) = nullptr;
int32_t (*r_waitVblank)(int32_t handle) = nullptr;
int32_t (*r_submitAndFlip)(uint32_t count, void** draw, uint32_t* drawSizes, void** constant, uint32_t* constantSizes,
                           uint32_t handle, uint32_t index, uint32_t mode, int64_t argument) = nullptr;
int32_t (*r_submitAndFlipFor)(uint64_t workload, uint32_t count, void** draw, uint32_t* drawSizes, void** constant,
                              uint32_t* constantSizes, uint32_t handle, uint32_t index, uint32_t mode,
                              int64_t argument) = nullptr;
int32_t (*r_flipAndDone)(uint32_t* words, uint32_t bytes, uint32_t handle, uint32_t index, uint32_t mode,
                         int64_t argument) = nullptr;
int32_t (*r_flipAndDoneFor)(uint64_t workload, uint32_t* words, uint32_t bytes, uint32_t handle, uint32_t index,
                            uint32_t mode, int64_t argument) = nullptr;
int32_t (*r_mapCompute)(uint32_t pipe, uint32_t queue, void* ring, uint32_t words, void* readPointer) = nullptr;
int32_t (*r_mapComputePriority)(uint32_t pipe, uint32_t queue, void* ring, uint32_t words, void* readPointer,
                                uint32_t priority) = nullptr;
int32_t (*r_waitQueue)(uint64_t queue, KernelEvent* events, int32_t capacity, int32_t* count,
                       uint32_t* timeoutUs) = nullptr;

// Not hooked, only called.
int32_t (*r_submit)(uint32_t count, void** draw, uint32_t* drawSizes, void** constant, uint32_t* constantSizes) = nullptr;
int32_t (*r_submitFor)(uint64_t workload, uint32_t count, void** draw, uint32_t* drawSizes, void** constant,
                       uint32_t* constantSizes) = nullptr;
int32_t (*r_submitDone)() = nullptr;
int32_t (*r_getLabels)(int32_t handle, uint64_t** labels) = nullptr;

uint64_t Tsc() { return GetKernel().readTsc != nullptr ? GetKernel().readTsc() : 0; }

// Call with g_lock held.
void CountFlip(int32_t handle) {
    ++g_state.flips;
    g_state.lastFlipUs = sceKernelGetProcessTime();
    if (g_state.handle == 0) g_state.handle = handle;
}

GameFlip DescribeFlip(int32_t index, int64_t argument, bool onGpu) {
    GameFlip flip;
    flip.number = onGpu ? ++g_submitted : 0;
    flip.buffer = index;
    flip.argument = argument;
    flip.submittedUs = sceKernelGetProcessTime();
    flip.onGpu = onGpu;
    flip.scriptTick = g_scriptTick;
    return flip;
}

// Draws the frame without flipping it, and queues the flip. Call with g_lock held.
int32_t SubmitQueued(bool workloadKnown, uint64_t workload, uint32_t count, void** draw, uint32_t* drawSizes,
                     void** constant, uint32_t* constantSizes, uint32_t index, int64_t argument) {
    if (g_flips.Full()) return kSubmitFlipQueueFull;
    const GameFlip flip = DescribeFlip(static_cast<int32_t>(index), argument, true);
    const gpu::FrameDone done = {reinterpret_cast<uint64_t>(g_label), flip.number, g_clearLabel};

    bool marked = false;
    if (count > 0 && draw != nullptr && drawSizes != nullptr && drawSizes[count - 1] >= gpu::kFlipPacketWords * 4) {
        auto* const words = static_cast<uint32_t*>(draw[count - 1]) + drawSizes[count - 1] / 4 - gpu::kFlipPacketWords;
        marked = gpu::ReplaceFlipPacket(words, done);
    }
    const int32_t result = workloadKnown && r_submitFor != nullptr
                               ? r_submitFor(workload, count, draw, drawSizes, constant, constantSizes)
                               : r_submit(count, draw, drawSizes, constant, constantSizes);
    if (result < 0) {
        --g_submitted;
        return result;
    }
    if (!marked) {
        g_sawNoPlaceholder = true;
        uint32_t* const own = g_ownPackets + flip.number % kOwnPackets * gpu::kFlipPacketWords;
        gpu::BuildFrameDone(own, done);
        void* buffers[1] = {own};
        uint32_t sizes[1] = {gpu::kFlipPacketWords * 4};
        (void)r_submit(1, buffers, sizes, nullptr, nullptr);
    }
    (void)g_flips.Push(flip, Tsc());
    return 0;
}

int32_t Open(int32_t user, int32_t bus, int32_t index, const void* param) {
    GVR_GAME_ONLY(r_open(user, bus, index, param));
    const int32_t handle = r_open(user, bus, index, param);
    if (handle > 0 && bus == 0) {
        Guard guard(g_lock);
        g_state.handle = handle;
        for (GameBuffer& buffer : g_buffers) buffer = GameBuffer{};
    }
    return handle;
}

int32_t Close(int32_t handle) {
    GVR_GAME_ONLY(r_close(handle));
    {
        Guard guard(g_lock);
        if (handle == g_state.handle) g_state = VideoState{};
    }
    return r_close(handle);
}

int32_t Register(int32_t handle, int32_t first, void* const* addresses, int32_t count,
                 const gpu::BufferAttribute* attribute) {
    GVR_GAME_ONLY(r_register(handle, first, addresses, count, attribute));
    const int32_t group = r_register(handle, first, addresses, count, attribute);
    if (group >= 0 && addresses != nullptr && attribute != nullptr && first >= 0 && count > 0 && first + count <= kSlots) {
        Guard guard(g_lock);
        if (g_state.handle == 0) g_state.handle = handle;
        for (int32_t i = 0; i < count; ++i) {
            GameBuffer& buffer = g_buffers[first + i];
            buffer.address = addresses[i];
            buffer.attribute = *attribute;
            buffer.group = group;
            buffer.usable = gpu::DescribeBuffer(*attribute, addresses[i], buffer.texture);
        }
        g_state.format = attribute->format;
    }
    return group;
}

int32_t Unregister(int32_t handle, int32_t group) {
    GVR_GAME_ONLY(r_unregister(handle, group));
    const int32_t result = r_unregister(handle, group);
    if (result >= 0) {
        Guard guard(g_lock);
        for (GameBuffer& buffer : g_buffers) {
            if (buffer.address != nullptr && buffer.group == group) buffer = GameBuffer{};
        }
    }
    return result;
}

int32_t AddFlipEvent(uint64_t queue, int32_t handle, void* userData) {
    GVR_GAME_ONLY(r_addFlipEvent(queue, handle, userData));
    Guard guard(g_lock);
    for (Listener& listener : g_listeners) {
        if (listener.used && listener.queue != queue) continue;
        listener = {queue, userData, true, 0};
        break;
    }
    if (g_taken) return GetKernel().addUserEvent(queue, kOurFlipEvent);
    return r_addFlipEvent(queue, handle, userData);
}

int32_t DeleteFlipEvent(uint64_t queue, int32_t handle) {
    GVR_GAME_ONLY(r_deleteFlipEvent(queue, handle));
    Guard guard(g_lock);
    for (Listener& listener : g_listeners) {
        if (listener.used && listener.queue == queue) listener = Listener{};
    }
    if (g_taken) return GetKernel().deleteUserEvent(queue, kOurFlipEvent);
    return r_deleteFlipEvent(queue, handle);
}

int32_t SetFlipRate(int32_t handle, int32_t rate) {
    GVR_GAME_ONLY(r_setFlipRate(handle, rate));
    Guard guard(g_lock);
    g_flipRate = rate;
    return g_taken ? 0 : r_setFlipRate(handle, rate);
}

int32_t SubmitFlip(int32_t handle, int32_t index, int32_t mode, int64_t argument) {
    GVR_GAME_ONLY(r_submitFlip(handle, index, mode, argument));
    Guard guard(g_lock);
    CountFlip(handle);
    if (!g_taken) {
        g_realFlipSent = true;
        g_realFlipArgument = argument;
        return r_submitFlip(handle, index, mode, argument);
    }
    return g_flips.Push(DescribeFlip(index, argument, false), Tsc()) ? 0 : kFlipQueueFull;
}

int32_t GetFlipStatus(int32_t handle, FlipStatus* status) {
    GVR_GAME_ONLY(r_getFlipStatus(handle, status));
    Guard guard(g_lock);
    if (g_taken && !g_draining && status != nullptr) {
        *status = g_flips.status();
        return 0;
    }
    const int32_t result = r_getFlipStatus(handle, status);
    if (g_draining && result == 0 && status != nullptr) status->pending += g_flips.status().pending;
    if (g_catchingUp && result == 0 && status != nullptr) {
        if (g_realFlipSent && status->argument == g_realFlipArgument) {
            g_catchingUp = false;
        } else {
            const int32_t pending = status->pending;
            *status = g_flips.status();
            status->pending = pending;
        }
    }
    return result;
}

int32_t IsFlipPending(int32_t handle) {
    GVR_GAME_ONLY(r_isFlipPending(handle));
    Guard guard(g_lock);
    if (!g_taken) return r_isFlipPending(handle);
    return g_flips.status().pending + (g_draining ? r_isFlipPending(handle) : 0);
}

int32_t WaitVblank(int32_t handle) {
    GVR_GAME_ONLY(r_waitVblank(handle));
    const int32_t result = r_waitVblank(handle);
    // The headset runs the output at twice the rate the game counts with.
    return __atomic_load_n(&g_taken, __ATOMIC_RELAXED) && result == 0 ? r_waitVblank(handle) : result;
}

int32_t SubmitAndFlip(uint32_t count, void** draw, uint32_t* drawSizes, void** constant, uint32_t* constantSizes,
                      uint32_t handle, uint32_t index, uint32_t mode, int64_t argument) {
    GVR_GAME_ONLY(r_submitAndFlip(count, draw, drawSizes, constant, constantSizes, handle, index, mode, argument));
    Guard guard(g_lock);
    CountFlip(static_cast<int32_t>(handle));
    if (!g_taken) {
        g_realFlipSent = true;
        g_realFlipArgument = argument;
        return r_submitAndFlip(count, draw, drawSizes, constant, constantSizes, handle, index, mode, argument);
    }
    return SubmitQueued(false, 0, count, draw, drawSizes, constant, constantSizes, index, argument);
}

int32_t SubmitAndFlipFor(uint64_t workload, uint32_t count, void** draw, uint32_t* drawSizes, void** constant,
                         uint32_t* constantSizes, uint32_t handle, uint32_t index, uint32_t mode, int64_t argument) {
    GVR_GAME_ONLY(r_submitAndFlipFor(workload, count, draw, drawSizes, constant, constantSizes, handle, index, mode,
                                     argument));
    Guard guard(g_lock);
    CountFlip(static_cast<int32_t>(handle));
    if (!g_taken) {
        g_realFlipSent = true;
        g_realFlipArgument = argument;
        return r_submitAndFlipFor(workload, count, draw, drawSizes, constant, constantSizes, handle, index, mode,
                                  argument);
    }
    return SubmitQueued(true, workload, count, draw, drawSizes, constant, constantSizes, index, argument);
}

int32_t FlipAndDoneQueued(uint32_t* words, uint32_t bytes, uint32_t index, int64_t argument) {
    if (words == nullptr || bytes < gpu::kFlipPacketWords * 4) return kSubmitFlipQueueFull;
    void* buffers[1] = {words};
    uint32_t sizes[1] = {gpu::kFlipPacketWords * 4};
    words[0] = 0xC03E1000u;  // the placeholder the real function writes first
    words[1] = 0x68750777u;
    const int32_t result = SubmitQueued(false, 0, 1, buffers, sizes, nullptr, nullptr, index, argument);
    if (result >= 0 && r_submitDone != nullptr) return r_submitDone();
    return result;
}

int32_t FlipAndDone(uint32_t* words, uint32_t bytes, uint32_t handle, uint32_t index, uint32_t mode, int64_t argument) {
    GVR_GAME_ONLY(r_flipAndDone(words, bytes, handle, index, mode, argument));
    Guard guard(g_lock);
    CountFlip(static_cast<int32_t>(handle));
    if (g_taken) return FlipAndDoneQueued(words, bytes, index, argument);
    g_realFlipSent = true;
    g_realFlipArgument = argument;
    return r_flipAndDone(words, bytes, handle, index, mode, argument);
}

int32_t FlipAndDoneFor(uint64_t workload, uint32_t* words, uint32_t bytes, uint32_t handle, uint32_t index,
                       uint32_t mode, int64_t argument) {
    GVR_GAME_ONLY(r_flipAndDoneFor(workload, words, bytes, handle, index, mode, argument));
    Guard guard(g_lock);
    CountFlip(static_cast<int32_t>(handle));
    if (g_taken) return FlipAndDoneQueued(words, bytes, index, argument);
    g_realFlipSent = true;
    g_realFlipArgument = argument;
    return r_flipAndDoneFor(workload, words, bytes, handle, index, mode, argument);
}

void NoteCompute(uint32_t pipe, uint32_t queue, int32_t result) {
    if (result > 0 && pipe < kPipes && queue < kQueues) g_computeUsed[pipe][queue] = true;
}

int32_t MapCompute(uint32_t pipe, uint32_t queue, void* ring, uint32_t words, void* readPointer) {
    GVR_GAME_ONLY(r_mapCompute(pipe, queue, ring, words, readPointer));
    const int32_t result = r_mapCompute(pipe, queue, ring, words, readPointer);
    NoteCompute(pipe, queue, result);
    return result;
}

int32_t MapComputePriority(uint32_t pipe, uint32_t queue, void* ring, uint32_t words, void* readPointer,
                           uint32_t priority) {
    GVR_GAME_ONLY(r_mapComputePriority(pipe, queue, ring, words, readPointer, priority));
    const int32_t result = r_mapComputePriority(pipe, queue, ring, words, readPointer, priority);
    NoteCompute(pipe, queue, result);
    return result;
}

int32_t WaitQueue(uint64_t queue, KernelEvent* events, int32_t capacity, int32_t* count, uint32_t* timeoutUs) {
    GVR_GAME_ONLY(r_waitQueue(queue, events, capacity, count, timeoutUs));
    const int32_t result = r_waitQueue(queue, events, capacity, count, timeoutUs);
    if (result != 0 || events == nullptr || count == nullptr || !__atomic_load_n(&g_translate, __ATOMIC_ACQUIRE)) {
        return result;
    }
    for (int32_t i = 0; i < *count && i < capacity; ++i) {
        KernelEvent& event = events[i];
        if (event.filter != kFilterUser || event.ident != static_cast<uint64_t>(kOurFlipEvent)) continue;
        // What a real flip event looks like: the flip argument above 4 bits of flip count and 12 of time.
        const uint64_t argument = reinterpret_cast<uint64_t>(event.userData);
        event.ident = kVideoOutFlipIdent;
        event.filter = kFilterVideoOut;
        event.fflags = 0;
        event.userData = nullptr;
        uint64_t flips = 1;
        for (Listener& listener : g_listeners) {
            if (!listener.used || listener.queue != queue) continue;
            event.userData = listener.userData;
            flips = __atomic_exchange_n(&listener.unseen, 0u, __ATOMIC_ACQ_REL);
        }
        if (flips < 1) flips = 1;
        if (flips > 15) flips = 15;
        event.data = static_cast<int64_t>(argument << 16 | flips << 12 | (Tsc() & 0xFFF));
    }
    return result;
}

void TriggerFlipEvents(int64_t argument) {
    const Kernel& k = GetKernel();
    for (Listener& listener : g_listeners) {
        if (listener.used) {
            __atomic_add_fetch(&listener.unseen, 1u, __ATOMIC_ACQ_REL);
            (void)k.triggerUserEvent(listener.queue, kOurFlipEvent, reinterpret_cast<void*>(argument));
        }
    }
}

bool Found(const char* name) {
    const HookList list = VideoHooks();
    for (size_t i = 0; i < list.count; ++i) {
        if (strcmp(list.hooks[i].name, name) == 0) return list.hooks[i].slots > 0;
    }
    return false;
}

}  // namespace

HookList VideoHooks() {
    static GameHook hooks[] = {
        MakeHook("libSceVideoOut", "sceVideoOutOpen", Open, r_open),
        MakeHook("libSceVideoOut", "sceVideoOutClose", Close, r_close),
        MakeHook("libSceVideoOut", "sceVideoOutRegisterBuffers", Register, r_register),
        MakeHook("libSceVideoOut", "sceVideoOutUnregisterBuffers", Unregister, r_unregister),
        MakeHook("libSceVideoOut", "sceVideoOutAddFlipEvent", AddFlipEvent, r_addFlipEvent),
        MakeHook("libSceVideoOut", "sceVideoOutDeleteFlipEvent", DeleteFlipEvent, r_deleteFlipEvent),
        MakeHook("libSceVideoOut", "sceVideoOutSetFlipRate", SetFlipRate, r_setFlipRate),
        MakeHook("libSceVideoOut", "sceVideoOutSubmitFlip", SubmitFlip, r_submitFlip),
        MakeHook("libSceVideoOut", "sceVideoOutGetFlipStatus", GetFlipStatus, r_getFlipStatus),
        MakeHook("libSceVideoOut", "sceVideoOutIsFlipPending", IsFlipPending, r_isFlipPending),
        MakeHook("libSceVideoOut", "sceVideoOutWaitVblank", WaitVblank, r_waitVblank),
        MakeHook("libSceGnmDriver", "sceGnmSubmitAndFlipCommandBuffers", SubmitAndFlip, r_submitAndFlip),
        MakeHook("libSceGnmDriver", "sceGnmSubmitAndFlipCommandBuffersForWorkload", SubmitAndFlipFor, r_submitAndFlipFor),
        MakeHook("libSceGnmDriver", "sceGnmRequestFlipAndSubmitDone", FlipAndDone, r_flipAndDone),
        MakeHook("libSceGnmDriver", "sceGnmRequestFlipAndSubmitDoneForWorkload", FlipAndDoneFor, r_flipAndDoneFor),
        MakeHook("libSceGnmDriver", "sceGnmMapComputeQueue", MapCompute, r_mapCompute),
        MakeHook("libSceGnmDriver", "sceGnmMapComputeQueueWithPriority", MapComputePriority, r_mapComputePriority),
        MakeHook("libkernel", "sceKernelWaitEqueue", WaitQueue, r_waitQueue),
    };
    return {hooks, sizeof(hooks) / sizeof(hooks[0])};
}

bool VideoHooksFound() {
    return Found("sceVideoOutRegisterBuffers") &&
           (Found("sceGnmSubmitAndFlipCommandBuffers") || Found("sceGnmSubmitAndFlipCommandBuffersForWorkload") ||
            Found("sceGnmRequestFlipAndSubmitDone") || Found("sceGnmRequestFlipAndSubmitDoneForWorkload") ||
            Found("sceVideoOutSubmitFlip"));
}

VideoState ReadVideoState() {
    Guard guard(g_lock);
    VideoState state = g_state;
    state.buffers = 0;
    for (const GameBuffer& buffer : g_buffers) state.buffers += buffer.address != nullptr ? 1 : 0;
    return state;
}

bool GetGameBuffer(int32_t index, GameBuffer& out) {
    if (index < 0 || index >= kSlots) return false;
    Guard guard(g_lock);
    out = g_buffers[index];
    return out.address != nullptr;
}

int32_t FindTwoFreeSlots() {
    Guard guard(g_lock);
    int last = -1;
    for (int i = 0; i < kSlots; ++i) {
        if (g_buffers[i].address != nullptr) last = i;
    }
    if (last + 2 < kSlots) return last + 1;
    for (int i = 0; i + 1 < kSlots; ++i) {
        if (g_buffers[i].address == nullptr && g_buffers[i + 1].address == nullptr) return i;
    }
    return -1;
}

void PickComputeQueue(uint32_t& pipe, uint32_t& queue) {
    if (!g_computeUsed[pipe][queue]) return;
    for (int p = kPipes - 1; p >= 0; --p) {
        for (int q = kQueues - 1; q >= 0; --q) {
            if (g_computeUsed[p][q]) continue;
            pipe = static_cast<uint32_t>(p);
            queue = static_cast<uint32_t>(q);
            return;
        }
    }
}

int32_t TakeFlips(void* gpuMemory) {
    Module video, gnm;
    if (r_submit == nullptr && FindModule("libSceGnmDriver", gnm)) {
        Resolve(gnm.handle, "sceGnmSubmitCommandBuffers", r_submit);
        Resolve(gnm.handle, "sceGnmSubmitCommandBuffersForWorkload", r_submitFor);
        Resolve(gnm.handle, "sceGnmSubmitDone", r_submitDone);
    }
    if (r_getLabels == nullptr && FindModule("libSceVideoOut", video)) {
        Resolve(video.handle, "sceVideoOutGetBufferLabelAddress", r_getLabels);
    }
    const Kernel& k = GetKernel();
    if (gpuMemory == nullptr || r_submit == nullptr || r_isFlipPending == nullptr || r_getFlipStatus == nullptr ||
        r_setFlipRate == nullptr || r_addFlipEvent == nullptr || r_deleteFlipEvent == nullptr ||
        k.addUserEvent == nullptr || k.deleteUserEvent == nullptr || k.triggerUserEvent == nullptr) {
        return config::kErrMissingFunction;
    }

    int32_t handle = 0;
    {
        Guard guard(g_lock);
        handle = g_state.handle;
        FlipStatus status = {};
        const int32_t result = r_getFlipStatus(handle, &status);
        if (result < 0) return result;
        g_flips.Clear();
        g_draining = true;
        g_submitted = 0;
        g_clearLabel = 0;
        g_label = static_cast<volatile uint64_t*>(gpuMemory);
        *g_label = 0;
        g_ownPackets = static_cast<uint32_t*>(gpuMemory) + 64;
        static_assert(256 + (kOwnPackets + 1) * gpu::kFlipPacketWords * 4 <= kFlipGpuMemory);
        __atomic_store_n(&g_taken, true, __ATOMIC_RELEASE);
    }

    // The flips already on their way still go to the TV.
    int waited = 0;
    while (r_isFlipPending(handle) > 0 && waited < 1000) {
        sceKernelUsleep(1000);
        ++waited;
    }
    Logf("flips taken over after %d ms", waited);
    sceKernelUsleep(20'000);  // the game's thread picks up the event of the last real flip

    Guard guard(g_lock);
    __atomic_store_n(&g_translate, true, __ATOMIC_RELEASE);
    for (const Listener& listener : g_listeners) {
        if (!listener.used) continue;
        const int32_t added = k.addUserEvent(listener.queue, kOurFlipEvent);
        const int32_t removed = r_deleteFlipEvent(listener.queue, handle);
        Logf("  flip event of queue 0x%llx: 0x%x 0x%x", static_cast<unsigned long long>(listener.queue),
             static_cast<unsigned>(added), static_cast<unsigned>(removed));
    }
    (void)r_setFlipRate(handle, 0);

    FlipStatus status = {};
    (void)r_getFlipStatus(handle, &status);
    g_flips.ContinueFrom(status);
    g_draining = false;
    // If it was busy until now, that event is gone, and a game that waits for it would wait forever. An event too many
    // only makes it look at the flip status once more.
    TriggerFlipEvents(status.argument);

    // The GPU waits until the buffer on the TV is off screen before it draws into it again. That moment does not come
    // before the headset compositor shows its first picture, so the wait is released here, before the game gets that
    // far. Every later frame releases it once more, in case the driver sets it again.
    uint64_t* labels = nullptr;
    if (status.currentBuffer >= 0 && status.currentBuffer < kSlots &&
        r_getLabels != nullptr && r_getLabels(handle, &labels) >= 0 && labels != nullptr) {
        uint64_t* const label = labels + status.currentBuffer;
        g_clearLabel = reinterpret_cast<uint64_t>(label);
        const bool byCpu = Writable(label);
        if (byCpu) {
            __atomic_store_n(reinterpret_cast<uint32_t*>(label), 0u, __ATOMIC_RELEASE);
        } else {
            uint32_t* const own = g_ownPackets + kOwnPackets * gpu::kFlipPacketWords;
            gpu::BuildFrameDone(own, {reinterpret_cast<uint64_t>(g_label), g_submitted, g_clearLabel});
            void* buffers[1] = {own};
            uint32_t sizes[1] = {gpu::kFlipPacketWords * 4};
            const int32_t result = r_submit(1, buffers, sizes, nullptr, nullptr);
            if (result < 0) Logf("  releasing the TV buffer failed: 0x%x", static_cast<unsigned>(result));
        }
        Logf("  buffer %d left the TV, released by the %s", static_cast<int>(status.currentBuffer), byCpu ? "CPU" : "GPU");
    }
    return 0;
}

void GiveFlipsBack() {
    Guard guard(g_lock);
    if (!g_taken) return;
    // The real events first: from the moment the game's flips go to the TV again, none of them may be missed. Our own
    // event stays registered, because the game may not have looked at the last one yet.
    for (const Listener& listener : g_listeners) {
        if (listener.used) (void)r_addFlipEvent(listener.queue, g_state.handle, listener.userData);
    }
    (void)r_setFlipRate(g_state.handle, g_flipRate);
    g_catchingUp = true;
    g_realFlipSent = false;
    __atomic_store_n(&g_taken, false, __ATOMIC_RELEASE);
    const uint64_t now = sceKernelGetProcessTime();
    while (g_flips.Front() != nullptr) g_flips.Complete(now, Tsc());
    TriggerFlipEvents(g_flips.status().argument);
    Logf("flips given back%s", g_sawNoPlaceholder ? " (frames had no flip placeholder)" : "");
}

bool NextFlip(GameFlip& out) {
    Guard guard(g_lock);
    const GameFlip* const flip = g_flips.Front();
    if (!g_taken || flip == nullptr) return false;
    if (flip->onGpu && *g_label < flip->number &&
        sceKernelGetProcessTime() - flip->submittedUs < kGpuTimeoutUs) {
        return false;
    }
    out = *flip;
    return true;
}

uint64_t FlipDueUs() {
    Guard guard(g_lock);
    return g_flips.DueUs(g_flipRate);
}

void CompleteFlip() {
    Guard guard(g_lock);
    if (!g_taken) return;
    g_flips.Complete(sceKernelGetProcessTime(), Tsc());
    TriggerFlipEvents(g_flips.status().argument);
}

void DescribeFlips(char* out, size_t size) {
    const uint64_t now = sceKernelGetProcessTime();
    const uint64_t last = __atomic_load_n(&g_state.lastFlipUs, __ATOMIC_RELAXED);
    volatile uint64_t* const label = g_label;
    snprintf(out, size, "flips %llu, last %llu ms ago, %s, frames to GPU %llu, done %llu, waiting %d, tick %u",
             static_cast<unsigned long long>(__atomic_load_n(&g_state.flips, __ATOMIC_RELAXED)),
             static_cast<unsigned long long>(last == 0 || last > now ? 0 : (now - last) / 1000),
             g_taken ? "to headset" : "to TV", static_cast<unsigned long long>(g_submitted),
             static_cast<unsigned long long>(label == nullptr ? 0 : *label), static_cast<int>(g_flips.status().pending),
             static_cast<unsigned>(g_scriptTick));
}

void NoteScriptTick(uint32_t tick) { __atomic_store_n(&g_scriptTick, tick, __ATOMIC_RELAXED); }

}  // namespace gvr::orbis
