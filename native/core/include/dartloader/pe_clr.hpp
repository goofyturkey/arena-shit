#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "dartloader/types.hpp"

namespace dartloader {

struct TypeSig {
    SlotType slot = SlotType::Unknown;
    uint8_t element_type = 0; // ECMA-335 ELEMENT_TYPE_*
    bool is_byref = false;
    bool is_array = false;
    std::string type_name;    // Best-effort readable name
};

struct MethodSig {
    bool has_this = false;
    bool explicit_this = false;
    uint32_t generic_param_count = 0;
    TypeSig return_type;
    std::vector<TypeSig> params; // Does NOT include implicit `this`

    uint32_t total_arg_count() const {
        return static_cast<uint32_t>(params.size()) + (has_this && !explicit_this ? 1u : 0u);
    }

    SlotType arg_slot(uint32_t index) const {
        if (has_this && !explicit_this) {
            if (index == 0) return SlotType::Ptr;
            --index;
        }
        if (index < params.size()) return params[index].slot;
        return SlotType::Unknown;
    }
};

struct EhClause {
    uint32_t flags = 0;
    uint32_t try_offset = 0;
    uint32_t try_length = 0;
    uint32_t handler_offset = 0;
    uint32_t handler_length = 0;
    uint32_t class_token_or_filter = 0;
};

struct ParamInfo {
    uint16_t flags = 0;
    uint16_t sequence = 0; // 0 = return, 1..N = params
    std::string name;
};

struct MethodDefInfo {
    uint32_t row_index = 0;      // 1-based metadata row
    uint32_t token = 0;          // 0x06xxxxxx
    uint32_t owner_type_row = 0; // 1-based TypeDef row
    std::string owner_full_name;
    std::string name;
    uint32_t rva = 0;
    uint16_t impl_flags = 0;
    uint16_t flags = 0;
    MethodSig sig;
    std::vector<ParamInfo> param_names;

    // Decoded IL method body
    bool has_body = false;
    bool is_fat = false;
    bool init_locals = true;
    uint16_t max_stack = 8;
    uint32_t local_var_sig_token = 0;
    std::vector<TypeSig> locals;
    std::vector<uint8_t> il_bytes;
    std::vector<EhClause> eh_clauses;

    bool is_static() const { return (flags & 0x0010u) != 0; }
    bool is_public() const { return (flags & 0x0007u) == 0x0006u; }
    bool is_virtual() const { return (flags & 0x0040u) != 0; }
    bool is_abstract() const { return (flags & 0x0400u) != 0; }
    std::string full_name() const {
        return owner_full_name.empty() ? name : (owner_full_name + "::" + name);
    }
};

struct FieldDefInfo {
    uint32_t row_index = 0;
    uint32_t token = 0; // 0x04xxxxxx
    uint32_t owner_type_row = 0;
    std::string owner_full_name;
    std::string name;
    uint16_t flags = 0;
    TypeSig type;
    bool is_static() const { return (flags & 0x0010u) != 0; }
    bool is_literal() const { return (flags & 0x0040u) != 0; }
};

struct TypeDefInfo {
    uint32_t row_index = 0;
    uint32_t token = 0; // 0x02xxxxxx
    uint32_t flags = 0;
    std::string ns;
    std::string name;
    std::string base_type;
    std::vector<uint32_t> field_indices;  // 0-based into ClrAssembly::fields
    std::vector<uint32_t> method_indices; // 0-based into ClrAssembly::methods

    std::string full_name() const {
        return ns.empty() ? name : (ns + "." + name);
    }
};

struct TypeRefInfo {
    uint32_t row_index = 0;
    uint32_t token = 0; // 0x01xxxxxx
    std::string scope;
    std::string ns;
    std::string name;

    std::string full_name() const {
        return ns.empty() ? name : (ns + "." + name);
    }
};

struct MemberRefInfo {
    uint32_t row_index = 0;
    uint32_t token = 0; // 0x0Axxxxxx
    std::string owner_type;
    std::string name;
    bool is_field = false;
    MethodSig method_sig;
    TypeSig field_type;

    std::string full_name() const {
        return owner_type.empty() ? name : (owner_type + "::" + name);
    }
};

struct CustomAttrInfo {
    uint32_t parent_token = 0;
    uint32_t ctor_token = 0;
    std::string attr_type;
    MethodSig ctor_sig;
    std::vector<std::string> raw_string_args;
    std::vector<int64_t> raw_int_args;
    std::vector<std::string> fixed_args; // Stringified fixed args in positional order
    std::vector<std::pair<std::string, std::string>> named_args;
    std::vector<uint8_t> raw_blob;
};

struct MelonGameTarget {
    std::string developer;
    std::string name;
};

struct MelonInfo {
    bool found = false;
    std::string system_type;
    std::string name;
    std::string version;
    std::string author;
    std::string download_link;
    int32_t priority = 0;
    std::string color_hex;
    std::string verify_loader_version;
    std::vector<MelonGameTarget> games;
    std::vector<std::string> additional_dependencies;
    std::vector<std::string> optional_dependencies;
    bool is_universal() const { return games.empty(); }
    bool targets_btd6() const;
};

enum class HarmonyPatchKind : uint8_t {
    Prefix = 0,
    Postfix = 1,
    Transpiler = 2,
    Finalizer = 3,
    Unknown = 4,
};

inline const char* harmony_kind_name(HarmonyPatchKind k) {
    switch (k) {
        case HarmonyPatchKind::Prefix:     return "Prefix";
        case HarmonyPatchKind::Postfix:    return "Postfix";
        case HarmonyPatchKind::Transpiler: return "Transpiler";
        case HarmonyPatchKind::Finalizer:  return "Finalizer";
        default:                           return "Unknown";
    }
}

struct HarmonyPatchInfo {
    std::string patch_class;
    std::string patch_method;
    uint32_t patch_method_token = 0;
    uint32_t patch_method_index = 0;
    HarmonyPatchKind kind = HarmonyPatchKind::Unknown;
    std::string target_type;
    std::string target_method;
    std::string method_type; // Normal, Getter, Setter, Constructor, StaticConstructor
    int32_t priority = 400;  // Harmony default Priority.Normal = 400
    std::vector<std::string> arg_types;
};

struct ClrAssembly {
    std::string file_path;
    std::string sha256;
    std::string assembly_name;
    std::string assembly_version;
    std::string runtime_version;
    bool is_pe32_plus = false;
    uint32_t clr_flags = 0;
    uint32_t entry_point_token = 0;

    std::vector<std::string> assembly_refs;
    std::vector<TypeRefInfo> type_refs;
    std::vector<TypeDefInfo> type_defs;
    std::vector<FieldDefInfo> fields;
    std::vector<MethodDefInfo> methods;
    std::vector<MemberRefInfo> member_refs;
    std::vector<CustomAttrInfo> custom_attributes;

    // Raw #US heap copied so ldstr tokens (0x70xxxxxx) can be resolved on demand.
    std::vector<uint8_t> us_heap;
    // Decoded #US entries cache
    std::string read_user_string(uint32_t token) const;

    // Parsed MelonLoader & Harmony semantics
    MelonInfo melon;
    bool uses_btd_mod_helper = false;
    std::string main_mod_type;
    std::vector<std::string> lifecycle_hooks; // e.g. OnInitializeMelon, OnUpdate
    std::vector<HarmonyPatchInfo> harmony_patches;
    std::vector<std::string> warnings;

    // Token lookup helpers
    const MethodDefInfo* find_method_by_token(uint32_t token, uint32_t* out_index = nullptr) const;
    const MemberRefInfo* find_member_ref_by_token(uint32_t token) const;
    const FieldDefInfo* find_field_by_token(uint32_t token) const;
    const TypeDefInfo* find_type_def_by_token(uint32_t token) const;
    const TypeRefInfo* find_type_ref_by_token(uint32_t token) const;
    std::string describe_token(uint32_t token) const;
};

struct ParseResult {
    bool ok = false;
    std::string error;
    ClrAssembly assembly;
};

ParseResult parse_clr_assembly(const uint8_t* data, size_t size, const std::string& path_hint = "");
ParseResult parse_clr_assembly_file(const std::string& path);

} // namespace dartloader
