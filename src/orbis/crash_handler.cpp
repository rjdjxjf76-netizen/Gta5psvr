#include "crash_handler.hpp"

#include <stdint.h>
#include <string.h>

#include "io.hpp"
#include "kernel.hpp"

namespace gvr::orbis {

namespace {

constexpr int32_t kSignals[] = {4, 8, 10, 11};  // illegal instruction, arithmetic, bus error, bad address
int g_crashing = 0;

// Offsets in the PS4's ucontext: shadPS4 src/core/libraries/kernel/threads/exception.h.
uint64_t Field(const void* context, size_t offset) {
    uint64_t value;
    memcpy(&value, static_cast<const uint8_t*>(context) + offset, sizeof(value));
    return value;
}

void OnCrash(int32_t signal, void* context) {
    // Without a handler the same instruction fails again and the system does what it always does.
    for (const int32_t s : kSignals) (void)GetKernel().removeHandler(s);
    if (context == nullptr || __atomic_exchange_n(&g_crashing, 1, __ATOMIC_ACQ_REL) != 0) return;
    const uint64_t address = Field(context, 0xC8), code = Field(context, 0xE0), stack = Field(context, 0xF8);
    char name[96];
    NameAddress(reinterpret_cast<void*>(code), name, sizeof(name));
    Logf("CRASH signal %d at %s (0x%llx), address 0x%llx", static_cast<int>(signal), name,
         static_cast<unsigned long long>(code), static_cast<unsigned long long>(address));
    Logf("CRASH rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rsp %llx rbp %llx",
         static_cast<unsigned long long>(Field(context, 0x78)), static_cast<unsigned long long>(Field(context, 0x80)),
         static_cast<unsigned long long>(Field(context, 0x60)), static_cast<unsigned long long>(Field(context, 0x58)),
         static_cast<unsigned long long>(Field(context, 0x50)), static_cast<unsigned long long>(Field(context, 0x48)),
         static_cast<unsigned long long>(stack), static_cast<unsigned long long>(Field(context, 0x88)));
    int shown = 0;
    for (uint64_t at = stack & ~7ull; at < stack + 2048 && shown < 12; at += 8) {
        if (!Readable(reinterpret_cast<void*>(at), 8)) break;
        const uint64_t value = Field(reinterpret_cast<void*>(at), 0);
        NameAddress(reinterpret_cast<void*>(value), name, sizeof(name));
        if (name[0] == '?') continue;
        Logf("CRASH from %s", name);
        ++shown;
    }
}

}  // namespace

void InstallCrashHandler() {
    const Kernel& k = GetKernel();
    if (k.installHandler == nullptr || k.removeHandler == nullptr) return;
    for (const int32_t signal : kSignals) {
        const int32_t result = k.installHandler(signal, &OnCrash);
        if (result != 0) Logf("crash handler %d: 0x%x", static_cast<int>(signal), static_cast<unsigned>(result));
    }
}

}  // namespace gvr::orbis
