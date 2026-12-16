#include "dartloader/codegen_arm32.hpp"
#include "dartloader/runtime_abi.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace dartloader {

namespace {

// ARM32 (A32) condition codes
enum Cond32 : uint32_t {
    EQ = 0x0, NE = 0x1, HS = 0x2, LO = 0x3,
    MI = 0x4, PL = 0x5, VS = 0x6, VC = 0x7,
    HI = 0x8, LS = 0x9, GE = 0xA, LT = 0xB,
    GT = 0xC, LE = 0xD, AL = 0xE,
};

// Fixed register assignments (all callee-saved, pushed in prologue)
constexpr uint32_t R_CTX   = 4;  // DartVmContext*
constexpr uint32_t R_FRAME = 5;  // args + locals base (8-byte slots)
constexpr uint32_t R_ESP   = 6;  // evaluation stack pointer (grows upward, 8-byte slots)
constexpr uint32_t R_FP    = 11; // saved SP after push
constexpr uint32_t R_IP    = 12;
constexpr uint32_t R_SP    = 13;
constexpr uint32_t R_LR    = 14;
constexpr uint32_t R_PC    = 15;

// Saved register list: {r4, r5, r6, r7, r8, r10, r11, lr} = 8 regs = 32 bytes (8-byte aligned)
constexpr uint16_t SAVE_MASK_PUSH = (1u<<4)|(1u<<5)|(1u<<6)|(1u<<7)|(1u<<8)|(1u<<10)|(1u<<11)|(1u<<14);
constexpr uint16_t SAVE_MASK_POP  = (1u<<4)|(1u<<5)|(1u<<6)|(1u<<7)|(1u<<8)|(1u<<10)|(1u<<11)|(1u<<15);

struct Asm32 {
    CodeBuffer buf;

    uint32_t pc() const { return buf.pc(); }
    static uint32_t cc(Cond32 c) { return static_cast<uint32_t>(c) << 28; }

    void nop() { buf.emit32(0xE320F000u); }
    void bx(uint32_t rm) { buf.emit32(0xE12FFF10u | (rm & 0xFu)); }
    void blx(uint32_t rm) { buf.emit32(0xE12FFF30u | (rm & 0xFu)); }

    void b(Cond32 c, int32_t byte_off) {
        int32_t imm24 = (byte_off - 8) >> 2;
        buf.emit32(cc(c) | 0x0A000000u | (static_cast<uint32_t>(imm24) & 0x00FFFFFFu));
    }
    void bl(int32_t byte_off) {
        int32_t imm24 = (byte_off - 8) >> 2;
        buf.emit32(0xEB000000u | (static_cast<uint32_t>(imm24) & 0x00FFFFFFu));
    }

    void push_regs(uint16_t mask) { buf.emit32(0xE92D0000u | mask); } // stmdb sp!, {mask}
    void pop_regs(uint16_t mask) { buf.emit32(0xE8BD0000u | mask); }  // ldmia sp!, {mask}
    void stmia_wb(uint32_t rn, uint16_t mask) { buf.emit32(0xE8A00000u | (rn << 16) | mask); }
    void ldmdb_wb(uint32_t rn, uint16_t mask) { buf.emit32(0xE9300000u | (rn << 16) | mask); }

    void movw(uint32_t rd, uint16_t imm16, Cond32 c = AL) {
        buf.emit32(cc(c) | 0x03000000u | ((static_cast<uint32_t>(imm16) & 0xF000u) << 4) |
                   (rd << 12) | (imm16 & 0x0FFFu));
    }
    void movt(uint32_t rd, uint16_t imm16, Cond32 c = AL) {
        buf.emit32(cc(c) | 0x03400000u | ((static_cast<uint32_t>(imm16) & 0xF000u) << 4) |
                   (rd << 12) | (imm16 & 0x0FFFu));
    }
    void mov_imm32(uint32_t rd, uint32_t val, Cond32 c = AL) {
        movw(rd, static_cast<uint16_t>(val & 0xFFFFu), c);
        uint16_t hi = static_cast<uint16_t>((val >> 16) & 0xFFFFu);
        if (hi != 0) movt(rd, hi, c);
    }

    void mov_reg(uint32_t rd, uint32_t rm, Cond32 c = AL) {
        buf.emit32(cc(c) | 0x01A00000u | (rd << 12) | rm);
    }
    void mvn_reg(uint32_t rd, uint32_t rm) {
        buf.emit32(0xE1E00000u | (rd << 12) | rm);
    }
    void mov_imm8(uint32_t rd, uint8_t imm8, Cond32 c = AL) {
        buf.emit32(cc(c) | 0x03A00000u | (rd << 12) | imm8);
    }

    // DP immediate (8-bit unrotated)
    void add_imm8(uint32_t rd, uint32_t rn, uint8_t imm8) {
        buf.emit32(0xE2800000u | (rn << 16) | (rd << 12) | imm8);
    }
    void sub_imm8(uint32_t rd, uint32_t rn, uint8_t imm8) {
        buf.emit32(0xE2400000u | (rn << 16) | (rd << 12) | imm8);
    }
    void add_big(uint32_t rd, uint32_t rn, uint32_t val, uint32_t tmp = R_IP) {
        if (val == 0) { if (rd != rn) mov_reg(rd, rn); return; }
        if (val <= 255) { add_imm8(rd, rn, static_cast<uint8_t>(val)); return; }
        mov_imm32(tmp, val);
        add_reg(rd, rn, tmp);
    }
    void sub_big(uint32_t rd, uint32_t rn, uint32_t val, uint32_t tmp = R_IP) {
        if (val == 0) { if (rd != rn) mov_reg(rd, rn); return; }
        if (val <= 255) { sub_imm8(rd, rn, static_cast<uint8_t>(val)); return; }
        mov_imm32(tmp, val);
        sub_reg(rd, rn, tmp);
    }

    void add_reg(uint32_t rd, uint32_t rn, uint32_t rm, bool set_flags = false) {
        buf.emit32(0xE0800000u | (set_flags ? (1u << 20) : 0u) | (rn << 16) | (rd << 12) | rm);
    }
    void add_reg_lsl2(uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32(0xE0800100u | (rn << 16) | (rd << 12) | rm);
    }
    void adc_reg(uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32(0xE0A00000u | (rn << 16) | (rd << 12) | rm);
    }
    void sub_reg(uint32_t rd, uint32_t rn, uint32_t rm, bool set_flags = false) {
        buf.emit32(0xE0400000u | (set_flags ? (1u << 20) : 0u) | (rn << 16) | (rd << 12) | rm);
    }
    void sbc_reg(uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32(0xE0C00000u | (rn << 16) | (rd << 12) | rm);
    }
    void rsb_imm8(uint32_t rd, uint32_t rn, uint8_t imm8, bool set_flags = false) {
        buf.emit32(0xE2600000u | (set_flags ? (1u << 20) : 0u) | (rn << 16) | (rd << 12) | imm8);
    }
    void rsc_imm8(uint32_t rd, uint32_t rn, uint8_t imm8) {
        buf.emit32(0xE2E00000u | (rn << 16) | (rd << 12) | imm8);
    }
    void mul_reg(uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32(0xE0000090u | (rd << 16) | (rm << 8) | rn);
    }
    void mla_reg(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra) {
        buf.emit32(0xE0200090u | (rd << 16) | (ra << 12) | (rm << 8) | rn);
    }
    void umull_reg(uint32_t rdlo, uint32_t rdhi, uint32_t rn, uint32_t rm) {
        buf.emit32(0xE0800090u | (rdhi << 16) | (rdlo << 12) | (rm << 8) | rn);
    }
    void and_reg(uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32(0xE0000000u | (rn << 16) | (rd << 12) | rm);
    }
    void and_imm8(uint32_t rd, uint32_t rn, uint8_t imm8) {
        buf.emit32(0xE2000000u | (rn << 16) | (rd << 12) | imm8);
    }
    void orr_reg(uint32_t rd, uint32_t rn, uint32_t rm, bool set_flags = false) {
        buf.emit32(0xE1800000u | (set_flags ? (1u << 20) : 0u) | (rn << 16) | (rd << 12) | rm);
    }
    void eor_reg(uint32_t rd, uint32_t rn, uint32_t rm) {
        buf.emit32(0xE0200000u | (rn << 16) | (rd << 12) | rm);
    }
    void cmp_reg(uint32_t rn, uint32_t rm) {
        buf.emit32(0xE1500000u | (rn << 16) | rm);
    }
    void cmp_imm8(uint32_t rn, uint8_t imm8) {
        buf.emit32(0xE3500000u | (rn << 16) | imm8);
    }
    void lsl_reg(uint32_t rd, uint32_t rn, uint32_t rs) {
        buf.emit32(0xE1A00010u | (rd << 12) | (rs << 8) | rn);
    }
    void lsr_reg(uint32_t rd, uint32_t rn, uint32_t rs) {
        buf.emit32(0xE1A00030u | (rd << 12) | (rs << 8) | rn);
    }
    void asr_reg(uint32_t rd, uint32_t rn, uint32_t rs) {
        buf.emit32(0xE1A00050u | (rd << 12) | (rs << 8) | rn);
    }
    void asr_imm(uint32_t rd, uint32_t rm, uint32_t imm5) {
        buf.emit32(0xE1A00040u | (rd << 12) | ((imm5 & 31u) << 7) | rm);
    }
    void sxtb(uint32_t rd, uint32_t rm) { buf.emit32(0xE6AF0070u | (rd << 12) | rm); }
    void sxth(uint32_t rd, uint32_t rm) { buf.emit32(0xE6BF0070u | (rd << 12) | rm); }
    void uxtb(uint32_t rd, uint32_t rm) { buf.emit32(0xE6EF0070u | (rd << 12) | rm); }
    void uxth(uint32_t rd, uint32_t rm) { buf.emit32(0xE6FF0070u | (rd << 12) | rm); }

    // Memory (offset in [-4095, +4095])
    void ldr(uint32_t rt, uint32_t rn, int32_t off = 0) {
        uint32_t u = (off >= 0) ? 1u : 0u;
        uint32_t mag = static_cast<uint32_t>(off >= 0 ? off : -off) & 0xFFFu;
        buf.emit32(0xE5100000u | (u << 23) | (rn << 16) | (rt << 12) | mag);
    }
    void str(uint32_t rt, uint32_t rn, int32_t off = 0) {
        uint32_t u = (off >= 0) ? 1u : 0u;
        uint32_t mag = static_cast<uint32_t>(off >= 0 ? off : -off) & 0xFFFu;
        buf.emit32(0xE5000000u | (u << 23) | (rn << 16) | (rt << 12) | mag);
    }
    void ldrb(uint32_t rt, uint32_t rn) { buf.emit32(0xE5D00000u | (rn << 16) | (rt << 12)); }
    void ldrsb(uint32_t rt, uint32_t rn) { buf.emit32(0xE1D000D0u | (rn << 16) | (rt << 12)); }
    void strb(uint32_t rt, uint32_t rn) { buf.emit32(0xE5C00000u | (rn << 16) | (rt << 12)); }
    void ldrh(uint32_t rt, uint32_t rn) { buf.emit32(0xE1D000B0u | (rn << 16) | (rt << 12)); }
    void ldrsh(uint32_t rt, uint32_t rn) { buf.emit32(0xE1D000F0u | (rn << 16) | (rt << 12)); }
    void strh(uint32_t rt, uint32_t rn) { buf.emit32(0xE1C000B0u | (rn << 16) | (rt << 12)); }

    // VFPv3-D16 helpers (s0..s15 encoded as Vn=(s>>1), N=(s&1); d0..d15 as Vn=d, N=0)
    static uint32_t vfp_s_d(uint32_t s) { return ((s & 1u) << 22) | ((s >> 1) << 12); }
    static uint32_t vfp_s_n(uint32_t s) { return ((s >> 1) << 16) | ((s & 1u) << 7); }
    static uint32_t vfp_s_m(uint32_t s) { return ((s & 1u) << 5) | (s >> 1); }

    void vmov_s_from_r(uint32_t sn, uint32_t rt) { buf.emit32(0xEE000A10u | vfp_s_n(sn) | (rt << 12)); }
    void vmov_r_from_s(uint32_t rt, uint32_t sn) { buf.emit32(0xEE100A10u | vfp_s_n(sn) | (rt << 12)); }
    void vmov_d_from_rr(uint32_t dm, uint32_t rt, uint32_t rt2) { buf.emit32(0xEC400B10u | (rt2 << 16) | (rt << 12) | dm); }
    void vmov_rr_from_d(uint32_t rt, uint32_t rt2, uint32_t dm) { buf.emit32(0xEC500B10u | (rt2 << 16) | (rt << 12) | dm); }

    void vadd_f32(uint32_t sd, uint32_t sn, uint32_t sm) { buf.emit32(0xEE300A00u | vfp_s_d(sd) | vfp_s_n(sn) | vfp_s_m(sm)); }
    void vsub_f32(uint32_t sd, uint32_t sn, uint32_t sm) { buf.emit32(0xEE300A40u | vfp_s_d(sd) | vfp_s_n(sn) | vfp_s_m(sm)); }
    void vmul_f32(uint32_t sd, uint32_t sn, uint32_t sm) { buf.emit32(0xEE200A00u | vfp_s_d(sd) | vfp_s_n(sn) | vfp_s_m(sm)); }
    void vdiv_f32(uint32_t sd, uint32_t sn, uint32_t sm) { buf.emit32(0xEE800A00u | vfp_s_d(sd) | vfp_s_n(sn) | vfp_s_m(sm)); }
    void vneg_f32(uint32_t sd, uint32_t sm) { buf.emit32(0xEEB10A40u | vfp_s_d(sd) | vfp_s_m(sm)); }
    void vcmp_f32(uint32_t sd, uint32_t sm) { buf.emit32(0xEEB40A40u | vfp_s_d(sd) | vfp_s_m(sm)); }
    void vcmp_f32_zero(uint32_t sd) { buf.emit32(0xEEB50A40u | vfp_s_d(sd)); }

    void vadd_f64(uint32_t dd, uint32_t dn, uint32_t dm) { buf.emit32(0xEE300B00u | (dd << 12) | (dn << 16) | dm); }
    void vsub_f64(uint32_t dd, uint32_t dn, uint32_t dm) { buf.emit32(0xEE300B40u | (dd << 12) | (dn << 16) | dm); }
    void vmul_f64(uint32_t dd, uint32_t dn, uint32_t dm) { buf.emit32(0xEE200B00u | (dd << 12) | (dn << 16) | dm); }
    void vdiv_f64(uint32_t dd, uint32_t dn, uint32_t dm) { buf.emit32(0xEE800B00u | (dd << 12) | (dn << 16) | dm); }
    void vneg_f64(uint32_t dd, uint32_t dm) { buf.emit32(0xEEB10B40u | (dd << 12) | dm); }
    void vcmp_f64(uint32_t dd, uint32_t dm) { buf.emit32(0xEEB40B40u | (dd << 12) | dm); }
    void vcmp_f64_zero(uint32_t dd) { buf.emit32(0xEEB50B40u | (dd << 12)); }
    void vmrs_apsr() { buf.emit32(0xEEF1FA10u); }

    void vcvt_f64_f32(uint32_t dd, uint32_t sm) { buf.emit32(0xEEB70AC0u | (dd << 12) | vfp_s_m(sm)); }
    void vcvt_f32_f64(uint32_t sd, uint32_t dm) { buf.emit32(0xEEB70BC0u | vfp_s_d(sd) | dm); }
    void vcvt_f32_s32(uint32_t sd, uint32_t sm) { buf.emit32(0xEEB80AC0u | vfp_s_d(sd) | vfp_s_m(sm)); }
    void vcvt_f32_u32(uint32_t sd, uint32_t sm) { buf.emit32(0xEEB80A40u | vfp_s_d(sd) | vfp_s_m(sm)); }
    void vcvt_f64_s32(uint32_t dd, uint32_t sm) { buf.emit32(0xEEB80BC0u | (dd << 12) | vfp_s_m(sm)); }
    void vcvt_f64_u32(uint32_t dd, uint32_t sm) { buf.emit32(0xEEB80B40u | (dd << 12) | vfp_s_m(sm)); }
    void vcvt_s32_f32(uint32_t sd, uint32_t sm) { buf.emit32(0xEEBD0AC0u | vfp_s_d(sd) | vfp_s_m(sm)); }
    void vcvt_u32_f32(uint32_t sd, uint32_t sm) { buf.emit32(0xEEBC0AC0u | vfp_s_d(sd) | vfp_s_m(sm)); }
    void vcvt_s32_f64(uint32_t sd, uint32_t dm) { buf.emit32(0xEEBD0BC0u | vfp_s_d(sd) | dm); }
    void vcvt_u32_f64(uint32_t sd, uint32_t dm) { buf.emit32(0xEEBC0BC0u | vfp_s_d(sd) | dm); }

    // Eval stack helpers (64-bit slots: lo=r0, hi=r1)
    void push_r01() { stmia_wb(R_ESP, (1u<<0)|(1u<<1)); }
    void pop_r01()  { ldmdb_wb(R_ESP, (1u<<0)|(1u<<1)); }
    void pop_r23()  { ldmdb_wb(R_ESP, (1u<<2)|(1u<<3)); }
    void push_i32_r0() { asr_imm(1, 0, 31); push_r01(); }
    void push_u32_r0() { mov_imm8(1, 0); push_r01(); }

    void load_slot_r01(uint32_t slot_idx) {
        uint32_t off = slot_idx * 8u;
        if (off + 4 < 4096u) {
            ldr(0, R_FRAME, static_cast<int32_t>(off));
            ldr(1, R_FRAME, static_cast<int32_t>(off + 4));
        } else {
            add_big(R_IP, R_FRAME, off, 7);
            ldr(0, R_IP, 0);
            ldr(1, R_IP, 4);
        }
    }
    void store_slot_r01(uint32_t slot_idx) {
        uint32_t off = slot_idx * 8u;
        if (off + 4 < 4096u) {
            str(0, R_FRAME, static_cast<int32_t>(off));
            str(1, R_FRAME, static_cast<int32_t>(off + 4));
        } else {
            add_big(R_IP, R_FRAME, off, 7);
            str(0, R_IP, 0);
            str(1, R_IP, 4);
        }
    }
    void load_slot_addr_r0(uint32_t slot_idx) {
        add_big(0, R_FRAME, slot_idx * 8u, R_IP);
    }

    void call_vtable(VtableSlot slot) {
        mov_reg(0, R_CTX);
        ldr(R_IP, R_CTX, static_cast<int32_t>(ctx_offset(Arch::Arm32, CtxSlot::Vtable)));
        ldr(R_IP, R_IP, static_cast<int32_t>(vtable_offset(Arch::Arm32, slot)));
        blx(R_IP);
    }

    void call_math(MathOpKind op, uint32_t n_args) {
        sub_big(R_ESP, R_ESP, n_args * 8u);
        mov_imm32(1, static_cast<uint32_t>(op));
        mov_reg(2, R_ESP);
        call_vtable(VtableSlot::MathOp);
        push_r01();
    }
};

struct BranchFixup32 {
    uint32_t patch_off = 0;
    int32_t target_il = -1; // -1 => epilogue
    Cond32 cond = AL;
};

SlotType top_type(const CilInsn& in, size_t from_top = 0, SlotType fallback = SlotType::I32) {
    if (in.stack_before.size() <= from_top) return fallback;
    SlotType t = in.stack_before[in.stack_before.size() - 1 - from_top];
    return t == SlotType::Unknown ? fallback : t;
}

bool is_float_type(SlotType t) { return t == SlotType::F32 || t == SlotType::F64; }
// On ARM32, Ptr/ByRef are 32-bit; only I64 is 64-bit integer.
bool is_i64_type(SlotType t) { return t == SlotType::I64; }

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

CompiledMethod compile_method_arm32(const ClrAssembly& asm_info,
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
    cm.frame_size = (cm.argc + cm.nlocals + cm.max_stack + 4u) * 8u; // always 8-byte aligned

    Asm32 a;
    // Prologue
    a.push_regs(SAVE_MASK_PUSH);
    a.mov_reg(R_FP, R_SP);
    a.mov_reg(R_CTX, 0); // r4 = ctx
    a.mov_reg(8, 1);     // r8 = incoming args ptr
    a.sub_big(R_SP, R_SP, cm.frame_size);
    a.mov_reg(R_FRAME, R_SP); // r5 = args & locals base
    a.add_big(R_ESP, R_FRAME, (cm.argc + cm.nlocals) * 8u); // r6 = eval stack base

    for (uint32_t i = 0; i < cm.argc; ++i) {
        a.ldr(0, 8, static_cast<int32_t>(i * 8u));
        a.ldr(1, 8, static_cast<int32_t>(i * 8u + 4u));
        a.store_slot_r01(i);
    }
    a.mov_imm8(0, 0);
    a.mov_imm8(1, 0);
    for (uint32_t i = 0; i < cm.nlocals; ++i) {
        a.store_slot_r01(cm.argc + i);
    }

    std::unordered_map<uint32_t, uint32_t> il_to_nat;
    std::vector<BranchFixup32> fixups;

    auto emit_br = [&](Cond32 c, int32_t target_il) {
        fixups.push_back(BranchFixup32{a.pc(), target_il, c});
        a.b(c, 0);
    };

    // Pop (lhs, rhs) into (d0, d1) or (s0, s1)
    auto pop_fp_pair = [&](SlotType ta, SlotType tb, bool& is_f64) {
        is_f64 = (ta == SlotType::F64 || tb == SlotType::F64);
        a.pop_r23(); // rhs
        a.pop_r01(); // lhs
        if (is_f64) {
            if (ta == SlotType::F32) { a.vmov_s_from_r(4, 0); a.vcvt_f64_f32(0, 4); }
            else { a.vmov_d_from_rr(0, 0, 1); }
            if (tb == SlotType::F32) { a.vmov_s_from_r(5, 2); a.vcvt_f64_f32(1, 5); }
            else { a.vmov_d_from_rr(1, 2, 3); }
        } else {
            a.vmov_s_from_r(0, 0);
            a.vmov_s_from_r(1, 2);
        }
    };

    // Emit a 64-bit comparison of (r0:r1) vs (r2:r3), leaving r0 = 1 if cond holds else 0.
    auto emit_cmp64_set = [&](uint32_t kind) {
        // kind: 0:eq 1:ge 2:gt 3:le 4:lt 5:ne.un 6:ge.un 7:gt.un 8:le.un 9:lt.un
        a.mov_imm8(7, 0);
        if (kind == 0) { // eq
            a.eor_reg(0, 0, 2);
            a.eor_reg(1, 1, 3);
            a.orr_reg(0, 0, 1, true);
            a.mov_imm8(7, 1, EQ);
        } else if (kind == 5) { // ne
            a.eor_reg(0, 0, 2);
            a.eor_reg(1, 1, 3);
            a.orr_reg(0, 0, 1, true);
            a.mov_imm8(7, 1, NE);
        } else {
            bool is_signed = (kind <= 4);
            // Compare high words first; if equal compare low words unsigned.
            a.cmp_reg(1, 3);
            uint32_t b_hi_ne = a.pc();
            a.b(NE, 0);
            // High words equal -> unsigned compare low words
            a.cmp_reg(0, 2);
            Cond32 lo_c = EQ;
            if (kind == 1 || kind == 6) lo_c = HS;
            else if (kind == 2 || kind == 7) lo_c = HI;
            else if (kind == 3 || kind == 8) lo_c = LS;
            else if (kind == 4 || kind == 9) lo_c = LO;
            a.mov_imm8(7, 1, lo_c);
            uint32_t b_done = a.pc();
            a.b(AL, 0);
            // High words differ
            int32_t d1 = static_cast<int32_t>(a.pc() - b_hi_ne - 8) >> 2;
            a.buf.patch32(b_hi_ne, (static_cast<uint32_t>(NE) << 28) | 0x0A000000u | (static_cast<uint32_t>(d1) & 0x00FFFFFFu));
            Cond32 hi_c = EQ;
            if (kind == 1 || kind == 6 || kind == 2 || kind == 7) hi_c = is_signed ? GT : HI;
            else hi_c = is_signed ? LT : LO;
            a.mov_imm8(7, 1, hi_c);
            int32_t d2 = static_cast<int32_t>(a.pc() - b_done - 8) >> 2;
            a.buf.patch32(b_done, (static_cast<uint32_t>(AL) << 28) | 0x0A000000u | (static_cast<uint32_t>(d2) & 0x00FFFFFFu));
        }
        a.mov_reg(0, 7);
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
            case 0x00: case 0x01: a.nop(); break;
            case 0xFE12: case 0xFE13: case 0xFE14: case 0xFE16: case 0xFE1E: break;

            // Args & locals
            case 0x02: case 0x03: case 0x04: case 0x05:
            case 0x0E: case 0xFE09: {
                uint32_t idx = static_cast<uint32_t>(in.imm_i64);
                a.load_slot_r01(idx);
                if (idx < cm.arg_types.size() && cm.arg_types[idx] == SlotType::I32) {
                    a.push_i32_r0();
                } else {
                    a.push_r01();
                }
                break;
            }
            case 0x0F: case 0xFE0A:
                a.load_slot_addr_r0(static_cast<uint32_t>(in.imm_i64));
                a.push_u32_r0();
                break;
            case 0x10: case 0xFE0B:
                a.pop_r01();
                a.store_slot_r01(static_cast<uint32_t>(in.imm_i64));
                break;
            case 0x06: case 0x07: case 0x08: case 0x09:
            case 0x11: case 0xFE0C:
                a.load_slot_r01(cm.argc + static_cast<uint32_t>(in.imm_i64));
                a.push_r01();
                break;
            case 0x12: case 0xFE0D:
                a.load_slot_addr_r0(cm.argc + static_cast<uint32_t>(in.imm_i64));
                a.push_u32_r0();
                break;
            case 0x0A: case 0x0B: case 0x0C: case 0x0D:
            case 0x13: case 0xFE0E:
                a.pop_r01();
                a.store_slot_r01(cm.argc + static_cast<uint32_t>(in.imm_i64));
                break;

            // Constants
            case 0x14: a.mov_imm8(0, 0); a.push_u32_r0(); break;
            case 0x15: case 0x16: case 0x17: case 0x18: case 0x19:
            case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E:
            case 0x1F: case 0x20:
                a.mov_imm32(0, static_cast<uint32_t>(in.imm_i64));
                a.push_i32_r0();
                break;
            case 0x22:
                a.mov_imm32(0, static_cast<uint32_t>(in.imm_i64));
                a.push_u32_r0();
                break;
            case 0x21: case 0x23: {
                uint64_t v = static_cast<uint64_t>(in.imm_i64);
                a.mov_imm32(0, static_cast<uint32_t>(v & 0xFFFFFFFFull));
                a.mov_imm32(1, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFull));
                a.push_r01();
                break;
            }

            // Stack ops
            case 0x25: // dup
                a.ldr(0, R_ESP, -8);
                a.ldr(1, R_ESP, -4);
                a.push_r01();
                break;
            case 0x26:
                a.sub_imm8(R_ESP, R_ESP, 8);
                break;

            // Return
            case 0x2A:
                if (cm.return_type != SlotType::Void) {
                    a.pop_r01();
                    if (cm.return_type == SlotType::I32) a.asr_imm(1, 0, 31);
                } else {
                    a.mov_imm8(0, 0);
                    a.mov_imm8(1, 0);
                }
                emit_br(AL, -1);
                break;

            case 0x2B: case 0x38:
                emit_br(AL, in.branch_target);
                break;
            case 0xDD: case 0xDE:
                a.add_big(R_ESP, R_FRAME, (cm.argc + cm.nlocals) * 8u);
                emit_br(AL, in.branch_target);
                break;

            // Unary branches
            case 0x2C: case 0x39: case 0x2D: case 0x3A: {
                bool is_true = (op == 0x2D || op == 0x3A);
                SlotType t = top_type(in, 0);
                a.pop_r01();
                if (t == SlotType::F32) {
                    a.vmov_s_from_r(0, 0);
                    a.vcmp_f32_zero(0);
                    a.vmrs_apsr();
                } else if (t == SlotType::F64) {
                    a.vmov_d_from_rr(0, 0, 1);
                    a.vcmp_f64_zero(0);
                    a.vmrs_apsr();
                } else if (is_i64_type(t)) {
                    a.orr_reg(0, 0, 1, true);
                } else {
                    a.cmp_imm8(0, 0);
                }
                emit_br(is_true ? NE : EQ, in.branch_target);
                break;
            }

            // Binary conditional branches
            case 0x2E: case 0x2F: case 0x30: case 0x31: case 0x32:
            case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
            case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
            case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: {
                uint32_t kind = (op <= 0x37) ? (op - 0x2E) : (op - 0x3B);
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                if (is_float_type(ta) || is_float_type(tb)) {
                    bool is_d = false;
                    pop_fp_pair(ta, tb, is_d);
                    if (is_d) a.vcmp_f64(0, 1); else a.vcmp_f32(0, 1);
                    a.vmrs_apsr();
                    static constexpr Cond32 kFpCond[10] = {EQ, GE, GT, LS, MI, NE, HS, HI, LE, LT};
                    emit_br(kFpCond[kind], in.branch_target);
                } else if (is_i64_type(ta) || is_i64_type(tb)) {
                    a.pop_r23(); a.pop_r01();
                    emit_cmp64_set(kind);
                    a.cmp_imm8(0, 0);
                    emit_br(NE, in.branch_target);
                } else {
                    a.pop_r23(); a.pop_r01();
                    a.cmp_reg(0, 2);
                    static constexpr Cond32 kIntCond[10] = {EQ, GE, GT, LE, LT, NE, HS, HI, LS, LO};
                    emit_br(kIntCond[kind], in.branch_target);
                }
                break;
            }

            // switch
            case 0x45: {
                uint32_t count = static_cast<uint32_t>(in.switch_targets.size());
                a.pop_r01();
                a.mov_imm32(1, count);
                a.cmp_reg(0, 1);
                uint32_t skip_off = a.pc();
                a.b(HS, 0);
                // In A32, reading PC gives current_addr + 8, so the `nop` sits at +4 and table[0] at +8.
                a.add_reg_lsl2(R_PC, R_PC, 0);
                a.nop();
                for (int32_t tgt : in.switch_targets) {
                    emit_br(AL, tgt);
                }
                int32_t d = static_cast<int32_t>(a.pc() - skip_off - 8) >> 2;
                a.buf.patch32(skip_off, (static_cast<uint32_t>(HS) << 28) | 0x0A000000u | (static_cast<uint32_t>(d) & 0x00FFFFFFu));
                break;
            }

            // Indirect loads
            case 0x46: a.pop_r01(); a.ldrsb(0, 0); a.push_i32_r0(); break;
            case 0x47: a.pop_r01(); a.ldrb(0, 0); a.push_u32_r0(); break;
            case 0x48: a.pop_r01(); a.ldrsh(0, 0); a.push_i32_r0(); break;
            case 0x49: a.pop_r01(); a.ldrh(0, 0); a.push_u32_r0(); break;
            case 0x4A: a.pop_r01(); a.ldr(0, 0, 0); a.push_i32_r0(); break;
            case 0x4B: case 0x4D: case 0x4E: case 0x50:
                a.pop_r01(); a.ldr(0, 0, 0); a.push_u32_r0(); break;
            case 0x4C: case 0x4F:
                a.pop_r23(); a.ldr(0, 2, 0); a.ldr(1, 2, 4); a.push_r01(); break;

            // Indirect stores (addr, val)
            case 0x51: case 0x54: case 0x56: case 0xDF:
                a.pop_r01(); a.pop_r23(); a.str(0, 2, 0); break;
            case 0x52: a.pop_r01(); a.pop_r23(); a.strb(0, 2); break;
            case 0x53: a.pop_r01(); a.pop_r23(); a.strh(0, 2); break;
            case 0x55: case 0x57:
                a.pop_r01(); a.pop_r23(); a.str(0, 2, 0); a.str(1, 2, 4); break;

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
                            a.vmov_rr_from_d(0, 1, 0); a.push_r01();
                            a.vmov_rr_from_d(0, 1, 1); a.push_r01();
                        }
                        a.call_math(is_d ? MathOpKind::F64Rem : MathOpKind::F32Rem, 2);
                    } else {
                        bool is_d = false;
                        pop_fp_pair(ta, tb, is_d);
                        if (is_d) {
                            if (op == 0x58) a.vadd_f64(0, 0, 1);
                            else if (op == 0x59) a.vsub_f64(0, 0, 1);
                            else if (op == 0x5A) a.vmul_f64(0, 0, 1);
                            else if (op == 0x5B) a.vdiv_f64(0, 0, 1);
                            a.vmov_rr_from_d(0, 1, 0);
                            a.push_r01();
                        } else {
                            if (op == 0x58) a.vadd_f32(0, 0, 1);
                            else if (op == 0x59) a.vsub_f32(0, 0, 1);
                            else if (op == 0x5A) a.vmul_f32(0, 0, 1);
                            else if (op == 0x5B) a.vdiv_f32(0, 0, 1);
                            a.vmov_r_from_s(0, 0);
                            a.push_u32_r0();
                        }
                    }
                } else if (is_i64_type(ta) || is_i64_type(tb)) {
                    if (op == 0x5B) {
                        a.call_math(MathOpKind::I64SDiv, 2);
                    } else if (op == 0x5D) {
                        a.call_math(MathOpKind::I64SRem, 2);
                    } else {
                        a.pop_r23(); a.pop_r01();
                        if (op == 0x58 || op == 0xD6 || op == 0xD7) {
                            a.add_reg(0, 0, 2, true);
                            a.adc_reg(1, 1, 3);
                        } else if (op == 0x59 || op == 0xDA || op == 0xDB) {
                            a.sub_reg(0, 0, 2, true);
                            a.sbc_reg(1, 1, 3);
                        } else { // mul: r7:r8 = r0*r2; r8 += r0*r3 + r1*r2
                            a.umull_reg(7, 8, 0, 2);
                            a.mla_reg(8, 0, 3, 8);
                            a.mla_reg(8, 1, 2, 8);
                            a.mov_reg(0, 7);
                            a.mov_reg(1, 8);
                        }
                        a.push_r01();
                    }
                } else {
                    // Use portable math helpers for ARMv7-A div/rem (IDIV is optional on Cortex-A9).
                    if (op == 0x5B) {
                        a.call_math(MathOpKind::I32SDiv, 2);
                    } else if (op == 0x5D) {
                        a.call_math(MathOpKind::I32SRem, 2);
                    } else {
                        a.pop_r23(); a.pop_r01();
                        if (op == 0x58 || op == 0xD6 || op == 0xD7) a.add_reg(0, 0, 2);
                        else if (op == 0x59 || op == 0xDA || op == 0xDB) a.sub_reg(0, 0, 2);
                        else a.mul_reg(0, 0, 2);
                        a.push_i32_r0();
                    }
                }
                break;
            }
            case 0x5C: case 0x5E: {
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                if (is_i64_type(ta) || is_i64_type(tb)) {
                    a.call_math(op == 0x5C ? MathOpKind::I64UDiv : MathOpKind::I64URem, 2);
                } else {
                    a.call_math(op == 0x5C ? MathOpKind::I32UDiv : MathOpKind::I32URem, 2);
                }
                break;
            }

            // Bitwise & shifts
            case 0x5F: case 0x60: case 0x61: {
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                bool is64 = is_i64_type(ta) || is_i64_type(tb);
                a.pop_r23(); a.pop_r01();
                if (op == 0x5F) { a.and_reg(0, 0, 2); if (is64) a.and_reg(1, 1, 3); }
                else if (op == 0x60) { a.orr_reg(0, 0, 2); if (is64) a.orr_reg(1, 1, 3); }
                else { a.eor_reg(0, 0, 2); if (is64) a.eor_reg(1, 1, 3); }
                if (is64) a.push_r01(); else a.push_i32_r0();
                break;
            }
            case 0x62: case 0x63: case 0x64: {
                SlotType tv = top_type(in, 1);
                if (is_i64_type(tv)) {
                    MathOpKind mk = (op == 0x62) ? MathOpKind::I64Shl
                                                 : (op == 0x63 ? MathOpKind::I64Shr : MathOpKind::I64ShrUn);
                    a.call_math(mk, 2);
                } else {
                    a.pop_r23(); a.pop_r01();
                    a.and_imm8(2, 2, 31);
                    if (op == 0x62) a.lsl_reg(0, 0, 2);
                    else if (op == 0x63) a.asr_reg(0, 0, 2);
                    else a.lsr_reg(0, 0, 2);
                    a.push_i32_r0();
                }
                break;
            }
            case 0x65: { // neg
                SlotType tv = top_type(in, 0);
                a.pop_r01();
                if (tv == SlotType::F32) {
                    a.vmov_s_from_r(0, 0); a.vneg_f32(0, 0); a.vmov_r_from_s(0, 0); a.push_u32_r0();
                } else if (tv == SlotType::F64) {
                    a.vmov_d_from_rr(0, 0, 1); a.vneg_f64(0, 0); a.vmov_rr_from_d(0, 1, 0); a.push_r01();
                } else if (is_i64_type(tv)) {
                    a.rsb_imm8(0, 0, 0, true);
                    a.rsc_imm8(1, 1, 0);
                    a.push_r01();
                } else {
                    a.rsb_imm8(0, 0, 0);
                    a.push_i32_r0();
                }
                break;
            }
            case 0x66: { // not
                SlotType tv = top_type(in, 0);
                a.pop_r01();
                a.mvn_reg(0, 0);
                if (is_i64_type(tv)) { a.mvn_reg(1, 1); a.push_r01(); }
                else a.push_i32_r0();
                break;
            }

            // Conversions
            case 0x67: case 0xB3: case 0x68: case 0xB5:
            case 0x69: case 0xB7: case 0x6A: case 0xB9:
            case 0xD2: case 0xB4: case 0xD1: case 0xB6:
            case 0x6D: case 0xB8: case 0x6E: case 0xBA:
            case 0xD3: case 0xD4: case 0xE0: case 0xD5: {
                SlotType src = top_type(in, 0);
                bool dst_64 = (op == 0x6A || op == 0xB9 || op == 0x6E || op == 0xBA);
                bool dst_u = (op == 0xD2 || op == 0xB4 || op == 0xD1 || op == 0xB6 ||
                              op == 0x6D || op == 0xB8 || op == 0x6E || op == 0xBA ||
                              op == 0xE0 || op == 0xD5);
                if ((src == SlotType::F32 || src == SlotType::F64) && dst_64) {
                    MathOpKind mk = (src == SlotType::F32)
                                        ? (dst_u ? MathOpKind::F32ToU64 : MathOpKind::F32ToI64)
                                        : (dst_u ? MathOpKind::F64ToU64 : MathOpKind::F64ToI64);
                    a.call_math(mk, 1);
                    break;
                }
                a.pop_r01();
                if (src == SlotType::F32) {
                    a.vmov_s_from_r(0, 0);
                    if (dst_u) a.vcvt_u32_f32(0, 0); else a.vcvt_s32_f32(0, 0);
                    a.vmov_r_from_s(0, 0);
                } else if (src == SlotType::F64) {
                    a.vmov_d_from_rr(0, 0, 1);
                    if (dst_u) a.vcvt_u32_f64(0, 0); else a.vcvt_s32_f64(0, 0);
                    a.vmov_r_from_s(0, 0);
                }
                if (op == 0x67 || op == 0xB3) { a.sxtb(0, 0); a.push_i32_r0(); }
                else if (op == 0x68 || op == 0xB5) { a.sxth(0, 0); a.push_i32_r0(); }
                else if (op == 0x69 || op == 0xB7 || op == 0xD3 || op == 0xD4) { a.push_i32_r0(); }
                else if (op == 0xD2 || op == 0xB4) { a.uxtb(0, 0); a.push_u32_r0(); }
                else if (op == 0xD1 || op == 0xB6) { a.uxth(0, 0); a.push_u32_r0(); }
                else if (op == 0x6D || op == 0xB8 || op == 0xE0 || op == 0xD5) { a.push_u32_r0(); }
                else if (op == 0x6A || op == 0xB9) {
                    if (src == SlotType::I32) a.push_i32_r0();
                    else if (src == SlotType::Ptr || src == SlotType::ByRef) a.push_u32_r0();
                    else a.push_r01();
                } else { // conv.u8
                    if (!is_i64_type(src)) a.push_u32_r0();
                    else a.push_r01();
                }
                break;
            }
            case 0x6B: case 0x6C: case 0x76: {
                SlotType src = top_type(in, 0);
                bool d_out = (op != 0x6B);
                bool is_un = (op == 0x76);
                if (is_i64_type(src)) {
                    MathOpKind mk = d_out ? (is_un ? MathOpKind::U64ToF64 : MathOpKind::I64ToF64)
                                          : (is_un ? MathOpKind::U64ToF32 : MathOpKind::I64ToF32);
                    a.call_math(mk, 1);
                    break;
                }
                a.pop_r01();
                if (src == SlotType::F32) {
                    if (d_out) { a.vmov_s_from_r(0, 0); a.vcvt_f64_f32(0, 0); a.vmov_rr_from_d(0, 1, 0); a.push_r01(); }
                    else a.push_u32_r0();
                } else if (src == SlotType::F64) {
                    if (!d_out) { a.vmov_d_from_rr(0, 0, 1); a.vcvt_f32_f64(0, 0); a.vmov_r_from_s(0, 0); a.push_u32_r0(); }
                    else a.push_r01();
                } else {
                    a.vmov_s_from_r(0, 0);
                    if (d_out) {
                        if (is_un) a.vcvt_f64_u32(0, 0); else a.vcvt_f64_s32(0, 0);
                        a.vmov_rr_from_d(0, 1, 0);
                        a.push_r01();
                    } else {
                        if (is_un) a.vcvt_f32_u32(0, 0); else a.vcvt_f32_s32(0, 0);
                        a.vmov_r_from_s(0, 0);
                        a.push_u32_r0();
                    }
                }
                break;
            }

            // Comparisons
            case 0xFE01: case 0xFE02: case 0xFE03: case 0xFE04: case 0xFE05: {
                uint32_t kind = op - 0xFE01;
                SlotType tb = top_type(in, 0);
                SlotType ta = top_type(in, 1);
                if (is_float_type(ta) || is_float_type(tb)) {
                    bool is_d = false;
                    pop_fp_pair(ta, tb, is_d);
                    if (is_d) a.vcmp_f64(0, 1); else a.vcmp_f32(0, 1);
                    a.vmrs_apsr();
                    static constexpr Cond32 kFp[5] = {EQ, GT, HI, MI, LT};
                    a.mov_imm8(0, 0);
                    a.mov_imm8(0, 1, kFp[kind]);
                } else if (is_i64_type(ta) || is_i64_type(tb)) {
                    a.pop_r23(); a.pop_r01();
                    static constexpr uint32_t kMap[5] = {0, 2, 7, 4, 9};
                    emit_cmp64_set(kMap[kind]);
                } else {
                    a.pop_r23(); a.pop_r01();
                    a.cmp_reg(0, 2);
                    static constexpr Cond32 kInt[5] = {EQ, GT, HI, LT, LO};
                    a.mov_imm8(0, 0);
                    a.mov_imm8(0, 1, kInt[kind]);
                }
                a.push_u32_r0();
                break;
            }

            // ldstr
            case 0x72: {
                uint32_t idx = pool.intern_string(asm_info.read_user_string(in.token));
                a.mov_imm32(1, idx);
                a.call_vtable(VtableSlot::GetUserString);
                a.push_r01();
                break;
            }

            // Fields
            case 0x7B: case 0x7C: case 0x7D: {
                uint32_t fs_idx = pool.add_field_site(make_field_site(asm_info, in.token, false));
                if (op == 0x7D) {
                    a.sub_imm8(R_ESP, R_ESP, 16);
                    a.mov_imm32(1, fs_idx);
                    a.mov_reg(2, R_ESP);
                    a.call_vtable(VtableSlot::StoreField);
                } else {
                    a.sub_imm8(R_ESP, R_ESP, 8);
                    a.mov_imm32(1, fs_idx);
                    a.mov_reg(2, R_ESP);
                    a.call_vtable(op == 0x7B ? VtableSlot::LoadField : VtableSlot::LoadFieldAddr);
                    a.push_r01();
                }
                break;
            }
            case 0x7E: case 0x7F: case 0x80: {
                uint32_t fs_idx = pool.add_field_site(make_field_site(asm_info, in.token, true));
                if (op == 0x80) {
                    a.sub_imm8(R_ESP, R_ESP, 8);
                    a.mov_imm32(1, fs_idx);
                    a.mov_reg(2, R_ESP);
                    a.call_vtable(VtableSlot::StoreStatic);
                } else {
                    a.mov_imm32(1, fs_idx);
                    a.call_vtable(op == 0x7E ? VtableSlot::LoadStatic : VtableSlot::LoadStaticAddr);
                    a.push_r01();
                }
                break;
            }

            // Calls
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

                if (cs.argc > 0) a.sub_big(R_ESP, R_ESP, cs.argc * 8u);
                if (opts.link_sibling_calls && cs.is_internal) {
                    a.mov_reg(0, R_CTX);
                    a.mov_reg(1, R_ESP);
                    cm.sibling_fixups.push_back(SiblingCallFixup{a.pc(), cs.internal_method_index});
                    a.bl(0);
                } else {
                    uint32_t cs_idx = pool.add_call_site(cs);
                    a.mov_imm32(1, cs_idx);
                    a.mov_reg(2, R_ESP);
                    a.mov_imm32(3, cs.argc);
                    a.call_vtable(VtableSlot::InvokeMethod);
                }
                if (cs.has_return) {
                    if (cs.return_type == SlotType::I32) a.push_i32_r0();
                    else a.push_r01();
                }
                break;
            }

            // Arrays
            case 0x8D: {
                uint32_t ts_idx = pool.add_type_site(TypeSiteDesc{in.token, asm_info.describe_token(in.token)});
                a.pop_r23(); // length in r2
                a.mov_imm32(1, ts_idx);
                a.call_vtable(VtableSlot::NewArray);
                a.push_r01();
                break;
            }
            case 0x8E: {
                a.sub_imm8(R_ESP, R_ESP, 8);
                a.mov_reg(1, R_ESP);
                a.call_vtable(VtableSlot::LoadLength);
                a.push_i32_r0();
                break;
            }
            case 0x8F: {
                uint32_t ts_idx = pool.add_type_site(TypeSiteDesc{in.token, asm_info.describe_token(in.token)});
                a.sub_imm8(R_ESP, R_ESP, 16);
                a.mov_imm32(1, ts_idx);
                a.mov_reg(2, R_ESP);
                a.call_vtable(VtableSlot::LoadElemAddr);
                a.push_r01();
                break;
            }
            case 0x90: case 0x91: case 0x92: case 0x93: case 0x94:
            case 0x95: case 0x96: case 0x97: case 0x98: case 0x99: case 0x9A: case 0xA3: {
                static constexpr ElemKind kKinds[11] = {
                    ElemKind::I1, ElemKind::U1, ElemKind::I2, ElemKind::U2, ElemKind::I4,
                    ElemKind::U4, ElemKind::I8, ElemKind::I, ElemKind::R4, ElemKind::R8, ElemKind::Ref
                };
                ElemKind ek = (op == 0xA3) ? ElemKind::Any : kKinds[op - 0x90];
                a.sub_imm8(R_ESP, R_ESP, 16);
                a.mov_imm32(1, static_cast<uint32_t>(ek));
                a.mov_reg(2, R_ESP);
                a.call_vtable(VtableSlot::LoadElem);
                a.push_r01();
                break;
            }
            case 0x9B: case 0x9C: case 0x9D: case 0x9E: case 0x9F:
            case 0xA0: case 0xA1: case 0xA2: case 0xA4: {
                static constexpr ElemKind kKinds[8] = {
                    ElemKind::I, ElemKind::I1, ElemKind::I2, ElemKind::I4,
                    ElemKind::I8, ElemKind::R4, ElemKind::R8, ElemKind::Ref
                };
                ElemKind ek = (op == 0xA4) ? ElemKind::Any : kKinds[op - 0x9B];
                a.sub_imm8(R_ESP, R_ESP, 24);
                a.mov_imm32(1, static_cast<uint32_t>(ek));
                a.mov_reg(2, R_ESP);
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

                if (pops > 0) a.sub_imm8(R_ESP, R_ESP, static_cast<uint8_t>(pops * 8u));
                a.mov_imm32(1, static_cast<uint32_t>(tk));
                a.mov_imm32(2, ts_idx);
                a.mov_reg(3, R_ESP);
                a.call_vtable(VtableSlot::TypeOp);
                if (pushes) a.push_r01();
                break;
            }

            case 0x7A: case 0xFE1A: {
                if (op == 0x7A) a.sub_imm8(R_ESP, R_ESP, 8);
                a.mov_imm32(1, op == 0xFE1A ? 1u : 0u);
                a.mov_reg(2, R_ESP);
                a.call_vtable(VtableSlot::ThrowEx);
                a.mov_imm8(0, 0);
                a.mov_imm8(1, 0);
                emit_br(AL, -1);
                break;
            }

            default: {
                handled = false;
                cm.has_unsupported_opcodes = true;
                cm.diagnostics.push_back(Diagnostic{
                    DiagSeverity::Warning, in.offset, cm.full_name,
                    "Unsupported CIL opcode '" + in.mnemonic + "' replaced with runtime trap"
                });
                if (opts.strict_opcodes) return cm;
                a.mov_imm32(1, method_index);
                a.mov_imm32(2, in.offset);
                a.mov_imm32(3, op);
                a.call_vtable(VtableSlot::Unimplemented);
                break;
            }
        }
        if (handled) ++cm.supported_il_count;
    }

    // Epilogue
    uint32_t epilogue_pc = a.pc();
    a.mov_reg(R_SP, R_FP);
    a.pop_regs(SAVE_MASK_POP);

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
        int32_t delta = static_cast<int32_t>(tgt_pc) - static_cast<int32_t>(fx.patch_off) - 8;
        a.buf.patch32(fx.patch_off,
                      (static_cast<uint32_t>(fx.cond) << 28) | 0x0A000000u |
                      (static_cast<uint32_t>(delta >> 2) & 0x00FFFFFFu));
    }

    cm.code = a.buf.take();
    cm.compiled = true;
    return cm;
}

bool patch_arm32_bl(std::vector<uint8_t>& text_blob, uint32_t fixup_offset, uint32_t target_offset) {
    if (fixup_offset + 4 > text_blob.size() || (fixup_offset & 3u) != 0 || (target_offset & 3u) != 0) {
        return false;
    }
    int64_t delta = static_cast<int64_t>(target_offset) - static_cast<int64_t>(fixup_offset) - 8;
    if (delta < -(1ll << 25) || delta >= (1ll << 25)) return false;
    uint32_t word = 0xEB000000u | (static_cast<uint32_t>(delta >> 2) & 0x00FFFFFFu);
    text_blob[fixup_offset + 0] = static_cast<uint8_t>(word & 0xFFu);
    text_blob[fixup_offset + 1] = static_cast<uint8_t>((word >> 8) & 0xFFu);
    text_blob[fixup_offset + 2] = static_cast<uint8_t>((word >> 16) & 0xFFu);
    text_blob[fixup_offset + 3] = static_cast<uint8_t>((word >> 24) & 0xFFu);
    return true;
}

void emit_native_thunk_arm32(CompiledMethod& method) {
    if (!method.compiled || method.argc > 4) return;
    // Android armeabi-v7a softfp ABI: 32-bit args in r0..r3, 64-bit args in even pairs (r0:r1, r2:r3).
    Asm32 a;
    uint32_t args_bytes = std::max(1u, method.argc) * 8u; // 8-byte aligned
    a.push_regs((1u<<4)|(1u<<14)); // {r4, lr} = 8 bytes (8-byte aligned)
    a.mov_reg(4, R_SP);
    a.sub_big(R_SP, R_SP, args_bytes);

    uint32_t reg = 0;
    for (uint32_t i = 0; i < method.argc && reg < 4; ++i) {
        SlotType t = method.arg_types[i];
        bool is64 = (t == SlotType::I64 || t == SlotType::F64);
        if (is64) {
            if (reg & 1u) ++reg;
            if (reg + 1 >= 4) break;
            a.str(reg, R_SP, static_cast<int32_t>(i * 8u));
            a.str(reg + 1, R_SP, static_cast<int32_t>(i * 8u + 4u));
            reg += 2;
        } else {
            a.str(reg, R_SP, static_cast<int32_t>(i * 8u));
            if (t == SlotType::I32) {
                a.asr_imm(R_IP, reg, 31);
                a.str(R_IP, R_SP, static_cast<int32_t>(i * 8u + 4u));
            } else {
                a.mov_imm8(R_IP, 0);
                a.str(R_IP, R_SP, static_cast<int32_t>(i * 8u + 4u));
            }
            ++reg;
        }
    }

    uint32_t ldr_ctx_off = a.pc();
    a.ldr(0, R_PC, 0);
    a.mov_reg(1, R_SP);
    uint32_t ldr_fn_off = a.pc();
    a.ldr(R_IP, R_PC, 0);
    a.blx(R_IP);

    // Return value already in r0 (or r0:r1 for 64-bit / double) under softfp.
    a.mov_reg(R_SP, 4);
    a.pop_regs((1u<<4)|(1u<<15)); // {r4, pc}

    uint32_t ctx_lit_off = a.pc();
    a.buf.emit32(0);
    uint32_t fn_lit_off = a.pc();
    a.buf.emit32(0);

    auto patch_ldr_pc = [&](uint32_t insn_off, uint32_t lit_off, uint32_t rt) {
        uint32_t d = lit_off - (insn_off + 8u);
        a.buf.patch32(insn_off, 0xE59F0000u | (rt << 12) | (d & 0xFFFu));
    };
    patch_ldr_pc(ldr_ctx_off, ctx_lit_off, 0);
    patch_ldr_pc(ldr_fn_off, fn_lit_off, R_IP);

    method.thunk_relocs.clear();
    method.thunk_relocs.push_back(ThunkReloc{ctx_lit_off, ThunkReloc::Kind::VmContextPtr});
    method.thunk_relocs.push_back(ThunkReloc{fn_lit_off, ThunkReloc::Kind::CanonicalBodyPtr});
    method.thunk_code = a.buf.take();
}

} // namespace dartloader
