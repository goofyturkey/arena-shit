#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dartloader {

constexpr uint32_t DARTLOADER_ABI_VERSION = 1;
constexpr const char* DARTLOADER_VERSION = "0.1.0";

enum class Arch : uint8_t {
    Arm64 = 0, // AArch64 (arm64-v8a)
    Arm32 = 1, // ARMv7-A A32 + VFPv3-D16 softfp (armeabi-v7a)
};

inline const char* arch_name(Arch arch) {
    return arch == Arch::Arm64 ? "arm64" : "arm32";
}

inline const char* arch_android_abi(Arch arch) {
    return arch == Arch::Arm64 ? "arm64-v8a" : "armeabi-v7a";
}

inline uint32_t arch_ptr_size(Arch arch) {
    return arch == Arch::Arm64 ? 8u : 4u;
}

// Abstract operand type carried inside 8-byte canonical evaluation stack slots.
enum class SlotType : uint8_t {
    Unknown = 0,
    Void = 1,
    I32 = 2,   // bool, i1, u1, i2, u2, char, i4, u4 (sign-extended in low 32/64)
    I64 = 3,   // i8, u8
    F32 = 4,   // IEEE-754 float in low 32 bits
    F64 = 5,   // IEEE-754 double in 64 bits
    Ptr = 6,   // object ref, string, array, native int/uint
    ByRef = 7, // managed pointer (&, ref/out parameter, ldloca/ldarga/ldflda)
};

inline const char* slot_type_name(SlotType t) {
    switch (t) {
        case SlotType::Void:    return "void";
        case SlotType::I32:     return "i32";
        case SlotType::I64:     return "i64";
        case SlotType::F32:     return "f32";
        case SlotType::F64:     return "f64";
        case SlotType::Ptr:     return "ptr";
        case SlotType::ByRef:   return "byref";
        case SlotType::Unknown:
        default:                return "unknown";
    }
}

enum class DiagSeverity : uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
};

struct Diagnostic {
    DiagSeverity severity = DiagSeverity::Info;
    uint32_t il_offset = 0;
    std::string method;
    std::string message;
};

struct TranslateOptions {
    Arch arch = Arch::Arm64;
    bool emit_native_thunks = true;
    bool link_sibling_calls = true;
    bool emit_il_map = true;
    bool strict_opcodes = false; // If true, fail method on unsupported CIL opcode instead of trapping to runtime
    bool dump_disasm = false;
};

} // namespace dartloader
