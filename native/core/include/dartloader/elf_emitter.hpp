#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "dartloader/codegen.hpp"

namespace dartloader {

constexpr uint32_t DMOD_MAGIC = 0x444F4D44u; // "DMOD" little-endian
constexpr uint32_t DMOD_VERSION = 1;

// Emits a valid standalone ELF64 (EM_AARCH64) or ELF32 (EM_ARM, softfp EABI5) ET_DYN shared
// object containing the linked `.text`, `.rodata` string/manifest payload, `.dynsym`, `.dynstr`,
// `.hash`, `.dynamic`, `.symtab`, `.strtab`, and `.shstrtab` sections.
std::vector<uint8_t> emit_elf_shared_object(const CompiledModule& mod);
bool write_elf_shared_object(const CompiledModule& mod, const std::string& path, std::string* error = nullptr);

// Emits and loads the compact `.dmod` AOT cache binary (executable text blob + relocations +
// constant pool + method/patch manifest).
std::vector<uint8_t> serialize_dmod(const CompiledModule& mod);
bool write_dmod(const CompiledModule& mod, const std::string& path, std::string* error = nullptr);

struct DmodHeaderSummary {
    bool valid = false;
    uint32_t version = 0;
    Arch arch = Arch::Arm64;
    uint32_t method_count = 0;
    uint32_t text_size = 0;
    uint32_t reloc_count = 0;
    std::string sha256;
    std::string assembly_name;
};

DmodHeaderSummary inspect_dmod(const uint8_t* data, size_t size);

} // namespace dartloader
