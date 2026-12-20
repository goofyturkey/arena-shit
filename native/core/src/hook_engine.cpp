#include "dartloader/hook_engine.hpp"

#include <cstring>

#if defined(__linux__) || defined(__ANDROID__)
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace dartloader {

namespace {

inline void append32(std::vector<uint8_t>& out, uint32_t w) {
    out.push_back(static_cast<uint8_t>(w & 0xFFu));
    out.push_back(static_cast<uint8_t>((w >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((w >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((w >> 24) & 0xFFu));
}

inline void append64(std::vector<uint8_t>& out, uint64_t q) {
    append32(out, static_cast<uint32_t>(q & 0xFFFFFFFFull));
    append32(out, static_cast<uint32_t>((q >> 32) & 0xFFFFFFFFull));
}

inline uint32_t read32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline int64_t sext(uint32_t v, int bits) {
    uint64_t m = 1ull << (bits - 1);
    return static_cast<int64_t>((static_cast<uint64_t>(v) ^ m) - m);
}

void emit_arm64_mov_abs(std::vector<uint8_t>& out, uint32_t rd, uint64_t val) {
    append32(out, 0xD2800000u | (static_cast<uint32_t>(val & 0xFFFFu) << 5) | rd);
    append32(out, 0xF2A00000u | (static_cast<uint32_t>((val >> 16) & 0xFFFFu) << 5) | rd);
    append32(out, 0xF2C00000u | (static_cast<uint32_t>((val >> 32) & 0xFFFFu) << 5) | rd);
    append32(out, 0xF2E00000u | (static_cast<uint32_t>((val >> 48) & 0xFFFFu) << 5) | rd);
}

void flush_icache(void* start, size_t len) {
#if defined(__aarch64__) || defined(__arm__)
    char* p = static_cast<char*>(start);
    __builtin___clear_cache(p, p + len);
#else
    (void)start;
    (void)len;
#endif
}

} // namespace

std::array<uint8_t, ARM64_DETOUR_SIZE> encode_arm64_detour(uint64_t target_addr) {
    std::array<uint8_t, ARM64_DETOUR_SIZE> out{};
    // ldr x16, #8  -> 0x58000050
    // br  x16      -> 0xD61F0200
    // .quad target_addr
    uint32_t i0 = 0x58000050u;
    uint32_t i1 = 0xD61F0200u;
    std::memcpy(out.data() + 0, &i0, 4);
    std::memcpy(out.data() + 4, &i1, 4);
    std::memcpy(out.data() + 8, &target_addr, 8);
    return out;
}

std::array<uint8_t, ARM32_DETOUR_SIZE> encode_arm32_detour(uint32_t target_addr) {
    std::array<uint8_t, ARM32_DETOUR_SIZE> out{};
    // ldr pc, [pc, #-4] -> 0xE51FF004  (in ARM state PC = addr + 8, so [pc, #-4] = addr + 4)
    // .word target_addr
    uint32_t i0 = 0xE51FF004u;
    std::memcpy(out.data() + 0, &i0, 4);
    std::memcpy(out.data() + 4, &target_addr, 4);
    return out;
}

bool relocate_arm64_insn(uint32_t insn, uint64_t old_pc, uint64_t new_pc, std::vector<uint8_t>& out) {
    // B / BL imm26
    if ((insn & 0x7C000000u) == 0x14000000u) {
        bool is_bl = (insn >> 31) != 0;
        int64_t off = sext(insn & 0x03FFFFFFu, 26) * 4;
        uint64_t target = static_cast<uint64_t>(static_cast<int64_t>(old_pc) + off);
        int64_t rel = static_cast<int64_t>(target) - static_cast<int64_t>(new_pc);
        if (rel >= -(1ll << 27) && rel < (1ll << 27)) {
            append32(out, (insn & 0xFC000000u) | (static_cast<uint32_t>(rel >> 2) & 0x03FFFFFFu));
        } else {
            emit_arm64_mov_abs(out, 16, target);
            append32(out, is_bl ? 0xD63F0200u : 0xD61F0200u); // blr/br x16
        }
        return true;
    }
    // ADR / ADRP
    if ((insn & 0x1F000000u) == 0x10000000u) {
        bool is_adrp = (insn >> 31) != 0;
        uint32_t rd = insn & 31u;
        uint32_t imm21 = (((insn >> 5) & 0x7FFFFu) << 2) | ((insn >> 29) & 3u);
        int64_t off = sext(imm21, 21);
        uint64_t target = is_adrp
                              ? ((old_pc & ~0xFFFull) + static_cast<uint64_t>(off << 12))
                              : (old_pc + static_cast<uint64_t>(off));
        emit_arm64_mov_abs(out, rd, target);
        return true;
    }
    // LDR (literal) 32-bit or 64-bit
    if ((insn & 0xBF000000u) == 0x18000000u) {
        bool is64 = ((insn >> 30) & 1u) != 0;
        uint32_t rt = insn & 31u;
        int64_t off = sext((insn >> 5) & 0x7FFFFu, 19) * 4;
        uint64_t target = static_cast<uint64_t>(static_cast<int64_t>(old_pc) + off);
        emit_arm64_mov_abs(out, rt, target);
        append32(out, (is64 ? 0xF9400000u : 0xB9400000u) | (rt << 5) | rt); // ldr x/wt, [xt]
        return true;
    }
    // B.cond / CBZ / CBNZ: re-encode if within ±1 MB, else emit inverted guard + abs jump
    if ((insn & 0xFF000010u) == 0x54000000u) {
        int64_t off = sext((insn >> 5) & 0x7FFFFu, 19) * 4;
        uint64_t target = static_cast<uint64_t>(static_cast<int64_t>(old_pc) + off);
        int64_t rel = static_cast<int64_t>(target) - static_cast<int64_t>(new_pc);
        if (rel >= -(1ll << 20) && rel < (1ll << 20)) {
            append32(out, (insn & 0xFF00001Fu) | ((static_cast<uint32_t>(rel >> 2) & 0x7FFFFu) << 5));
        } else {
            uint32_t inv_cond = (insn & 0xFu) ^ 1u;
            // b.inv +24 (skip 5 insns = 20 bytes + 4)
            append32(out, 0x54000000u | (6u << 5) | inv_cond);
            emit_arm64_mov_abs(out, 16, target);
            append32(out, 0xD61F0200u);
        }
        return true;
    }
    if ((insn & 0x7E000000u) == 0x34000000u) {
        int64_t off = sext((insn >> 5) & 0x7FFFFu, 19) * 4;
        uint64_t target = static_cast<uint64_t>(static_cast<int64_t>(old_pc) + off);
        int64_t rel = static_cast<int64_t>(target) - static_cast<int64_t>(new_pc);
        if (rel >= -(1ll << 20) && rel < (1ll << 20)) {
            append32(out, (insn & 0xFF00001Fu) | ((static_cast<uint32_t>(rel >> 2) & 0x7FFFFu) << 5));
        } else {
            uint32_t inv = (insn ^ 0x01000000u) & 0xFF00001Fu;
            append32(out, inv | (6u << 5));
            emit_arm64_mov_abs(out, 16, target);
            append32(out, 0xD61F0200u);
        }
        return true;
    }
    // Non-PC-relative instruction: copy verbatim
    append32(out, insn);
    return true;
}

bool relocate_arm32_insn(uint32_t insn, uint32_t old_pc, uint32_t new_pc, std::vector<uint8_t>& out) {
    // B / BL imm24
    if ((insn & 0x0E000000u) == 0x0A000000u && (insn >> 28) != 0xFu) {
        int64_t off = sext(insn & 0x00FFFFFFu, 24) * 4 + 8;
        uint32_t target = static_cast<uint32_t>(static_cast<int64_t>(old_pc) + off);
        int64_t rel = static_cast<int64_t>(target) - static_cast<int64_t>(new_pc) - 8;
        if (rel >= -(1ll << 25) && rel < (1ll << 25)) {
            append32(out, (insn & 0xFF000000u) | (static_cast<uint32_t>(rel >> 2) & 0x00FFFFFFu));
            return true;
        }
        return false;
    }
    // LDR Rt, [PC, #±imm12]
    if ((insn & 0x0F7F0000u) == 0x051F0000u && (insn >> 28) != 0xFu) {
        uint32_t rt = (insn >> 12) & 0xFu;
        uint32_t cond = insn & 0xF0000000u;
        int32_t off = static_cast<int32_t>(insn & 0xFFFu);
        if (((insn >> 23) & 1u) == 0) off = -off;
        uint32_t addr = static_cast<uint32_t>(static_cast<int64_t>(old_pc) + 8 + off);
        uint32_t tmp = (rt == 15) ? 12u : rt;
        // movw tmp, lo; movt tmp, hi; ldr rt, [tmp]
        append32(out, cond | 0x03000000u | ((addr & 0xF000u) << 4) | (tmp << 12) | (addr & 0x0FFFu));
        uint32_t hi = (addr >> 16) & 0xFFFFu;
        append32(out, cond | 0x03400000u | ((hi & 0xF000u) << 4) | (tmp << 12) | (hi & 0x0FFFu));
        append32(out, cond | 0x05900000u | (tmp << 16) | (rt << 12));
        return true;
    }
    append32(out, insn);
    return true;
}

bool build_trampoline(Arch arch,
                      const uint8_t* orig_prologue,
                      size_t prologue_len,
                      uint64_t orig_pc,
                      uint64_t tramp_pc,
                      std::vector<uint8_t>& out_trampoline,
                      std::string* error) {
    out_trampoline.clear();
    if (!orig_prologue || (prologue_len % 4) != 0) {
        if (error) *error = "Prologue length must be a multiple of 4 bytes";
        return false;
    }
    for (size_t off = 0; off < prologue_len; off += 4) {
        uint32_t w = read32(orig_prologue + off);
        bool ok = (arch == Arch::Arm64)
                      ? relocate_arm64_insn(w, orig_pc + off, tramp_pc + out_trampoline.size(), out_trampoline)
                      : relocate_arm32_insn(w, static_cast<uint32_t>(orig_pc + off),
                                            static_cast<uint32_t>(tramp_pc + out_trampoline.size()), out_trampoline);
        if (!ok) {
            if (error) *error = "Failed to relocate PC-relative prologue instruction";
            return false;
        }
    }
    if (arch == Arch::Arm64) {
        while ((out_trampoline.size() % 8) != 0) append32(out_trampoline, 0xD503201Fu);
        auto jmp = encode_arm64_detour(orig_pc + prologue_len);
        out_trampoline.insert(out_trampoline.end(), jmp.begin(), jmp.end());
    } else {
        auto jmp = encode_arm32_detour(static_cast<uint32_t>(orig_pc + prologue_len));
        out_trampoline.insert(out_trampoline.end(), jmp.begin(), jmp.end());
    }
    return true;
}

HookEngine::~HookEngine() {
    uninstall_all();
}

void* HookEngine::alloc_wx_code(const uint8_t* data, size_t size, size_t* out_alloc_size) {
    if (!data || size == 0) return nullptr;
#if defined(__linux__) || defined(__ANDROID__)
    long pg = sysconf(_SC_PAGESIZE);
    size_t page_sz = pg > 0 ? static_cast<size_t>(pg) : 4096u;
    size_t alloc_sz = (size + page_sz - 1) & ~(page_sz - 1);
    void* mem = mmap(nullptr, alloc_sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return nullptr;
    std::memcpy(mem, data, size);
    if (mprotect(mem, alloc_sz, PROT_READ | PROT_EXEC) != 0) {
        munmap(mem, alloc_sz);
        return nullptr;
    }
    flush_icache(mem, size);
    if (out_alloc_size) *out_alloc_size = alloc_sz;
    return mem;
#else
    (void)out_alloc_size;
    return nullptr;
#endif
}

void HookEngine::free_wx_code(void* ptr, size_t alloc_size) {
#if defined(__linux__) || defined(__ANDROID__)
    if (ptr && alloc_size > 0) munmap(ptr, alloc_size);
#else
    (void)ptr; (void)alloc_size;
#endif
}

bool HookEngine::install(const std::string& label,
                         void* target,
                         void* detour,
                         void** out_trampoline,
                         std::string* error) {
    if (!target || !detour) {
        if (error) *error = "Null target or detour pointer";
        return false;
    }
#if defined(__aarch64__) || defined(__arm__)
#if defined(__aarch64__)
    const Arch arch = Arch::Arm64;
    const size_t patch_sz = ARM64_DETOUR_SIZE;
#else
    const Arch arch = Arch::Arm32;
    const size_t patch_sz = ARM32_DETOUR_SIZE;
    if ((reinterpret_cast<uintptr_t>(target) & 1u) != 0) {
        if (error) *error = "Thumb-2 target prologue patching is not yet enabled; expected ARM (A32) entry";
        return false;
    }
#endif
    long pg = sysconf(_SC_PAGESIZE);
    size_t page_sz = pg > 0 ? static_cast<size_t>(pg) : 4096u;

    // Reserve trampoline page first so we know its exact virtual address for relocation.
    void* tramp_mem = mmap(nullptr, page_sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tramp_mem == MAP_FAILED) {
        if (error) *error = "mmap failed allocating hook trampoline";
        return false;
    }

    std::vector<uint8_t> tramp_bytes;
    if (!build_trampoline(arch,
                          static_cast<const uint8_t*>(target),
                          patch_sz,
                          reinterpret_cast<uintptr_t>(target),
                          reinterpret_cast<uintptr_t>(tramp_mem),
                          tramp_bytes,
                          error) ||
        tramp_bytes.size() > page_sz) {
        munmap(tramp_mem, page_sz);
        return false;
    }
    std::memcpy(tramp_mem, tramp_bytes.data(), tramp_bytes.size());
    if (mprotect(tramp_mem, page_sz, PROT_READ | PROT_EXEC) != 0) {
        munmap(tramp_mem, page_sz);
        if (error) *error = "mprotect RX failed on trampoline (check W^X / SELinux policy)";
        return false;
    }
    flush_icache(tramp_mem, tramp_bytes.size());

    uintptr_t taddr = reinterpret_cast<uintptr_t>(target);
    uintptr_t page_start = taddr & ~(page_sz - 1);
    size_t protect_len = ((taddr + patch_sz - page_start) + page_sz - 1) & ~(page_sz - 1);
    if (mprotect(reinterpret_cast<void*>(page_start), protect_len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        munmap(tramp_mem, page_sz);
        if (error) *error = "mprotect RWX failed on target function page";
        return false;
    }

    InstalledHook rec;
    rec.label = label;
    rec.target = target;
    rec.detour = detour;
    rec.trampoline = tramp_mem;
    rec.trampoline_size = page_sz;
    rec.patch_size = patch_sz;
    std::memcpy(rec.original_bytes, target, patch_sz);

#if defined(__aarch64__)
    auto jmp = encode_arm64_detour(reinterpret_cast<uint64_t>(detour));
#else
    auto jmp = encode_arm32_detour(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(detour)));
#endif
    std::memcpy(target, jmp.data(), patch_sz);
    flush_icache(target, patch_sz);
    mprotect(reinterpret_cast<void*>(page_start), protect_len, PROT_READ | PROT_EXEC);

    rec.active = true;
    hooks_.push_back(rec);
    if (out_trampoline) *out_trampoline = tramp_mem;
    return true;
#else
    (void)label; (void)out_trampoline;
    if (error) *error = "Live inline hook installation requires an ARM64 or ARM32 runtime host";
    return false;
#endif
}

bool HookEngine::uninstall(void* target, std::string* error) {
    for (auto& h : hooks_) {
        if (h.target == target && h.active) {
#if defined(__aarch64__) || defined(__arm__)
            long pg = sysconf(_SC_PAGESIZE);
            size_t page_sz = pg > 0 ? static_cast<size_t>(pg) : 4096u;
            uintptr_t taddr = reinterpret_cast<uintptr_t>(h.target);
            uintptr_t page_start = taddr & ~(page_sz - 1);
            size_t protect_len = ((taddr + h.patch_size - page_start) + page_sz - 1) & ~(page_sz - 1);
            if (mprotect(reinterpret_cast<void*>(page_start), protect_len, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
                std::memcpy(h.target, h.original_bytes, h.patch_size);
                flush_icache(h.target, h.patch_size);
                mprotect(reinterpret_cast<void*>(page_start), protect_len, PROT_READ | PROT_EXEC);
            }
            free_wx_code(h.trampoline, h.trampoline_size);
            h.active = false;
            return true;
#else
            h.active = false;
            return true;
#endif
        }
    }
    if (error) *error = "Hook not found";
    return false;
}

void HookEngine::uninstall_all() {
    for (auto& h : hooks_) {
        if (h.active) uninstall(h.target);
    }
    hooks_.clear();
}

size_t HookEngine::active_count() const {
    size_t n = 0;
    for (const auto& h : hooks_) if (h.active) ++n;
    return n;
}

} // namespace dartloader
