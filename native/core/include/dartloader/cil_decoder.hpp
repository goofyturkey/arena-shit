#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "dartloader/pe_clr.hpp"
#include "dartloader/types.hpp"

namespace dartloader {

// Unified 16-bit opcode ID: single-byte 0x00..0xFD, two-byte 0xFE00..0xFE1E.
struct CilInsn {
    uint32_t offset = 0;   // Byte offset from start of method IL
    uint32_t length = 1;
    uint16_t opcode = 0;
    std::string mnemonic;

    // Operand payload
    int64_t imm_i64 = 0;
    float imm_f32 = 0.0f;
    double imm_f64 = 0.0;
    uint32_t token = 0;
    int32_t branch_target = -1;            // Resolved IL byte offset for branch instructions
    std::vector<int32_t> switch_targets;   // Resolved IL byte offsets for `switch`

    // Inferred evaluation stack state right BEFORE this instruction executes (top is back())
    std::vector<SlotType> stack_before;
    bool reachable = false;
};

struct DecodedMethod {
    bool ok = false;
    std::string error;
    std::vector<CilInsn> insns;
    std::vector<uint32_t> branch_target_offsets;
    uint32_t max_observed_stack = 0;
};

DecodedMethod decode_cil_method(const ClrAssembly& asm_info, const MethodDefInfo& method);
std::string format_cil_insn(const ClrAssembly& asm_info, const CilInsn& insn);

} // namespace dartloader
