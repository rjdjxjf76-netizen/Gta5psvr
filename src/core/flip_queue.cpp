#include "flip_queue.hpp"

namespace gvr {

void FlipQueue::Clear() {
    first_ = size_ = 0;
    lastShownUs_ = 0;
    status_ = FlipStatus{};
    status_.argument = -1;
    status_.currentBuffer = -1;
}

void FlipQueue::ContinueFrom(const FlipStatus& real) {
    const int32_t pending = status_.pending, gpuPending = status_.gpuPending;
    status_ = real;
    status_.pending = pending;
    status_.gpuPending = gpuPending;
}

bool FlipQueue::Push(const GameFlip& flip, uint64_t tsc) {
    if (Full()) return false;
    flips_[(first_ + size_) % kCapacity] = flip;
    ++size_;
    ++status_.pending;
    if (flip.onGpu) ++status_.gpuPending;
    status_.submitTsc = tsc;
    return true;
}

uint64_t FlipQueue::DueUs(int32_t rate) const {
    constexpr uint64_t kRefreshUs = 16'683;
    constexpr uint64_t kSlackUs = 700;  // a frame that is a hair early is on time
    if (lastShownUs_ == 0) return 0;
    const uint64_t refreshes = rate < 0 || rate > 5 ? 1 : static_cast<uint64_t>(rate) + 1;
    return lastShownUs_ + refreshes * kRefreshUs - kSlackUs;
}

void FlipQueue::Complete(uint64_t nowUs, uint64_t tsc) {
    if (size_ == 0) return;
    const GameFlip& flip = flips_[first_];
    ++status_.count;
    status_.processTime = nowUs;
    status_.tsc = tsc;
    status_.argument = flip.argument;
    status_.currentBuffer = flip.buffer;
    --status_.pending;
    if (flip.onGpu) --status_.gpuPending;
    lastShownUs_ = nowUs;
    first_ = (first_ + 1) % kCapacity;
    --size_;
}

}  // namespace gvr
