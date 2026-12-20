#include "dartloader/codegen_arm64.hpp"
#include "dartloader/runtime_abi.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace dartloader {

namespace {

// AArch64 condition codes
enum Cond64 : uint32_t {
    EQ = 0x0, NE = 0x1, HS = 0x2, LO = 0x3,
    MI = 0x4, PL = 0x5, VS = 0x6, VC = 0x7,
    HI = 0x8, LS = 0x9, GE = 0xA, LT = 0xB,
    GT = 0xC, LE = 0xD, AL = 0xE,
};

// Fixed register assignments
constexpr uint32_t R_CTX   = 19; // DartVmContext*
constexpr uint32_t R_FRAME = 20; // args + locals base (8-byte slots)
constexpr uint32_t R_ESP   = 21; // evaluation stack pointer (grows upward, 8-byte slots)
constexpr uint32_t R_FP    = 29;
constexpr uint32_t R_LR    = 30;
constexpr uint32_t R_SP    = 31;
constexpr uint32_t R_ZR    = 31;

struct Asm64 {
    CodeBuffer buf;

    uint32_t pc() const { return buf.pc(); }
    void nop() { buf.emit32(0xD503201Fu); }
    void ret() { buf.emit32(0xD65F03C0u); }
    void br(uint32_t rn) { buf.emit32(0xD61F0000u | (rn << 5)); }
    void blr(uint32_t rn) { buf.emit32(0xD63F0000u | (rn << 5)); }

    void b(int32_t byte_off) {
        buf.emit32(0x14000000u | (static_cast<uint32_t>(byte_off >> 2) & 0x03FFFFFFu));
    }
    void bl(int32_t byte_off) {
        buf.emit32(0x94000000u | (static_cast<uint32_t>(byte_off >> 2) & 0x03FFFFFFu));
    }
    void b_cond(Cond64 c, int32_t byte_off) {
        buf.emit32(0x54000000u | ((static_cast<uint32_t>(byte_off >> 2) & 0x7FFFFu) << 5) | static_cast<uint32_t>(c));
    }
    void cbz(bool sf, uint32_t rt, int32_t byte_off) {
        buf.emit32((sf ? 0xB4000000u : 0x34000000u) | ((static_cast<uint32_t>(byte_off >> 2) & 0x7FFFFu) << 5) | rt);
    }
    void cbnz(bool sf, uint32_t rt, int32_t byte_off) {
        buf.emit32((sf ? 0xB5000000u : 0x35000000u) | ((static_cast<uint32_t>(byte_off >> 2) & 0x7FFFFu) << 5) | rt);
    }
    void adr(uint32_t rd, int32_t byte_off) {
        uint32_t u = static_cast<uint32_t>(byte_off);
        buf.emit32(0x10000000u | ((u & 3u) << 29) | (((u >> 2) & 0x7FFFFu) << 5) | rd);
    }
    void ldr_lit64(uint32_t rt, int32_t byte_off) {
        buf.emit32(0x58000000u | ((static_cast<uint32_t>(byte_off >> 2) & 0x7FFFFu) << 5) | rt);
    }

    void stp_pre(uint32_t rt1, uint32_t rt2, uint32_t rn, int32_t bytes) {
        int32_t imm7 = bytes / 8;
        buf.emit32(0xA9800000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) | (rt2 << 10) | (rn << 5) | rt1);
    }
    void stp_off(uint32_t rt1, uint32_t rt2, uint32_t rn, int32_t bytes) {
        int32_t imm7 = bytes / 8;
        buf.emit32(0xA9000000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) | (rt2 << 10) | (rn << 5) | rt1);
    }
    void ldp_post(uint32_t rt1, uint32_t rt2, uint32_t rn, int32_t bytes) {
        int32_t imm7 = bytes / 8;
        buf.emit32(0xA8C00000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) | (rt2 << 10) | (rn << 5) | rt1);
    }
    void ldp_off(uint32_t rt1, uint32_t rt2, uint32_t rn, int32_t bytes) {
        int32_t imm7 = bytes / 8;
        buf.emit32(0xA9400000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) | (rt2 << 10) | (rn << 5) | rt1);
    }

    void str64_post(uint32_t rt, uint32_t rn, int32_t simm9) {
        buf.emit32(0xF8000400u | ((static_cast<uint32_t>(simm9) & 0x1FFu) << 12) | (rn << 5) | rt);
    }
    void ldr64_pre(uint32_t rt, uint32_t rn, int32_t simm9) {
        buf.emit32(0xF8400C00u | ((static_cast<uint32_t>(simm9) & 0x1FFu) << 12) | (rn << 5) | rt);
    }
    void ldur64(uint32_t rt, uint32_t rn, int32_t simm9) {
        buf.emit32(0xF8400000u | ((static_cast<uint32_t>(simm9) & 0x1FFu) << 12) | (rn << 5) | rt);
    }
    void ldr64_uoff(uint32_t rt, uint32_t rn, uint32_t bytes) {
        buf.emit32(0xF9400000u | (((bytes / 8u) & 0xFFFu) << 10) | (rn << 5) | rt);
    }
    void str64_uoff(uint32_t rt, uint32_t rn, uint32_t bytes) {
        buf.emit32(0xF9000000u | (((bytes / 8u) & 0xFFFu) << 10) | (rn << 5) | rt);
    }
    void ldr32_uoff(uint32_t rt, uint32_t rn, uint32_t bytes) {
        buf.emit32(0xB9400000u | (((bytes / 4u) & 0xFFFu) << 10) | (rn << 5) | rt);
    }
    void str32_uoff(uint32_t rt, uint32_t rn, uint32_t bytes) {
        buf.emit32(0xB9000000u | (((bytes / 4u) & 0xFFFu) << 10) | (rn << 5) | rt);
    }
    void ldrsw_uoff(uint32_t rt, uint32_t rn, uint32_t bytes) {
        buf.emit32(0xB9800000u | (((bytes / 4u) & 0xFFFu) << 10) | (rn << 5) | rt);
    }
    void ldrh_uoff(uint32_t rt, uint32_t rn) { buf.emit32(0x79400000u | (rn << 5) | rt); }
    void ldrsh64_uoff(uint32_t rt, uint32_t rn) { buf.emit32(0x79800000u | (rn << 5) | rt); }
    void strh_uoff(uint32_t rt, uint32_t rn) { buf.emit32(0x79000000u | (rn << 5) | rt); }
    void ldrb_uoff(uint32_t rt, uint32_t rn) { buf.emit32(0x39400000u | (rn << 5) | rt); }
    void ldrsb64_uoff(uint32_t rt, uint32_t rn) { buf.emit32(0x39800000u | (rn << 5) | rt); }
    void strb_uoff(uint32_t rt, uint32_t rn) { buf.emit32(0x39000000u | (rn << 5) | rt); }

    void movz(bool sf, uint32_t rd, uint16_t imm16, uint32_t hw) {
        buf.emit32((sf ? 0xD2800000u : 0x52800000u) | ((hw & 3u) << 21) | (static_cast<uint32_t>(imm16) << 5) | rd);
    }
    void movk(bool sf, uint32_t rd, uint16_t imm16, uint32_t hw) {
        buf.emit32((sf ? 0xF2800000u : 0x72800000u) | ((hw & 3u) << 21) | (static_cast<uint32_t>(imm16) << 5) | rd);
    }
    void movn(bool sf, uint32_t rd, uint16_t imm16, uint32_t hw) {
        buf.emit32((sf ? 0x92800000u : 0x12800000u) | ((hw & 3u) << 21) | (static_cast<uint32_t>(imm16) << 5) | rd);
    }

    void mov_imm64(uint32_t rd, uint64_t val) {
        if (val == 0) {
            movz(true, rd, 0, 0);
            return;
        }
        if ((~val >> 16) == 0) {
            movn(true, rd, static_cast<uint16_t>(~val & 0xFFFFu), 0);
            return;
        }
        bool started = false;
        for (uint32_t hw = 0; hw < 4; ++hw) {
            uint16_t part = static_cast<uint16_t>((val >> (hw * 16)) & 0xFFFFu);
            if (part != 0) {
                if (!started) { movz(true, rd, part, hw); started = true; }
                else { movk(true, rd, part, hw); }
            }
        }
        if (!started) movz(true, rd, 0, 0);
    }

    void mov_imm32(uint32_t rd, uint32_t val) {
        movz(false, rd, static_cast<uint16_t>(val & 0xFFFFu), 0);
        uint16_t hi = static_cast<uint16_t>((val >> 16) & 0xFFFFu);
        if (hi != 0) movk(false, rd, hi, 1);
    }

    void mov_reg(bool sf, uint32_t rd, uint32_t rm) {
        buf.emit32((sf ? 0xAA0003E0u : 0x2A0003E0u) | (rm << 16) | rd);
    }
    void mov_from_sp(uint32_t rd) { buf.emit32(0x910003E0u | rd); } // ADD Xd, SP, #0
    void mov_to_sp(uint32_t rn) { buf.emit32(0x9100001Fu | (rn << 5)); } // ADD SP, Xn, #0

    void add_imm(bool sf, uint32_t rd, uint32_t rn, uint32_t imm12, bool shift12 = false) {
        buf.emit32((sf ? 0x91000000u : 0x11000000u) | (shift12 ? (1u << 22) : 0u) | ((imm12 & 0xFFFu) << 10) | (rn << 5) | rd);
    }
    void sub_imm(bool sf, uint32_t rd, uint32_t rn, uint32_t imm12, bool shift12 = false) {
        buf.emit32((sf ? 0xD1000000u : 0x51000000u) | (shift12 ? (1u << 22) : 0u) | ((imm12 & 0xFFFu) << 10) | (rn << 5) | rd);
    }
    void add_sp_big(uint32_t rd, uint32_t rn, uint32_t bytes, uint32_t tmp = 9) {
        if (bytes == 0) { if (rd != rn) add_imm(true, rd, rn, 0); return; }
        if (bytes < 4096) { add_imm(true, rd, rn, bytes); return; }
        mov_imm64(tmp, bytes);
        buf.emit32(0x8B206000u | (tmp << 16) | (rn << 5) | rd);
    }
    void sub_sp_big(uint32_t rd, uint32_t rn, uint32_t bytes, uint32_t tmp = 9) {
        if (bytes == 0) { if (rd != rn) add_imm(true, rd, rn, 0); return; }
        if (bytes < 4096) { sub_imm(true, rd, rn, bytes); return; }
        mov_imm64(tmp, bytes);
        buf.emit32(0xCB206000u | (tmp << 16) | (rn << 5) | rd);
    }

    void add_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0x8B000000u : 0x0B000000u) | (rm << 16) | (rn << 5) | rd);
    }
    void add_reg_lsl2(uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32(0x8B000800u | (rm << 16) | (rn << 5) | rd);
    }
    void sub_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0xCB000000u : 0x4B000000u) | (rm << 16) | (rn << 5) | rd);
    }
    void neg_reg(bool sf, uint32_t rd, uint32_t rm) { sub_reg(sf, rd, R_ZR, rm); }
    void cmp_reg(bool sf, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0xEB00001Fu : 0x6B00001Fu) | (rm << 16) | (rn << 5));
    }
    void cmp_imm(bool sf, uint32_t rn, uint32_t imm12) {
        buf.emit32((sf ? 0xF100001Fu : 0x7100001Fu) | ((imm12 & 0xFFFu) << 10) | (rn << 5));
    }
    void mul_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0x9B007C00u : 0x1B007C00u) | (rm << 16) | (rn << 5) | rd);
    }
    void msub_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra) {
        buf.emit32((sf ? 0x9B008000u : 0x1B008000u) | (rm << 16) | (ra << 10) | (rn << 5) | rd);
    }
    void sdiv_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0x9AC00C00u : 0x1AC00C00u) | (rm << 16) | (rn << 5) | rd);
    }
    void udiv_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0x9AC00800u : 0x1AC00800u) | (rm << 16) | (rn << 5) | rd);
    }
    void and_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0x8A000000u : 0x0A000000u) | (rm << 16) | (rn << 5) | rd);
    }
    void orr_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0xAA000000u : 0x2A000000u) | (rm << 16) | (rn << 5) | rd);
    }
    void eor_reg(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0xCA000000u : 0x4A000000u) | (rm << 16) | (rn << 5) | rd);
    }
    void mvn_reg(bool sf, uint32_t rd, uint32_t rm) {
        buf.emit32((sf ? 0xAA2003E0u : 0x2A2003E0u) | (rm << 16) | rd);
    }
    void lslv(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0x9AC02000u : 0x1AC02000u) | (rm << 16) | (rn << 5) | rd);
    }
    void asrv(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0x9AC02800u : 0x1AC02800u) | (rm << 16) | (rn << 5) | rd);
    }
    void lsrv(bool sf, uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32((sf ? 0x9AC02400u : 0x1AC02400u) | (rm << 16) | (rn << 5) | rd);
    }
    void cset(uint32_t rd, Cond64 c) {
        buf.emit32(0x1A9F07E0u | (((static_cast<uint32_t>(c) ^ 1u) & 0xFu) << 12) | rd);
    }
    void sxtb(uint32_t rd, uint32_t rn) { buf.emit32(0x93401C00u | (rn << 5) | rd); }
    void sxth(uint32_t rd, uint32_t rn) { buf.emit32(0x93403C00u | (rn << 5) | rd); }
    void sxtw(uint32_t rd, uint32_t rn) { buf.emit32(0x93407C00u | (rn << 5) | rd); }
    void uxtb(uint32_t rd, uint32_t rn) { buf.emit32(0x53001C00u | (rn << 5) | rd); }
    void uxth(uint32_t rd, uint32_t rn) { buf.emit32(0x53003C00u | (rn << 5) | rd); }
    void uxtw(uint32_t rd, uint32_t rn) { mov_reg(false, rd, rn); }

    // Floating-point
    void fmov_s_from_w(uint32_t sd, uint32_t wn) { buf.emit32(0x1E270000u | (wn << 5) | sd); }
    void fmov_w_from_s(uint32_t wd, uint32_t sn) { buf.emit32(0x1E260000u | (sn << 5) | wd); }
    void fmov_d_from_x(uint32_t dd, uint32_t xn) { buf.emit32(0x9E670000u | (xn << 5) | dd); }
    void fmov_x_from_d(uint32_t xd, uint32_t dn) { buf.emit32(0x9E660000u | (dn << 5) | xd); }
    void fadd(bool d, uint32_t rd, uint32_t rn, uint32_t rm) { buf.emit32((d ? 0x1E602800u : 0x1E202800u) | (rm << 16) | (rn << 5) | rd); }
    void fsub(bool d, uint32_t rd, uint32_t rn, uint32_t rm) { buf.emit32((d ? 0x1E603800u : 0x1E203800u) | (rm << 16) | (rn << 5) | rd); }
    void fmul(bool d, uint32_t rd, uint32_t rn, uint32_t rm) { buf.emit32((d ? 0x1E600800u : 0x1E200800u) | (rm << 16) | (rn << 5) | rd); }
    void fdiv(bool d, uint32_t rd, uint32_t rn, uint32_t rm) { buf.emit32((d ? 0x1E601800u : 0x1E201800u) | (rm << 16) | (rn << 5) | rd); }
    void fneg(bool d, uint32_t rd, uint32_t rn) { buf.emit32((d ? 0x1E614000u : 0x1E214000u) | (rn << 5) | rd); }
    void fcmp(bool d, uint32_t rn, uint32_t rm) { buf.emit32((d ? 0x1E602000u : 0x1E202000u) | (rm << 16) | (rn << 5)); }
    void fcmp_zero(bool d, uint32_t rn) { buf.emit32((d ? 0x1E602008u : 0x1E202008u) | (rn << 5)); }
    void fcvt_d_from_s(uint32_t dd, uint32_t sn) { buf.emit32(0x1E22C000u | (sn << 5) | dd); }
    void fcvt_s_from_d(uint32_t sd, uint32_t dn) { buf.emit32(0x1E624000u | (dn << 5) | sd); }
    void scvtf(bool sf_int64, bool d_out, uint32_t rd, uint32_t rn) {
        buf.emit32((sf_int64 ? 0x80000000u : 0u) | (d_out ? 0x1E620000u : 0x1E220000u) | (rn << 5) | rd);
    }
    void ucvtf(bool sf_int64, bool d_out, uint32_t rd, uint32_t rn) {
        buf.emit32((sf_int64 ? 0x80000000u : 0u) | (d_out ? 0x1E630000u : 0x1E230000u) | (rn << 5) | rd);
    }
    void fcvtzs(bool sf_int64, bool d_in, uint32_t rd, uint32_t rn) {
        buf.emit32((sf_int64 ? 0x80000000u : 0u) | (d_in ? 0x1E780000u : 0x1E380000u) | (rn << 5) | rd);
    }
    void fcvtzu(bool sf_int64, bool d_in, uint32_t rd, uint32_t rn) {
        buf.emit32((sf_int64 ? 0x80000000u : 0u) | (d_in ? 0x1E790000u : 0x1E390000u) | (rn << 5) | rd);
    }

    // Eval stack helpers
    void push64(uint32_t rt) { str64_post(rt, R_ESP, 8); }
    void pop64(uint32_t rt) { ldr64_pre(rt, R_ESP, -8); }
    void push_i32(uint32_t rt) { sxtw(rt, rt); push64(rt); }

    void load_slot(uint32_t rt, uint32_t slot_idx) {
        uint32_t off = slot_idx * 8u;
        if (off < 32768u) {
            ldr64_uoff(rt, R_FRAME, off);
        } else {
            add_sp_big(9, R_FRAME, off, 10);
            ldr64_uoff(rt, 9, 0);
        }
    }
    void store_slot(uint32_t rt, uint32_t slot_idx) {
        uint32_t off = slot_idx * 8u;
        if (off < 32768u) {
            str64_uoff(rt, R_FRAME, off);
        } else {
            add_sp_big(9, R_FRAME, off, 10);
            str64_uoff(rt, 9, 0);
        }
    }
    void load_slot_addr(uint32_t rt, uint32_t slot_idx) {
        add_sp_big(rt, R_FRAME, slot_idx * 8u, 10);
    }

    // Calls ctx->vtable[slot] assuming caller has loaded x1..x3 as needed (x0 will be set to R_CTX).
    void call_vtable(VtableSlot slot) {
        mov_reg(true, 0, R_CTX);
        ldr64_uoff(16, R_CTX, ctx_offset(Arch::Arm64, CtxSlot::Vtable));
        ldr64_uoff(16, 16, vtable_offset(Arch::Arm64, slot));
        blr(16);
    }

    void call_math(MathOpKind op, uint32_t n_args) {
        sub_sp_big(R_ESP, R_ESP, n_args * 8u, 9);
        mov_imm32(1, static_cast<uint32_t>(op));
        mov_reg(true, 2, R_ESP);
        call_vtable(VtableSlot::MathOp);
        push64(0);
    }
};

struct BranchFixup64 {
    uint32_t patch_off = 0;
    int32_t target_il = -1; // -1 => epilogue
    bool is_cond = false;
    bool is_cbz = false;
    bool is_cbnz = false;
    bool sf = true;
    uint32_t reg = 0;
    Cond64 cond = AL;
};

SlotType top_type(const CilInsn& in, size_t from_top = 0, SlotType fallback = SlotType::I32) {
    if (in.stack_before.size() <= from_top) return fallback;
    SlotType t = in.stack_before[in.stack_before.size() - 1 - from_top];
    return t == SlotType::Unknown ? fallback : t;
}

bool is_float_type(SlotType t) { return t == SlotType::F32 || t == SlotType::F64; }
bool is_64_int_type(SlotType t) { return t == SlotType::I64 || t == SlotType::Ptr || t == SlotType::ByRef; }

FieldSiteDesc make_field_site(const ClrAssembly& a, uint32_t token, bool is_static) {
    FieldSiteDesc d;
    d.token = token;
    d.is_static = is_static;
    if (auto* f = a.find_field_by_token(token)) {
        d.owner_type = f->owner_full_name;
        d.name = f->name;
        d.is_internal = true;
        d.value_type = f->type.slot;
    } else if (auto* mr = a.find_member_ref_by_token(token)) {
        d.owner_type = mr->owner_type;
        d.name = mr->name;
        d.value_type = mr->field_type.slot;
    }
    return d;
}

} // namespace

CompiledMethod compile_method_arm64(const ClrAssembly& asm_info,
                                    uint32_t method_index,
                                    const DecodedMethod& decoded,
                                    ConstantPool& pool,
                                    const TranslateOptions& opts) {
    const auto& m = asm_info.methods[method_index];
    CompiledMethod cm;
    cm.method_index = method_index;
    cm.token = m.token;
    cm.owner_type = m.owner_full_name;
    cm.name = m.name;
    cm.full_name = m.full_name();
    cm.symbol_name = "dm_" + sanitize_symbol(cm.full_name) + "_" + std::to_string(method_index);
    cm.thunk_symbol_name = "dm_thunk_" + sanitize_symbol(cm.full_name) + "_" + std::to_string(method_index);
    cm.argc = m.sig.total_arg_count();
    cm.return_type = m.sig.return_type.slot == SlotType::Unknown ? SlotType::Void : m.sig.return_type.slot;
    for (uint32_t i = 0; i < cm.argc; ++i) {
        cm.arg_types.push_back(m.sig.arg_slot(i));
    }

    if (!m.has_body || m.is_abstract()) {
        return cm;
    }

    // Determine local count including any implicitly referenced local indices.
    uint32_t nlocals = static_cast<uint32_t>(m.locals.size());
    for (const auto& in : decoded.insns) {
        if ((in.opcode >= 0x06 && in.opcode <= 0x0D) ||
            (in.opcode >= 0x11 && in.opcode <= 0x13) ||
            (in.opcode >= 0xFE0C && in.opcode <= 0xFE0E)) {
            nlocals = std::max(nlocals, static_cast<uint32_t>(in.imm_i64) + 1u);
        }
    }
    cm.nlocals = nlocals;
    cm.max_stack = std::max<uint32_t>({m.max_stack, decoded.max_observed_stack, 4u});
    uint32_t raw_body = (cm.argc + cm.nlocals + cm.max_stack + 4u) * 8u;
    cm.frame_size = (raw_body + 15u) & ~15u;

    Asm64 a;
    // Prologue: save fp, lr, x19..x22 (48 bytes = 16-byte aligned)
    a.stp_pre(R_FP, R_LR, R_SP, -48);
    a.stp_off(19, 20, R_SP, 16);
    a.stp_off(21, 22, R_SP, 32);
    a.mov_from_sp(R_FP);
    a.mov_reg(true, R_CTX, 0); // x19 = ctx
    // Keep incoming args pointer in x9 while allocating frame
    a.mov_reg(true, 9, 1);
    a.sub_sp_big(R_SP, R_SP, cm.frame_size, 10);
    a.mov_from_sp(R_FRAME); // x20 = args & locals base
    a.add_sp_big(R_ESP, R_FRAME, (cm.argc + cm.nlocals) * 8u, 10); // x21 = eval stack base

    // Copy incoming args[0..argc-1] into frame slots so starg/ldarga are isolated
    for (uint32_t i = 0; i < cm.argc; ++i) {
        a.ldr64_uoff(11, 9, i * 8u);
        a.store_slot(11, i);
    }
    // Zero-initialize local slots
    for (uint32_t i = 0; i < cm.nlocals; ++i) {
        a.store_slot(R_ZR, cm.argc + i);
    }

    std::unordered_map<uint32_t, uint32_t> il_to_nat;
    std::vector<BranchFixup64> fixups;

    auto emit_br_to = [&](int32_t target_il) {
        fixups.push_back(BranchFixup64{a.pc(), target_il, false, false, false, true, 0, AL});
        a.b(0);
    };
    auto emit_bcond_to = [&](Cond64 c, int32_t target_il) {
        fixups.push_back(BranchFixup64{a.pc(), target_il, true, false, false, true, 0, c});
        a.b_cond(c, 0);
    };
    auto emit_cbz_to = [&](bool sf, uint32_t reg, bool nz, int32_t target_il) {
        fixups.push_back(BranchFixup64{a.pc(), target_il, false, !nz, nz, sf, reg, AL});
        if (nz) a.cbnz(sf, reg, 0); else a.cbz(sf, reg, 0);
    };

    // Helper: pop two FP operands into d0/d1 (or s0/s1), promoting F32->F64 if mixed.
    auto pop_fp_pair = [&](SlotType ta, SlotType tb, bool& is_f64) {
        is_f64 = (ta == SlotType::F64 || tb == SlotType::F64);
        a.pop64(1); // rhs (tb)
        a.pop64(0); // lhs (ta)
        if (is_f64) {
            if (ta == SlotType::F32) { a.fmov_s_from_w(0, 0); a.fcvt_d_from_s(0, 0); }
            else { a.fmov_d_from_x(0, 0); }
            if (tb == SlotType::F32) { a.fmov_s_from_w(1, 1); a.fcvt_d_from_s(1, 1); }
            else { a.fmov_d_from_x(1, 1); }
        } else {
            a.fmov_s_from_w(0, 0);
            a.fmov_s_from_w(1, 1);
        }
    };

    cm.il_insn_count = static_cast<uint32_t>(decoded.insns.size());
    if (opts.dump_disasm) {
        cm.cil_listing.reserve(decoded.insns.size());
        for (const auto& in : decoded.insns) {
            cm.cil_listing.push_back(format_cil_insn(asm_info, in));
        }
    }

    for (const auto& in : decoded.insns) {
        il_to_nat[in.offset] = a.pc();
        if (opts.emit_il_map) {
            cm.il_map.push_back(IlToNativeEntry{in.offset, a.pc()});
        }
        uint16_t op = in.opcode;
        bool handled = true;

        switch (op) {
            case 0x00: a.nop(); break;
            case 0x01: a.nop(); break; // break
            // Prefixes (advisory)
            case 0xFE12: case 0xFE13: case 0xFE14: case 0xFE16: case 0xFE1E:
                break;

            // Args & locals
            case 0x02: case 0x03: case 0x04: case 0x05:
            case 0x0E: case 0xFE09: {
                uint32_t idx = static_cast<uint32_t>(in.imm_i64);
                a.load_slot(0, idx);
                if (idx < cm.arg_types.size() && cm.arg_types[idx] == SlotType::I32) {
                    a.sxtw(0, 0);
                }
                a.push64(0);
                break;
            }
            case 0x0F: case 0xFE0A: {
                a.load_slot_addr(0, static_cast<uint32_t>(in.imm_i64));
                a.push64(0);
                break;
            }
            case 0x10: case 0xFE0B: {
                a.pop64(0);
                a.store_slot(0, static_cast<uint32_t>(in.imm_i64));
                break;
            }
            case 0x06: case 0x07: case 0x08: case 0x09:
            case 0x11: case 0xFE0C: {
                a.load_slot(0, cm.argc + static_cast<uint32_t>(in.imm_i64));
                a.push64(0);
                break;
            }
            case 0x12: case 0xFE0D: {
                a.load_slot_addr(0, cm.argc + static_cast<uint32_t>(in.imm_i64));
                a.push64(0);
                break;
            }
            case 0x0A: case 0x0B: case 0x0C: case 0x0D:
            case 0x13: case 0xFE0E: {
                a.pop64(0);
                a.store_slot(0, cm.argc + static_cast<uint32_t>(in.imm_i64));
                break;
            }

            // Constants
            case 0x14: a.mov_imm64(0, 0); a.push64(0); break; // ldnull
            case 0x15: case 0x16: case 0x17: case 0x18: case 0x19:
            case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E:
            case 0x1F: case 0x20:
                a.mov_imm64(0, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(in.imm_i64))));
                a.push64(0);
                break;
            case 0x21:
            case 0x23:
                a.mov_imm64(0, static_cast<uint64_t>(in.imm_i64));
                a.push64(0);
                break;
            case 0x22:
                a.mov_imm32(0, static_cast<uint32_t>(in.imm_i64));
                a.push64(0);
                break;

            // Stack ops
            case 0x25: // dup
                a.ldur64(0, R_ESP, -8);
                a.push64(0);
                break;
            case 0x26: // pop
                a.sub_imm(true, R_ESP, R_ESP, 8);
                break;

            // Return
            case 0x2A:
                if (cm.return_type != SlotType::Void) {
                    a.pop64(0);
                    if (cm.return_type == SlotType::I32) a.sxtw(0, 0);
                } else {
                    a.mov_imm64(0, 0);
                }
                emit_br_to(-1);
                break;

            // Unconditional branch / leave
            case 0x2B: case 0x38:
                emit_br_to(in.branch_target);
                break;
            case 0xDD: case 0xDE: // leave clears eval stack
                a.add_sp_big(R_ESP, R_FRAME, (cm.argc + cm.nlocals) * 8u, 10);
                emit_br_to(in.branch_target);
                break;

            // Unary branches
            case 0x2C: case 0x39: case 0x2D: case 0x3A: {
                bool is_true = (op == 0x2D || op == 0x3A);
                SlotType t = top_type(in, 0);
                a.pop64(0);
                if (t == SlotType::F32) {
                    a.fmov_s_from_w(0, 0);
                    a.fcmp_zero(false, 0);
                    emit_bcond_to(is_true ? NE : EQ, in.branch_target);
                } else if (t == SlotType::F64) {
                    a.fmov_d_from_x(0, 0);
                    a.fcmp_zero(true, 0);
                    emit_bcond_to(is_true ? NE : EQ, in.branch_target);
                } else {
                    emit_cbz_to(is_64_int_type(t), 0, is_true, in.branch_target);
                }
                break;
            }

            // Binary conditional branches
            case 0x2E: case 0x2F: case 0x30: case 0x31: case 0x32:
            case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
            case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
            case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: {
                uint32_t kind = (op <= 0x37) ? (op - 0x2E) : (op - 0x3B);
                // 0:eq 1:ge 2:gt 3:le 4:lt 5:ne.un 6:ge.un 7:gt.un 8:le.un 9:lt.un
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                if (is_float_type(ta) || is_float_type(tb)) {
                    bool is_d = false;
                    pop_fp_pair(ta, tb, is_d);
                    a.fcmp(is_d, 0, 1);
                    static constexpr Cond64 kFpCond[10] = {EQ, GE, GT, LS, MI, NE, HS, HI, LE, LT};
                    emit_bcond_to(kFpCond[kind], in.branch_target);
                } else {
                    bool sf = is_64_int_type(ta) || is_64_int_type(tb);
                    a.pop64(1);
                    a.pop64(0);
                    a.cmp_reg(sf, 0, 1);
                    static constexpr Cond64 kIntCond[10] = {EQ, GE, GT, LE, LT, NE, HS, HI, LS, LO};
                    emit_bcond_to(kIntCond[kind], in.branch_target);
                }
                break;
            }

            // switch jump table
            case 0x45: {
                uint32_t count = static_cast<uint32_t>(in.switch_targets.size());
                a.pop64(0);
                if (count < 4096) {
                    a.cmp_imm(false, 0, count);
                } else {
                    a.mov_imm32(1, count);
                    a.cmp_reg(false, 0, 1);
                }
                uint32_t skip_off = a.pc();
                a.b_cond(HS, 0);
                a.uxtw(0, 0);
                a.adr(1, 12); // table starts 3 instructions later (adr, add, br)
                a.add_reg_lsl2(1, 1, 0);
                a.br(1);
                for (int32_t tgt : in.switch_targets) {
                    emit_br_to(tgt);
                }
                int32_t skip_delta = static_cast<int32_t>(a.pc() - skip_off);
                a.buf.patch32(skip_off, 0x54000000u | ((static_cast<uint32_t>(skip_delta >> 2) & 0x7FFFFu) << 5) | HS);
                break;
            }

            // Indirect loads
            case 0x46: a.pop64(1); a.ldrsb64_uoff(0, 1); a.push64(0); break;
            case 0x47: a.pop64(1); a.ldrb_uoff(0, 1); a.push64(0); break;
            case 0x48: a.pop64(1); a.ldrsh64_uoff(0, 1); a.push64(0); break;
            case 0x49: a.pop64(1); a.ldrh_uoff(0, 1); a.push64(0); break;
            case 0x4A: a.pop64(1); a.ldrsw_uoff(0, 1, 0); a.push64(0); break;
            case 0x4B: a.pop64(1); a.ldr32_uoff(0, 1, 0); a.push64(0); break;
            case 0x4C: case 0x4D: case 0x4F: case 0x50:
                a.pop64(1); a.ldr64_uoff(0, 1, 0); a.push64(0); break;
            case 0x4E: a.pop64(1); a.ldr32_uoff(0, 1, 0); a.push64(0); break;

            // Indirect stores (stack: addr, value)
            case 0x51: case 0x55: case 0x57: case 0xDF:
                a.pop64(0); a.pop64(1); a.str64_uoff(0, 1, 0); break;
            case 0x52: a.pop64(0); a.pop64(1); a.strb_uoff(0, 1); break;
            case 0x53: a.pop64(0); a.pop64(1); a.strh_uoff(0, 1); break;
            case 0x54: case 0x56: a.pop64(0); a.pop64(1); a.str32_uoff(0, 1, 0); break;

            // Binary arithmetic
            case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5D:
            case 0xD6: case 0xD7: case 0xD8: case 0xD9: case 0xDA: case 0xDB: {
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                if (is_float_type(ta) || is_float_type(tb)) {
                    if (op == 0x5D) {
                        bool is_d = (ta == SlotType::F64 || tb == SlotType::F64);
                        if (is_d && (ta == SlotType::F32 || tb == SlotType::F32)) {
                            pop_fp_pair(ta, tb, is_d);
                            a.fmov_x_from_d(0, 0); a.fmov_x_from_d(1, 1);
                            a.push64(0); a.push64(1);
                        }
                        a.call_math(is_d ? MathOpKind::F64Rem : MathOpKind::F32Rem, 2);
                    } else {
                        bool is_d = false;
                        pop_fp_pair(ta, tb, is_d);
                        if (op == 0x58) a.fadd(is_d, 0, 0, 1);
                        else if (op == 0x59) a.fsub(is_d, 0, 0, 1);
                        else if (op == 0x5A) a.fmul(is_d, 0, 0, 1);
                        else if (op == 0x5B) a.fdiv(is_d, 0, 0, 1);
                        if (is_d) a.fmov_x_from_d(0, 0);
                        else a.fmov_w_from_s(0, 0);
                        a.push64(0);
                    }
                } else {
                    bool sf = is_64_int_type(ta) || is_64_int_type(tb);
                    a.pop64(1);
                    a.pop64(0);
                    if (op == 0x58 || op == 0xD6 || op == 0xD7) a.add_reg(sf, 0, 0, 1);
                    else if (op == 0x59 || op == 0xDA || op == 0xDB) a.sub_reg(sf, 0, 0, 1);
                    else if (op == 0x5A || op == 0xD8 || op == 0xD9) a.mul_reg(sf, 0, 0, 1);
                    else if (op == 0x5B) a.sdiv_reg(sf, 0, 0, 1);
                    else if (op == 0x5D) {
                        a.sdiv_reg(sf, 2, 0, 1);
                        a.msub_reg(sf, 0, 2, 1, 0);
                    }
                    if (!sf) a.sxtw(0, 0);
                    a.push64(0);
                }
                break;
            }
            case 0x5C: // div.un
            case 0x5E: // rem.un
            {
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                bool sf = is_64_int_type(ta) || is_64_int_type(tb);
                a.pop64(1);
                a.pop64(0);
                if (op == 0x5C) {
                    a.udiv_reg(sf, 0, 0, 1);
                } else {
                    a.udiv_reg(sf, 2, 0, 1);
                    a.msub_reg(sf, 0, 2, 1, 0);
                }
                if (!sf) a.sxtw(0, 0);
                a.push64(0);
                break;
            }

            // Bitwise & shifts
            case 0x5F: case 0x60: case 0x61: {
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                bool sf = is_64_int_type(ta) || is_64_int_type(tb);
                a.pop64(1); a.pop64(0);
                if (op == 0x5F) a.and_reg(sf, 0, 0, 1);
                else if (op == 0x60) a.orr_reg(sf, 0, 0, 1);
                else a.eor_reg(sf, 0, 0, 1);
                if (!sf) a.sxtw(0, 0);
                a.push64(0);
                break;
            }
            case 0x62: case 0x63: case 0x64: {
                SlotType tv = top_type(in, 1);
                bool sf = is_64_int_type(tv);
                a.pop64(1); a.pop64(0);
                if (op == 0x62) a.lslv(sf, 0, 0, 1);
                else if (op == 0x63) a.asrv(sf, 0, 0, 1);
                else a.lsrv(sf, 0, 0, 1);
                if (!sf) a.sxtw(0, 0);
                a.push64(0);
                break;
            }
            case 0x65: { // neg
                SlotType tv = top_type(in, 0);
                a.pop64(0);
                if (tv == SlotType::F32) {
                    a.fmov_s_from_w(0, 0); a.fneg(false, 0, 0); a.fmov_w_from_s(0, 0);
                } else if (tv == SlotType::F64) {
                    a.fmov_d_from_x(0, 0); a.fneg(true, 0, 0); a.fmov_x_from_d(0, 0);
                } else {
                    bool sf = is_64_int_type(tv);
                    a.neg_reg(sf, 0, 0);
                    if (!sf) a.sxtw(0, 0);
                }
                a.push64(0);
                break;
            }
            case 0x66: { // not
                SlotType tv = top_type(in, 0);
                bool sf = is_64_int_type(tv);
                a.pop64(0);
                a.mvn_reg(sf, 0, 0);
                if (!sf) a.sxtw(0, 0);
                a.push64(0);
                break;
            }

            // Conversions
            case 0x67: case 0xB3: case 0x68: case 0xB5:
            case 0x69: case 0xB7: case 0x6A: case 0xB9:
            case 0xD2: case 0xB4: case 0xD1: case 0xB6:
            case 0x6D: case 0xB8: case 0x6E: case 0xBA:
            case 0xD3: case 0xD4: case 0xE0: case 0xD5: {
                SlotType src = top_type(in, 0);
                a.pop64(0);
                bool dst_u = (op == 0xD2 || op == 0xB4 || op == 0xD1 || op == 0xB6 ||
                              op == 0x6D || op == 0xB8 || op == 0x6E || op == 0xBA ||
                              op == 0xE0 || op == 0xD5);
                bool dst_64 = (op == 0x6A || op == 0xB9 || op == 0x6E || op == 0xBA ||
                               op == 0xD3 || op == 0xD4 || op == 0xE0 || op == 0xD5);
                if (src == SlotType::F32 || src == SlotType::F64) {
                    bool is_d = (src == SlotType::F64);
                    if (is_d) a.fmov_d_from_x(0, 0); else a.fmov_s_from_w(0, 0);
                    if (dst_u) a.fcvtzu(dst_64, is_d, 0, 0);
                    else a.fcvtzs(dst_64, is_d, 0, 0);
                }
                if (op == 0x67 || op == 0xB3) a.sxtb(0, 0);
                else if (op == 0x68 || op == 0xB5) a.sxth(0, 0);
                else if (op == 0x69 || op == 0xB7) a.sxtw(0, 0);
                else if (op == 0xD2 || op == 0xB4) a.uxtb(0, 0);
                else if (op == 0xD1 || op == 0xB6) a.uxth(0, 0);
                else if (op == 0x6D || op == 0xB8) a.uxtw(0, 0);
                else if ((op == 0x6E || op == 0xBA || op == 0xE0 || op == 0xD5) && src == SlotType::I32) {
                    a.uxtw(0, 0);
                }
                a.push64(0);
                break;
            }
            case 0x6B: case 0x6C: case 0x76: { // conv.r4 / conv.r8 / conv.r.un
                SlotType src = top_type(in, 0);
                bool d_out = (op != 0x6B);
                bool is_un = (op == 0x76);
                a.pop64(0);
                if (src == SlotType::F32) {
                    if (d_out) { a.fmov_s_from_w(0, 0); a.fcvt_d_from_s(0, 0); a.fmov_x_from_d(0, 0); }
                } else if (src == SlotType::F64) {
                    if (!d_out) { a.fmov_d_from_x(0, 0); a.fcvt_s_from_d(0, 0); a.fmov_w_from_s(0, 0); }
                } else {
                    bool sf = is_64_int_type(src);
                    if (is_un) a.ucvtf(sf, d_out, 0, 0);
                    else a.scvtf(sf, d_out, 0, 0);
                    if (d_out) a.fmov_x_from_d(0, 0); else a.fmov_w_from_s(0, 0);
                }
                a.push64(0);
                break;
            }

            // Comparisons (ceq, cgt, cgt.un, clt, clt.un)
            case 0xFE01: case 0xFE02: case 0xFE03: case 0xFE04: case 0xFE05: {
                uint32_t kind = op - 0xFE01; // 0:eq 1:gt 2:gt.un 3:lt 4:lt.un
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                if (is_float_type(ta) || is_float_type(tb)) {
                    bool is_d = false;
                    pop_fp_pair(ta, tb, is_d);
                    a.fcmp(is_d, 0, 1);
                    static constexpr Cond64 kFp[5] = {EQ, GT, HI, MI, LT};
                    a.cset(0, kFp[kind]);
                } else {
                    bool sf = is_64_int_type(ta) || is_64_int_type(tb);
                    a.pop64(1); a.pop64(0);
                    a.cmp_reg(sf, 0, 1);
                    static constexpr Cond64 kInt[5] = {EQ, GT, HI, LT, LO};
                    a.cset(0, kInt[kind]);
                }
                a.push64(0);
                break;
            }

            // ldstr
            case 0x72: {
                std::string s = asm_info.read_user_string(in.token);
                uint32_t idx = pool.intern_string(s);
                a.mov_imm32(1, idx);
                a.call_vtable(VtableSlot::GetUserString);
                a.push64(0);
                break;
            }

            // Fields
            case 0x7B: case 0x7C: case 0x7D: {
                uint32_t fs_idx = pool.add_field_site(make_field_site(asm_info, in.token, false));
                if (op == 0x7D) {
                    a.sub_imm(true, R_ESP, R_ESP, 16);
                    a.mov_imm32(1, fs_idx);
                    a.mov_reg(true, 2, R_ESP);
                    a.call_vtable(VtableSlot::StoreField);
                } else {
                    a.sub_imm(true, R_ESP, R_ESP, 8);
                    a.mov_imm32(1, fs_idx);
                    a.mov_reg(true, 2, R_ESP);
                    a.call_vtable(op == 0x7B ? VtableSlot::LoadField : VtableSlot::LoadFieldAddr);
                    a.push64(0);
                }
                break;
            }
            case 0x7E: case 0x7F: case 0x80: {
                uint32_t fs_idx = pool.add_field_site(make_field_site(asm_info, in.token, true));
                if (op == 0x80) {
                    a.sub_imm(true, R_ESP, R_ESP, 8);
                    a.mov_imm32(1, fs_idx);
                    a.mov_reg(true, 2, R_ESP);
                    a.call_vtable(VtableSlot::StoreStatic);
                } else {
                    a.mov_imm32(1, fs_idx);
                    a.call_vtable(op == 0x7E ? VtableSlot::LoadStatic : VtableSlot::LoadStaticAddr);
                    a.push64(0);
                }
                break;
            }

            // Calls: call, callvirt, newobj
            case 0x28: case 0x6F: case 0x73: {
                CallSiteDesc cs;
                cs.token = in.token;
                cs.kind = (op == 0x28) ? CallKind::Call : (op == 0x6F ? CallKind::CallVirt : CallKind::NewObj);
                uint32_t sibling_idx = 0;
                const MethodDefInfo* target_md = asm_info.find_method_by_token(in.token, &sibling_idx);
                if (target_md) {
                    cs.owner_type = target_md->owner_full_name;
                    cs.name = target_md->name;
                    cs.argc = target_md->sig.total_arg_count();
                    if (op == 0x73 && target_md->sig.has_this && cs.argc > 0) --cs.argc;
                    cs.return_type = (op == 0x73) ? SlotType::Ptr : target_md->sig.return_type.slot;
                    cs.has_return = (cs.return_type != SlotType::Void && cs.return_type != SlotType::Unknown);
                    cs.is_internal = (op == 0x28 && target_md->has_body && !target_md->is_abstract());
                    cs.internal_method_index = sibling_idx;
                    for (uint32_t k = 0; k < target_md->sig.total_arg_count(); ++k) {
                        if (op == 0x73 && target_md->sig.has_this && k == 0) continue;
                        cs.arg_types.push_back(target_md->sig.arg_slot(k));
                    }
                } else if (auto* mr = asm_info.find_member_ref_by_token(in.token)) {
                    cs.owner_type = mr->owner_type;
                    cs.name = mr->name;
                    cs.argc = mr->method_sig.total_arg_count();
                    if (op == 0x73 && mr->method_sig.has_this && cs.argc > 0) --cs.argc;
                    cs.return_type = (op == 0x73) ? SlotType::Ptr : mr->method_sig.return_type.slot;
                    cs.has_return = (cs.return_type != SlotType::Void && cs.return_type != SlotType::Unknown);
                    for (uint32_t k = 0; k < mr->method_sig.total_arg_count(); ++k) {
                        if (op == 0x73 && mr->method_sig.has_this && k == 0) continue;
                        cs.arg_types.push_back(mr->method_sig.arg_slot(k));
                    }
                } else {
                    cs.name = asm_info.describe_token(in.token);
                }

                if (cs.argc > 0) {
                    a.sub_sp_big(R_ESP, R_ESP, cs.argc * 8u, 9);
                }
                if (opts.link_sibling_calls && cs.is_internal) {
                    a.mov_reg(true, 0, R_CTX);
                    a.mov_reg(true, 1, R_ESP);
                    cm.sibling_fixups.push_back(SiblingCallFixup{a.pc(), cs.internal_method_index});
                    a.bl(0);
                } else {
                    uint32_t cs_idx = pool.add_call_site(cs);
                    a.mov_imm32(1, cs_idx);
                    a.mov_reg(true, 2, R_ESP);
                    a.mov_imm32(3, cs.argc);
                    a.call_vtable(VtableSlot::InvokeMethod);
                }
                if (cs.has_return) {
                    if (cs.return_type == SlotType::I32) a.sxtw(0, 0);
                    a.push64(0);
                }
                break;
            }

            // Arrays
            case 0x8D: { // newarr
                uint32_t ts_idx = pool.add_type_site(TypeSiteDesc{in.token, asm_info.describe_token(in.token)});
                a.pop64(2); // length
                a.mov_imm32(1, ts_idx);
                a.call_vtable(VtableSlot::NewArray);
                a.push64(0);
                break;
            }
            case 0x8E: { // ldlen
                a.sub_imm(true, R_ESP, R_ESP, 8);
                a.mov_reg(true, 1, R_ESP);
                a.call_vtable(VtableSlot::LoadLength);
                a.push64(0);
                break;
            }
            case 0x8F: { // ldelema
                uint32_t ts_idx = pool.add_type_site(TypeSiteDesc{in.token, asm_info.describe_token(in.token)});
                a.sub_imm(true, R_ESP, R_ESP, 16);
                a.mov_imm32(1, ts_idx);
                a.mov_reg(true, 2, R_ESP);
                a.call_vtable(VtableSlot::LoadElemAddr);
                a.push64(0);
                break;
            }
            case 0x90: case 0x91: case 0x92: case 0x93: case 0x94:
            case 0x95: case 0x96: case 0x97: case 0x98: case 0x99: case 0x9A: case 0xA3: {
                static constexpr ElemKind kKinds[11] = {
                    ElemKind::I1, ElemKind::U1, ElemKind::I2, ElemKind::U2, ElemKind::I4,
                    ElemKind::U4, ElemKind::I8, ElemKind::I, ElemKind::R4, ElemKind::R8, ElemKind::Ref
                };
                ElemKind ek = (op == 0xA3) ? ElemKind::Any : kKinds[op - 0x90];
                a.sub_imm(true, R_ESP, R_ESP, 16);
                a.mov_imm32(1, static_cast<uint32_t>(ek));
                a.mov_reg(true, 2, R_ESP);
                a.call_vtable(VtableSlot::LoadElem);
                a.push64(0);
                break;
            }
            case 0x9B: case 0x9C: case 0x9D: case 0x9E: case 0x9F:
            case 0xA0: case 0xA1: case 0xA2: case 0xA4: {
                static constexpr ElemKind kKinds[8] = {
                    ElemKind::I, ElemKind::I1, ElemKind::I2, ElemKind::I4,
                    ElemKind::I8, ElemKind::R4, ElemKind::R8, ElemKind::Ref
                };
                ElemKind ek = (op == 0xA4) ? ElemKind::Any : kKinds[op - 0x9B];
                a.sub_imm(true, R_ESP, R_ESP, 24);
                a.mov_imm32(1, static_cast<uint32_t>(ek));
                a.mov_reg(true, 2, R_ESP);
                a.call_vtable(VtableSlot::StoreElem);
                break;
            }

            // Type & object ops
            case 0x8C: case 0x79: case 0xA5: case 0x74: case 0x75:
            case 0xFE15: case 0xFE1C: case 0xD0: case 0xFE06: case 0xFE07: case 0x71: case 0x81: {
                uint32_t ts_idx = pool.add_type_site(TypeSiteDesc{in.token, asm_info.describe_token(in.token)});
                TypeOpKind tk = TypeOpKind::Box;
                uint32_t pops = 1;
                bool pushes = true;
                if (op == 0x8C) tk = TypeOpKind::Box;
                else if (op == 0x79) tk = TypeOpKind::Unbox;
                else if (op == 0xA5) tk = TypeOpKind::UnboxAny;
                else if (op == 0x74) tk = TypeOpKind::CastClass;
                else if (op == 0x75) tk = TypeOpKind::IsInst;
                else if (op == 0xFE15) { tk = TypeOpKind::InitObj; pushes = false; }
                else if (op == 0xFE1C) { tk = TypeOpKind::SizeOf; pops = 0; }
                else if (op == 0xD0) { tk = TypeOpKind::LdToken; pops = 0; }
                else if (op == 0xFE06) { tk = TypeOpKind::LdFtn; pops = 0; }
                else if (op == 0xFE07) tk = TypeOpKind::LdVirtFtn;
                else if (op == 0x71) tk = TypeOpKind::LdObj;
                else if (op == 0x81) { tk = TypeOpKind::StObj; pops = 2; pushes = false; }

                if (pops > 0) a.sub_imm(true, R_ESP, R_ESP, pops * 8u);
                a.mov_imm32(1, static_cast<uint32_t>(tk));
                a.mov_imm32(2, ts_idx);
                a.mov_reg(true, 3, R_ESP);
                a.call_vtable(VtableSlot::TypeOp);
                if (pushes) a.push64(0);
                break;
            }

            // Exceptions
            case 0x7A: case 0xFE1A: {
                if (op == 0x7A) a.sub_imm(true, R_ESP, R_ESP, 8);
                a.mov_imm32(1, op == 0xFE1A ? 1u : 0u);
                a.mov_reg(true, 2, R_ESP);
                a.call_vtable(VtableSlot::ThrowEx);
                a.mov_imm64(0, 0);
                emit_br_to(-1);
                break;
            }

            default: {
                handled = false;
                cm.has_unsupported_opcodes = true;
                cm.diagnostics.push_back(Diagnostic{
                    DiagSeverity::Warning, in.offset, cm.full_name,
                    "Unsupported CIL opcode '" + in.mnemonic + "' replaced with runtime trap"
                });
                if (opts.strict_opcodes) {
                    return cm;
                }
                a.mov_imm32(1, method_index);
                a.mov_imm32(2, in.offset);
                a.mov_imm32(3, op);
                a.call_vtable(VtableSlot::Unimplemented);
                break;
            }
        }
        if (handled) ++cm.supported_il_count;
    }

    // Epilogue (x0 holds return value)
    uint32_t epilogue_pc = a.pc();
    a.mov_to_sp(R_FP);
    a.ldp_off(19, 20, R_SP, 16);
    a.ldp_off(21, 22, R_SP, 32);
    a.ldp_post(R_FP, R_LR, R_SP, 48);
    a.ret();

    // Patch all internal branches
    for (const auto& fx : fixups) {
        uint32_t tgt_pc = epilogue_pc;
        if (fx.target_il >= 0) {
            auto it = il_to_nat.find(static_cast<uint32_t>(fx.target_il));
            if (it == il_to_nat.end()) {
                cm.diagnostics.push_back(Diagnostic{
                    DiagSeverity::Error, fx.patch_off, cm.full_name,
                    "Unresolved branch target IL_" + std::to_string(fx.target_il)
                });
                continue;
            }
            tgt_pc = it->second;
        }
        int32_t delta = static_cast<int32_t>(tgt_pc) - static_cast<int32_t>(fx.patch_off);
        if (fx.is_cbz || fx.is_cbnz) {
            uint32_t base = fx.is_cbnz ? (fx.sf ? 0xB5000000u : 0x35000000u)
                                       : (fx.sf ? 0xB4000000u : 0x34000000u);
            a.buf.patch32(fx.patch_off, base | ((static_cast<uint32_t>(delta >> 2) & 0x7FFFFu) << 5) | fx.reg);
        } else if (fx.is_cond) {
            a.buf.patch32(fx.patch_off, 0x54000000u | ((static_cast<uint32_t>(delta >> 2) & 0x7FFFFu) << 5) | static_cast<uint32_t>(fx.cond));
        } else {
            a.buf.patch32(fx.patch_off, 0x14000000u | (static_cast<uint32_t>(delta >> 2) & 0x03FFFFFFu));
        }
    }

    cm.code = a.buf.take();
    cm.compiled = true;
    return cm;
}

bool patch_arm64_bl(std::vector<uint8_t>& text_blob, uint32_t fixup_offset, uint32_t target_offset) {
    if (fixup_offset + 4 > text_blob.size() || (fixup_offset & 3u) != 0 || (target_offset & 3u) != 0) {
        return false;
    }
    int64_t delta = static_cast<int64_t>(target_offset) - static_cast<int64_t>(fixup_offset);
    if (delta < -(1ll << 27) || delta >= (1ll << 27)) return false;
    uint32_t word = 0x94000000u | (static_cast<uint32_t>(delta >> 2) & 0x03FFFFFFu);
    text_blob[fixup_offset + 0] = static_cast<uint8_t>(word & 0xFFu);
    text_blob[fixup_offset + 1] = static_cast<uint8_t>((word >> 8) & 0xFFu);
    text_blob[fixup_offset + 2] = static_cast<uint8_t>((word >> 16) & 0xFFu);
    text_blob[fixup_offset + 3] = static_cast<uint8_t>((word >> 24) & 0xFFu);
    return true;
}

void emit_native_thunk_arm64(CompiledMethod& method) {
    if (!method.compiled || method.argc > 8) return;
    Asm64 a;
    uint32_t args_bytes = ((std::max(1u, method.argc) * 8u) + 15u) & ~15u;
    a.stp_pre(R_FP, R_LR, R_SP, -16);
    a.mov_from_sp(R_FP);
    a.sub_sp_big(R_SP, R_SP, args_bytes, 9);

    uint32_t gpr = 0;
    uint32_t fpr = 0;
    for (uint32_t i = 0; i < method.argc; ++i) {
        SlotType t = method.arg_types[i];
        if (t == SlotType::F32 && fpr < 8) {
            a.fmov_w_from_s(9, fpr++);
            a.str64_uoff(9, R_SP, i * 8u);
        } else if (t == SlotType::F64 && fpr < 8) {
            a.fmov_x_from_d(9, fpr++);
            a.str64_uoff(9, R_SP, i * 8u);
        } else if (gpr < 8) {
            a.str64_uoff(gpr++, R_SP, i * 8u);
        }
    }

    uint32_t ldr_ctx_off = a.pc();
    a.ldr_lit64(0, 0);
    a.mov_from_sp(1);
    uint32_t ldr_fn_off = a.pc();
    a.ldr_lit64(16, 0);
    a.blr(16);

    if (method.return_type == SlotType::F32) {
        a.fmov_s_from_w(0, 0);
    } else if (method.return_type == SlotType::F64) {
        a.fmov_d_from_x(0, 0);
    }

    a.mov_to_sp(R_FP);
    a.ldp_post(R_FP, R_LR, R_SP, 16);
    a.ret();

    // 8-byte aligned literal pool
    a.buf.align(8, 0xD503201Fu);
    uint32_t ctx_lit_off = a.pc();
    a.buf.emit64(0);
    uint32_t fn_lit_off = a.pc();
    a.buf.emit64(0);

    auto patch_ldr_lit = [&](uint32_t insn_off, uint32_t lit_off, uint32_t rt) {
        int32_t d = static_cast<int32_t>(lit_off - insn_off);
        a.buf.patch32(insn_off, 0x58000000u | ((static_cast<uint32_t>(d >> 2) & 0x7FFFFu) << 5) | rt);
    };
    patch_ldr_lit(ldr_ctx_off, ctx_lit_off, 0);
    patch_ldr_lit(ldr_fn_off, fn_lit_off, 16);

    method.thunk_relocs.clear();
    method.thunk_relocs.push_back(ThunkReloc{ctx_lit_off, ThunkReloc::Kind::VmContextPtr});
    method.thunk_relocs.push_back(ThunkReloc{fn_lit_off, ThunkReloc::Kind::CanonicalBodyPtr});
    method.thunk_code = a.buf.take();
}

} // namespace dartloader
