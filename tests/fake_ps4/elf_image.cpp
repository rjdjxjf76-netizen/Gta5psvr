#include "elf_image.hpp"

#include <string.h>
#include <sys/mman.h>

#include <algorithm>
#include <fstream>
#include <iterator>

bool ElfImage::Load(const std::string& path, const std::function<void*(const std::string&)>& resolve,
                    std::string& error) {
    std::ifstream in(path, std::ios::binary);
    file_.assign(std::istreambuf_iterator<char>(in), {});
    if (file_.size() < sizeof(Elf64_Ehdr) || memcmp(file_.data(), ELFMAG, SELFMAG) != 0) {
        error = "not an ELF file: " + path;
        return false;
    }
    const auto* header = reinterpret_cast<const Elf64_Ehdr*>(file_.data());
    const auto* segments = reinterpret_cast<const Elf64_Phdr*>(file_.data() + header->e_phoff);

    uint64_t end = 0;
    for (int i = 0; i < header->e_phnum; ++i) {
        if (segments[i].p_type == PT_LOAD) end = std::max(end, segments[i].p_vaddr + segments[i].p_memsz);
    }
    // Writable and executable throughout: this is a test, and the pages of neighbouring segments may be shared.
    void* memory = mmap(nullptr, end, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        error = "cannot map the image";
        return false;
    }
    base_ = static_cast<uint8_t*>(memory);

    const Elf64_Dyn* dynamic = nullptr;
    for (int i = 0; i < header->e_phnum; ++i) {
        const Elf64_Phdr& segment = segments[i];
        if (segment.p_type == PT_LOAD) memcpy(base_ + segment.p_vaddr, file_.data() + segment.p_offset, segment.p_filesz);
        if (segment.p_type == PT_DYNAMIC) dynamic = reinterpret_cast<const Elf64_Dyn*>(base_ + segment.p_vaddr);
    }
    if (dynamic == nullptr) {
        error = "no dynamic segment";
        return false;
    }

    uint64_t rela = 0, relaSize = 0, plt = 0, pltSize = 0, symbols = 0, strings = 0;
    for (; dynamic->d_tag != DT_NULL; ++dynamic) {
        switch (dynamic->d_tag) {
            case DT_RELA: rela = dynamic->d_un.d_ptr; break;
            case DT_RELASZ: relaSize = dynamic->d_un.d_val; break;
            case DT_JMPREL: plt = dynamic->d_un.d_ptr; break;
            case DT_PLTRELSZ: pltSize = dynamic->d_un.d_val; break;
            case DT_SYMTAB: symbols = dynamic->d_un.d_ptr; break;
            case DT_STRTAB: strings = dynamic->d_un.d_ptr; break;
            case DT_INIT_ARRAYSZ:
                if (dynamic->d_un.d_val == 0) break;
                error = "the plugin has start-up constructors, and nothing on the console runs them";
                return false;
            default: break;
        }
    }

    const auto relocate = [&](uint64_t table, uint64_t size) {
        const auto* entries = reinterpret_cast<const Elf64_Rela*>(base_ + table);
        for (uint64_t i = 0; i < size / sizeof(Elf64_Rela); ++i) {
            const Elf64_Rela& entry = entries[i];
            auto* const where = reinterpret_cast<uint64_t*>(base_ + entry.r_offset);
            const uint32_t type = ELF64_R_TYPE(entry.r_info);
            if (type == R_X86_64_RELATIVE) {
                *where = reinterpret_cast<uint64_t>(base_) + static_cast<uint64_t>(entry.r_addend);
                continue;
            }
            const auto& symbol = reinterpret_cast<const Elf64_Sym*>(base_ + symbols)[ELF64_R_SYM(entry.r_info)];
            const std::string name = reinterpret_cast<const char*>(base_ + strings) + symbol.st_name;
            uint64_t value = 0;
            if (symbol.st_shndx != SHN_UNDEF) {
                value = reinterpret_cast<uint64_t>(base_) + symbol.st_value;
            } else {
                imports_.push_back(name);
                value = reinterpret_cast<uint64_t>(resolve(name));
                if (value == 0) {
                    error = "unresolved import: " + name;
                    return false;
                }
            }
            if (type == R_X86_64_JUMP_SLOT || type == R_X86_64_GLOB_DAT) {
                *where = value;
            } else if (type == R_X86_64_64) {
                *where = value + static_cast<uint64_t>(entry.r_addend);
            } else {
                error = "unexpected relocation type " + std::to_string(type);
                return false;
            }
        }
        return true;
    };
    return relocate(rela, relaSize) && relocate(plt, pltSize);
}

void* ElfImage::Find(const std::string& name) const {
    const auto* header = reinterpret_cast<const Elf64_Ehdr*>(file_.data());
    const auto* sections = reinterpret_cast<const Elf64_Shdr*>(file_.data() + header->e_shoff);
    for (int i = 0; i < header->e_shnum; ++i) {
        if (sections[i].sh_type != SHT_SYMTAB) continue;
        const char* const names = reinterpret_cast<const char*>(file_.data()) + sections[sections[i].sh_link].sh_offset;
        const auto* symbols = reinterpret_cast<const Elf64_Sym*>(file_.data() + sections[i].sh_offset);
        for (uint64_t s = 0; s < sections[i].sh_size / sizeof(Elf64_Sym); ++s) {
            if (symbols[s].st_shndx != SHN_UNDEF && name == names + symbols[s].st_name) return base_ + symbols[s].st_value;
        }
    }
    return nullptr;
}

bool ElfImage::Redirect(const std::string& name, void* target) {
    auto* const code = static_cast<uint8_t*>(Find(name));
    if (code == nullptr) return false;
    const uint8_t jump[] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};  // mov rax, target; jmp rax
    memcpy(code, jump, sizeof(jump));
    memcpy(code + 2, &target, sizeof(target));
    return true;
}
