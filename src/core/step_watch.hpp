// Notices when the probe thread stops making progress. Pure logic, no clock of its own.
#pragma once

#include <stdint.h>

namespace gvr {

class StepWatch {
public:
    explicit StepWatch(uint64_t limitUs) : limitUs_(limitUs) {}

    // Call regularly. true exactly once for each step that has lasted longer than the limit.
    [[nodiscard]] bool Update(uint32_t step, uint64_t nowUs) {
        if (!started_ || step != step_) {
            started_ = true;
            step_ = step;
            sinceUs_ = nowUs;
            reported_ = false;
            return false;
        }
        if (reported_ || nowUs - sinceUs_ < limitUs_) return false;
        reported_ = true;
        return true;
    }

private:
    uint64_t limitUs_;
    uint64_t sinceUs_ = 0;
    uint32_t step_ = 0;
    bool started_ = false;
    bool reported_ = false;
};

}  // namespace gvr
