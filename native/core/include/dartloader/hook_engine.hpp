#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "dartloader/types.hpp"

namespace dartloader {

constexpr size_t ARM64_DETOUR_SIZE = 16; // ldr x16, #8; br x16; .quad target
constexpr size_t ARM32_DETOUR_SIZE = 8;  // ldr pc, [pc, #-4]; .word target

// Pure encoding helpers (callable on any host architecture for cross-testing & verification).
std::array<uint8_t, ARM64_DETOUR_SIZE> encode_arm64_detour(uint64_t target_addr);
std::array<uint8_t, ARM32_DETOUR_SIZE> encode_arm32_detour(uint32_t target_addr);

// Relocates a single prologue instruction copied from `old_pc` into a trampoline at `new_pc`.
// Appends 1 or more 32-bit little-endian instruction words to `out`.
bool relocate_arm64_insn(uint32_t insn, uint64_t old_pc, uint64_t new_pc, std::vector<uint8_t>& out);
bool relocate_arm32_insn(uint32_t insn, uint32_t old_pc, uint32_t new_pc, std::vector<uint8_t>& out);

// Builds a complete trampoline containing relocated prologue bytes followed by an absolute jump
// back to `resume_pc`.
bool build_trampoline(Arch arch,
                      const uint8_t* orig_prologue,
                      size_t prologue_len,
                      uint64_t orig_pc,
                      uint64_t tramp_pc,
                      std::vector<uint8_t>& out_trampoline,
                      std::string* error = nullptr);

struct InstalledHook {
    std::string label;
    void* target = nullptr;
    void* detour = nullptr;
    void* trampoline = nullptr;
    size_t trampoline_size = 0;
    size_t patch_size = 0;
    uint8_t original_bytes[16] = {};
    bool active = false;
};

class HookEngine {
public:
    ~HookEngine();

    bool install(const std::string& label,
                 void* target,
                 void* detour,
                 void** out_trampoline,
                 std::string* error = nullptr);

    bool uninstall(void* target, std::string* error = nullptr);
    void uninstall_all();
    size_t active_count() const;
    const std::vector<InstalledHook>& hooks() const { return hooks_; }

    // Allocates an executable code region using strict W^X transition (RW -> copy -> RX).
    static void* alloc_wx_code(const uint8_t* data, size_t size, size_t* out_alloc_size = nullptr);
    static void free_wx_code(void* ptr, size_t alloc_size);

private:
    std::vector<InstalledHook> hooks_;
};

} // namespace dartloader
