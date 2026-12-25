// Loads the plugin's linked ELF (out/gta5psvr.elf) into this Linux process. The PS4 and Linux x86-64 share the same
// calling convention, so the plugin's real machine code runs here once its imports point at fakes.
#pragma once

#include <elf.h>
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

class ElfImage {
public:
    // `resolve` returns the address for an imported name, or null: that is an error, as it would be on the console.
    bool Load(const std::string& path, const std::function<void*(const std::string&)>& resolve, std::string& error);

    // Address of a function or object defined by the plugin, or null.
    [[nodiscard]] void* Find(const std::string& name) const;

    // Makes a function of the plugin jump to `target` (for code that issues PS4 system calls directly).
    bool Redirect(const std::string& name, void* target);

    [[nodiscard]] const std::vector<std::string>& imports() const { return imports_; }

private:
    std::vector<uint8_t> file_;
    uint8_t* base_ = nullptr;
    std::vector<std::string> imports_;
};
