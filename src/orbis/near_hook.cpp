#include "near_hook.hpp"

#include <stddef.h>
#include <string.h>

#include "HDE64.h"

#include "io.hpp"
#include "kernel.hpp"

namespace gvr::orbis {

namespace {

constexpr size_t kPatch = 5;         // jmp rel32
constexpr size_t kStubOffset = 16;   // where in the new page the moved instructions start
constexpr size_t kPageBytes = 80;    // what one hook needs
constexpr size_t kPage = 0x4000;

struct Plan {
    uint8_t page[kPageBytes] = {};
    uint8_t patch[kPatch] = {};
    const char* problem = "";
};

bool EndsFlow(const hde64s& hs) {
    switch (hs.opcode) {
        case 0xC3: case 0xC2: case 0xCB: case 0xCA: case 0xCF: case 0xCC: case 0xF4: case 0xE9:
            return true;
        case 0x0F:
            return hs.opcode2 == 0x0B;
        case 0xFF:
            return (hs.flags & F_MODRM) != 0 && (hs.modrm_reg == 4 || hs.modrm_reg == 5);
        default:
            return false;
    }
}

// Moves whole instructions out of the way and re-aims the ones that count from their own address.
bool MakePlan(const uint8_t* code, uint64_t function, uint64_t page, uint64_t hook, Plan& plan) {
    const uint64_t stub = page + kStubOffset;
    uint8_t* const out = plan.page + kStubOffset;
    size_t offset = 0;
    bool ended = false;
    while (offset < kPatch) {
        if (ended) return plan.problem = "the function is too short", false;
        hde64s hs;
        const unsigned length = hde64_disasm(code + offset, &hs);
        if ((hs.flags & F_ERROR) != 0 || length == 0) return plan.problem = "unknown instruction", false;
        memcpy(out + offset, code + offset, length);

        const size_t immediate = ((hs.flags & F_IMM8) != 0 ? 1u : 0u) + ((hs.flags & F_IMM16) != 0 ? 2u : 0u) +
                                 ((hs.flags & F_IMM32) != 0 ? 4u : 0u) + ((hs.flags & F_IMM64) != 0 ? 8u : 0u);
        size_t field = 0;  // where a 32-bit distance sits
        if ((hs.flags & F_RELATIVE) != 0) {
            if ((hs.flags & F_IMM32) == 0) return plan.problem = "short branch at the start", false;
            field = length - 4;
        } else if ((hs.flags & F_MODRM) != 0 && hs.modrm_mod == 0 && hs.modrm_rm == 5) {
            field = length - immediate - 4;
        }
        if (field != 0) {
            int32_t distance = 0;
            memcpy(&distance, code + offset + field, 4);
            const int64_t moved = static_cast<int64_t>(distance) + static_cast<int64_t>(function - stub);
            if (moved > INT32_MAX || moved < INT32_MIN) return plan.problem = "the new page is too far away", false;
            const auto narrow = static_cast<int32_t>(moved);
            memcpy(out + offset + field, &narrow, 4);
        }
        ended = EndsFlow(hs);
        offset += length;
    }

    const auto jump = [](uint8_t* at, uint64_t to) {
        const uint8_t op[6] = {0xFF, 0x25, 0, 0, 0, 0};  // jmp qword [rip+0]
        memcpy(at, op, sizeof(op));
        memcpy(at + sizeof(op), &to, sizeof(to));
    };
    jump(plan.page, hook);
    jump(out + offset, function + offset);

    const auto reach = static_cast<int64_t>(page - (function + kPatch));
    if (reach > INT32_MAX || reach < INT32_MIN) return plan.problem = "the new page is out of reach", false;
    const auto narrow = static_cast<int32_t>(reach);
    plan.patch[0] = 0xE9;
    memcpy(plan.patch + 1, &narrow, 4);
    return true;
}

constexpr int64_t kReach = 0x70000000;

bool InReach(const void* address, uint64_t target) {
    const auto distance = static_cast<int64_t>(reinterpret_cast<uint64_t>(address) - target);
    return distance < kReach && distance > -kReach;
}

void* AllocatePage(uint64_t target) {
    const Kernel& k = GetKernel();
    if (k.map == nullptr || k.unmap == nullptr) return nullptr;
    constexpr int64_t kDeltas[] = {0x8000000, 0x10000000, 0x20000000, 0x40000000, 0x60000000,
                                   0x4000000, 0x1000000,  -0x8000000, -0x20000000, -0x40000000};
    for (const int64_t delta : kDeltas) {
        const uint64_t want = (target + static_cast<uint64_t>(delta)) & ~static_cast<uint64_t>(kPage - 1);
        if (static_cast<int64_t>(want) <= 0) continue;
        void* got = nullptr;
        constexpr int32_t kAnonymousPrivate = 0x1000 | 0x2, kAll = 7;
        if (k.map(reinterpret_cast<void*>(want), kPage, kAll, kAnonymousPrivate, -1, 0, &got) < 0 || got == nullptr) {
            continue;
        }
        if (InReach(got, target)) return got;
        (void)k.unmap(got, kPage);
    }
    return nullptr;
}

// Room for one hook. Hooks that are close to each other share a page.
void* AllocateNear(uint64_t target) {
    static struct {
        uint8_t* page;
        size_t used;
    } pages[8];
    for (auto& entry : pages) {
        if (entry.page != nullptr && (entry.used + kPageBytes > kPage || !InReach(entry.page, target))) continue;
        if (entry.page == nullptr) entry.page = static_cast<uint8_t*>(AllocatePage(target));
        if (entry.page == nullptr) return nullptr;
        void* const room = entry.page + entry.used;
        entry.used += kPageBytes;
        return room;
    }
    return nullptr;
}

}  // namespace

bool InstallNearHook(void* function, void* hook, NearHook& out, void** original) {
    auto* const code = static_cast<uint8_t*>(function);
    const auto address = reinterpret_cast<uint64_t>(function);
    char hex[16 * 3 + 1] = {};
    for (int i = 0; i < 16; ++i) {
        constexpr char kDigits[] = "0123456789abcdef";
        hex[i * 3] = kDigits[code[i] >> 4];
        hex[i * 3 + 1] = kDigits[code[i] & 15];
        hex[i * 3 + 2] = ' ';
    }
    Logf("function %p starts with %s", function, hex);

    // One 8-byte store must cover the whole jump, so that no thread ever sees half of it.
    const size_t shift = address & 7;
    if (shift + kPatch > sizeof(uint64_t)) return out.problem = "the function is not aligned", false;
    void* const page = AllocateNear(address);
    if (page == nullptr) return out.problem = "no free memory near the function", false;
    Plan plan;
    if (!MakePlan(code, address, reinterpret_cast<uint64_t>(page), reinterpret_cast<uint64_t>(hook), plan)) {
        return out.problem = plan.problem, false;
    }
    const Kernel& k = GetKernel();
    const uintptr_t firstPage = address & ~(kPage - 1);
    const int32_t result = k.protect == nullptr ? -1 : k.protect(reinterpret_cast<void*>(firstPage), kPage, 7);
    if (result < 0) {
        Logf("cannot make the function writable: 0x%x", static_cast<unsigned>(result));
        return out.problem = "the game's code is write-protected", false;
    }

    memcpy(page, plan.page, sizeof(plan.page));
    out.function = code;
    memcpy(out.original, code, sizeof(out.original));
    // Published before the jump is written: the game may run into it immediately.
    void* const callOriginal = static_cast<uint8_t*>(page) + kStubOffset;
    __atomic_store_n(&out.callOriginal, callOriginal, __ATOMIC_RELEASE);
    if (original != nullptr) __atomic_store_n(original, callOriginal, __ATOMIC_RELEASE);
    auto* const words = reinterpret_cast<uint64_t*>(code - shift);
    uint64_t word = __atomic_load_n(words, __ATOMIC_ACQUIRE);
    memcpy(reinterpret_cast<uint8_t*>(&word) + shift, plan.patch, kPatch);
    __atomic_store_n(words, word, __ATOMIC_SEQ_CST);
    return true;
}

}  // namespace gvr::orbis
