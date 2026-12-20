#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "dartloader/cil_decoder.hpp"
#include "dartloader/pe_clr.hpp"
#include "dartloader/runtime_abi.hpp"
#include "dartloader/types.hpp"

namespace dartloader {

struct IlToNativeEntry {
    uint32_t il_offset = 0;
    uint32_t native_offset = 0; // Relative to start of method code
};

struct CallSiteDesc {
    CallKind kind = CallKind::Call;
    uint32_t token = 0;
    std::string owner_type;
    std::string name;
    uint32_t argc = 0;
    bool has_return = false;
    bool is_internal = false;
    uint32_t internal_method_index = 0;
    std::vector<SlotType> arg_types;
    SlotType return_type = SlotType::Void;
};

struct FieldSiteDesc {
    uint32_t token = 0;
    std::string owner_type;
    std::string name;
    bool is_static = false;
    bool is_internal = false;
    uint32_t internal_static_slot = 0;
    SlotType value_type = SlotType::Unknown;
};

struct TypeSiteDesc {
    uint32_t token = 0;
    std::string full_name;
};

// Pending patch inside a compiled method for a direct sibling `bl` call.
struct SiblingCallFixup {
    uint32_t code_offset = 0; // Offset within method.code (bytes)
    uint32_t target_method_index = 0;
};

// Load-time relocation where the runtime writes `DartVmContext*` or a module-relative
// address into a literal slot inside a native AAPCS entry thunk.
struct ThunkReloc {
    uint32_t offset = 0; // Offset within thunk_code (bytes)
    enum class Kind : uint8_t {
        VmContextPtr = 0, // Patch absolute pointer to DartVmContext*
        CanonicalBodyPtr = 1, // Patch absolute pointer to canonical method entry
    } kind = Kind::VmContextPtr;
};

struct CompiledMethod {
    uint32_t method_index = 0;
    uint32_t token = 0;
    std::string owner_type;
    std::string name;
    std::string full_name;
    std::string symbol_name; // Sanitized C/ELF symbol name
    bool compiled = false;
    bool has_unsupported_opcodes = false;
    uint32_t il_insn_count = 0;
    uint32_t supported_il_count = 0;
    uint32_t argc = 0;
    uint32_t nlocals = 0;
    uint32_t max_stack = 0;
    uint32_t frame_size = 0;
    SlotType return_type = SlotType::Void;
    std::vector<SlotType> arg_types;

    // Canonical ABI code: uint64_t fn(DartVmContext* ctx, const uint64_t* args)
    std::vector<uint8_t> code;
    uint32_t linked_offset = 0; // Offset inside CompiledModule::text_blob

    // Optional native IL2CPP/AAPCS ABI wrapper thunk
    std::vector<uint8_t> thunk_code;
    std::vector<ThunkReloc> thunk_relocs;
    uint32_t linked_thunk_offset = 0;
    std::string thunk_symbol_name;

    std::vector<IlToNativeEntry> il_map;
    std::vector<SiblingCallFixup> sibling_fixups;
    std::vector<Diagnostic> diagnostics;
    std::vector<std::string> cil_listing;
    std::vector<std::string> asm_listing;
};

struct ConstantPool {
    std::vector<std::string> user_strings;
    std::vector<CallSiteDesc> call_sites;
    std::vector<FieldSiteDesc> field_sites;
    std::vector<TypeSiteDesc> type_sites;
    uint32_t static_field_count = 0;

    uint32_t intern_string(const std::string& s);
    uint32_t add_call_site(CallSiteDesc desc);
    uint32_t add_field_site(FieldSiteDesc desc);
    uint32_t add_type_site(TypeSiteDesc desc);
};

struct CompiledModule {
    bool ok = false;
    std::string error;
    Arch arch = Arch::Arm64;
    std::string assembly_name;
    std::string assembly_sha256;
    MelonInfo melon;
    bool uses_btd_mod_helper = false;
    std::string main_mod_type;
    std::vector<std::string> lifecycle_hooks;
    std::vector<HarmonyPatchInfo> harmony_patches;

    ConstantPool pool;
    std::vector<CompiledMethod> methods;

    // Linked, contiguous executable `.text` image containing all compiled methods + thunks.
    std::vector<uint8_t> text_blob;
    // Global thunk relocations (offsets inside text_blob) paired with owning method_index.
    struct GlobalReloc {
        uint32_t text_offset = 0;
        uint32_t method_index = 0;
        ThunkReloc::Kind kind = ThunkReloc::Kind::VmContextPtr;
    };
    std::vector<GlobalReloc> relocs;

    uint32_t total_il_insns = 0;
    uint32_t supported_il_insns = 0;
    uint32_t compiled_method_count = 0;
    uint32_t skipped_method_count = 0;
    std::vector<Diagnostic> diagnostics;

    double coverage_percent() const {
        if (total_il_insns == 0) return 100.0;
        return (100.0 * static_cast<double>(supported_il_insns)) / static_cast<double>(total_il_insns);
    }

    const CompiledMethod* find_method(const std::string& name_or_full) const;
};

// Shared little-endian 32-bit instruction buffer helper (used by both ARM64 & ARM32).
class CodeBuffer {
public:
    size_t size() const { return bytes_.size(); }
    uint32_t pc() const { return static_cast<uint32_t>(bytes_.size()); }
    const std::vector<uint8_t>& bytes() const { return bytes_; }
    std::vector<uint8_t> take() { return std::move(bytes_); }

    void emit32(uint32_t word) {
        bytes_.push_back(static_cast<uint8_t>(word & 0xFFu));
        bytes_.push_back(static_cast<uint8_t>((word >> 8) & 0xFFu));
        bytes_.push_back(static_cast<uint8_t>((word >> 16) & 0xFFu));
        bytes_.push_back(static_cast<uint8_t>((word >> 24) & 0xFFu));
    }

    void emit64(uint64_t qword) {
        emit32(static_cast<uint32_t>(qword & 0xFFFFFFFFull));
        emit32(static_cast<uint32_t>((qword >> 32) & 0xFFFFFFFFull));
    }

    void patch32(uint32_t offset, uint32_t word) {
        if (offset + 4 > bytes_.size()) return;
        bytes_[offset + 0] = static_cast<uint8_t>(word & 0xFFu);
        bytes_[offset + 1] = static_cast<uint8_t>((word >> 8) & 0xFFu);
        bytes_[offset + 2] = static_cast<uint8_t>((word >> 16) & 0xFFu);
        bytes_[offset + 3] = static_cast<uint8_t>((word >> 24) & 0xFFu);
    }

    uint32_t read32(uint32_t offset) const {
        if (offset + 4 > bytes_.size()) return 0;
        return static_cast<uint32_t>(bytes_[offset]) |
               (static_cast<uint32_t>(bytes_[offset + 1]) << 8) |
               (static_cast<uint32_t>(bytes_[offset + 2]) << 16) |
               (static_cast<uint32_t>(bytes_[offset + 3]) << 24);
    }

    void align(uint32_t alignment, uint32_t nop_word) {
        while ((bytes_.size() % alignment) != 0) {
            emit32(nop_word);
        }
    }

private:
    std::vector<uint8_t> bytes_;
};

std::string sanitize_symbol(const std::string& raw);

} // namespace dartloader
