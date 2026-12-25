#include "progress.hpp"

#include <orbis/libkernel.h>

#include "crash_guard.hpp"
#include "io.hpp"

namespace gvr::orbis {

namespace {

int g_stop = 0;
uint32_t g_stepNumber = 0;
const char* g_stepName = "starting its thread";

}  // namespace

void Step(const char* name) {
    __atomic_store_n(&g_stepName, name, __ATOMIC_RELEASE);
    Alive();
    Logf("step: %s", name);
    NoteStep(name);
}

void Alive() { __atomic_add_fetch(&g_stepNumber, 1, __ATOMIC_ACQ_REL); }

uint32_t StepNumber() { return __atomic_load_n(&g_stepNumber, __ATOMIC_ACQUIRE); }

const char* StepName() { return __atomic_load_n(&g_stepName, __ATOMIC_ACQUIRE); }

void RequestStop() { __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE); }

bool SleepUs(uint32_t us) {
    constexpr uint32_t kPiece = 100'000;
    while (us > 0) {
        if (__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE) != 0) return false;
        const uint32_t piece = us < kPiece ? us : kPiece;
        sceKernelUsleep(piece);
        us -= piece;
    }
    return __atomic_load_n(&g_stop, __ATOMIC_ACQUIRE) == 0;
}

bool SleepSeconds(uint32_t seconds) {
    for (uint32_t i = 0; i < seconds; ++i) {
        if (!SleepUs(1'000'000)) return false;
    }
    return true;
}

}  // namespace gvr::orbis
