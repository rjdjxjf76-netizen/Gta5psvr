// What the plugin's thread is doing, for the watchdog, and an interruptible sleep.
#pragma once

#include <stdint.h>

namespace gvr::orbis {

// Call before anything that could block. `name` must be a string literal that reads well after "STUCK while".
void Step(const char* name);

// Still progressing inside the current step.
void Alive();

[[nodiscard]] uint32_t StepNumber();
[[nodiscard]] const char* StepName();

void RequestStop();

// false = a stop was asked for.
[[nodiscard]] bool SleepUs(uint32_t us);
[[nodiscard]] bool SleepSeconds(uint32_t seconds);

}  // namespace gvr::orbis
