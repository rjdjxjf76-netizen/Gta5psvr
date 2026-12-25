// Opens the console's own libraries at run time. Nothing here is linked: a missing link-time dependency would make
// GoldHEN's loader drop the whole plugin silently.
#pragma once

#include <orbis/libkernel.h>
#include <stdint.h>

#include "io.hpp"

namespace gvr::orbis {

// Loads a library the way VR apps do: through the sysmodule service first (id 0 = skip that), then by its sandbox
// path to get a handle. Loading a library that is loaded already only returns its handle. < 0 = error code.
[[nodiscard]] int32_t LoadSystemLibrary(const char* name, uint32_t sysmoduleId);

// Leaves `out` null when the library does not have the function.
template <class Fn>
void Resolve(int32_t module, const char* name, Fn& out) {
    void* address = nullptr;
    const int32_t result = module < 0 ? module : static_cast<int32_t>(sceKernelDlsym(module, name, &address));
    out = result >= 0 ? reinterpret_cast<Fn>(address) : nullptr;
    if (out == nullptr) Logf("  %s is missing (0x%x)", name, static_cast<unsigned>(result));
}

}  // namespace gvr::orbis
