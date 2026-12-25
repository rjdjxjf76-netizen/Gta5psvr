// Stands in for libSceVideoOut's flip queue while the headset compositor owns the screen: the game keeps "flipping",
// and is told that each flip happened when its picture has gone to the headset.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gvr {

// SceVideoOutFlipStatus, 0x40 bytes (shadPS4 video_out.h, OpenOrbis OrbisVideoOutFlipStatus).
struct FlipStatus {
    uint64_t count;
    uint64_t processTime;
    uint64_t tsc;
    int64_t argument;
    uint64_t submitTsc;
    uint64_t reserved0;
    int32_t gpuPending;
    int32_t pending;
    int32_t currentBuffer;
    uint32_t reserved1;
};
static_assert(sizeof(FlipStatus) == 0x40);

struct GameFlip {
    uint64_t number = 0;       // counts the frames handed to the GPU
    int32_t buffer = -1;       // display buffer index, -1 = a blank screen
    int64_t argument = 0;
    uint64_t submittedUs = 0;
    bool onGpu = false;        // finished only when the GPU says so
    uint32_t scriptTick = 0;   // the newest script tick when it was submitted
};

class FlipQueue {
public:
    static constexpr size_t kCapacity = 16;

    void Clear();
    // Continues counting from what really happened last. Flips queued since then keep their place.
    void ContinueFrom(const FlipStatus& real);

    [[nodiscard]] bool Full() const { return size_ == kCapacity; }
    [[nodiscard]] bool Push(const GameFlip& flip, uint64_t tsc);
    [[nodiscard]] const GameFlip* Front() const { return size_ == 0 ? nullptr : &flips_[first_]; }

    // The earliest time the next flip may show: `rate` + 1 refreshes of a 59.94 Hz screen after the last one.
    [[nodiscard]] uint64_t DueUs(int32_t rate) const;
    void Complete(uint64_t nowUs, uint64_t tsc);

    [[nodiscard]] const FlipStatus& status() const { return status_; }

private:
    GameFlip flips_[kCapacity] = {};
    size_t first_ = 0;
    size_t size_ = 0;
    uint64_t lastShownUs_ = 0;
    FlipStatus status_ = {};
};

}  // namespace gvr
