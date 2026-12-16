#include "dartloader/cil_decoder.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace dartloader {

namespace {

inline uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t rd64(const uint8_t* p) {
    return static_cast<uint64_t>(rd32(p)) | (static_cast<uint64_t>(rd32(p + 4)) << 32);
}

SlotType merge_slot(SlotType a, SlotType b) {
    if (a == b) return a;
    if (a == SlotType::Unknown) return b;
    if (b == SlotType::Unknown) return a;
    if ((a == SlotType::F32 && b == SlotType::F64) || (a == SlotType::F64 && b == SlotType::F32)) return SlotType::F64;
    if ((a == SlotType::Ptr || b == SlotType::Ptr) && (a == SlotType::I32 || b == SlotType::I32 || a == SlotType::I64 || b == SlotType::I64)) {
        return SlotType::Ptr;
    }
    if (a == SlotType::ByRef || b == SlotType::ByRef) return SlotType::ByRef;
    return a;
}

SlotType binary_result_type(SlotType a, SlotType b) {
    if (a == SlotType::F64 || b == SlotType::F64) return SlotType::F64;
    if (a == SlotType::F32 || b == SlotType::F32) return SlotType::F32;
    if (a == SlotType::ByRef || b == SlotType::ByRef) return SlotType::ByRef;
    if (a == SlotType::Ptr || b == SlotType::Ptr) return SlotType::Ptr;
    if (a == SlotType::I64 || b == SlotType::I64) return SlotType::I64;
    return SlotType::I32;
}

SlotType pop_or(std::vector<SlotType>& st, SlotType fallback = SlotType::I32) {
    if (st.empty()) return fallback;
    SlotType t = st.back();
    st.pop_back();
    return t;
}

bool is_unconditional_term(uint16_t op) {
    return op == 0x2A || op == 0x2B || op == 0x38 || op == 0x7A || op == 0xFE1A ||
           op == 0xDC || op == 0xDD || op == 0xDE || op == 0xFE11;
}

void simulate_insn(const ClrAssembly& a, const MethodDefInfo& m, const CilInsn& in, std::vector<SlotType>& st) {
    uint16_t op = in.opcode;
    switch (op) {
        case 0x00: break; // nop
        case 0x01: break; // break
        case 0x02: case 0x03: case 0x04: case 0x05:
            st.push_back(m.sig.arg_slot(static_cast<uint32_t>(op - 0x02))); break;
        case 0x06: case 0x07: case 0x08: case 0x09: {
            uint32_t idx = op - 0x06;
            st.push_back(idx < m.locals.size() ? m.locals[idx].slot : SlotType::I32);
            break;
        }
        case 0x0A: case 0x0B: case 0x0C: case 0x0D: pop_or(st); break; // stloc.0..3
        case 0x0E: case 0xFE09:
            st.push_back(m.sig.arg_slot(static_cast<uint32_t>(in.imm_i64))); break;
        case 0x0F: case 0xFE0A:
            st.push_back(SlotType::ByRef); break; // ldarga
        case 0x10: case 0xFE0B: pop_or(st); break; // starg
        case 0x11: case 0xFE0C: {
            uint32_t idx = static_cast<uint32_t>(in.imm_i64);
            st.push_back(idx < m.locals.size() ? m.locals[idx].slot : SlotType::I32);
            break;
        }
        case 0x12: case 0xFE0D: st.push_back(SlotType::ByRef); break; // ldloca
        case 0x13: case 0xFE0E: pop_or(st); break; // stloc
        case 0x14: st.push_back(SlotType::Ptr); break; // ldnull
        case 0x15: case 0x16: case 0x17: case 0x18: case 0x19:
        case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E:
        case 0x1F: case 0x20:
            st.push_back(SlotType::I32); break;
        case 0x21: st.push_back(SlotType::I64); break;
        case 0x22: st.push_back(SlotType::F32); break;
        case 0x23: st.push_back(SlotType::F64); break;
        case 0x25: { // dup
            SlotType t = st.empty() ? SlotType::I32 : st.back();
            st.push_back(t);
            break;
        }
        case 0x26: pop_or(st); break; // pop
        case 0x2A: st.clear(); break; // ret
        case 0x2B: case 0x38: break; // br / br.s
        case 0x2C: case 0x2D: case 0x39: case 0x3A: case 0x45:
            pop_or(st); break; // brfalse/brtrue/switch
        case 0x2E: case 0x2F: case 0x30: case 0x31: case 0x32:
        case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
        case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
        case 0x40: case 0x41: case 0x42: case 0x43: case 0x44:
            pop_or(st); pop_or(st); break;
        case 0x28: case 0x6F: case 0x73: { // call, callvirt, newobj
            uint32_t argc = 0;
            SlotType ret = SlotType::Void;
            if (auto* md = a.find_method_by_token(in.token)) {
                argc = md->sig.total_arg_count();
                if (op == 0x73 && md->sig.has_this && argc > 0) --argc;
                ret = (op == 0x73) ? SlotType::Ptr : md->sig.return_type.slot;
            } else if (auto* mr = a.find_member_ref_by_token(in.token)) {
                argc = mr->method_sig.total_arg_count();
                if (op == 0x73 && mr->method_sig.has_this && argc > 0) --argc;
                ret = (op == 0x73) ? SlotType::Ptr : mr->method_sig.return_type.slot;
            }
            for (uint32_t i = 0; i < argc; ++i) pop_or(st);
            if (ret != SlotType::Void && ret != SlotType::Unknown) st.push_back(ret);
            break;
        }
        case 0x46: case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B:
            pop_or(st); st.push_back(SlotType::I32); break;
        case 0x4C: pop_or(st); st.push_back(SlotType::I64); break;
        case 0x4D: pop_or(st); st.push_back(SlotType::Ptr); break;
        case 0x4E: pop_or(st); st.push_back(SlotType::F32); break;
        case 0x4F: pop_or(st); st.push_back(SlotType::F64); break;
        case 0x50: pop_or(st); st.push_back(SlotType::Ptr); break;
        case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
            pop_or(st); pop_or(st); break;
        case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E:
        case 0x5F: case 0x60: case 0x61:
        case 0xD6: case 0xD7: case 0xD8: case 0xD9: case 0xDA: case 0xDB: {
            SlotType b = pop_or(st);
            SlotType aa = pop_or(st);
            st.push_back(binary_result_type(aa, b));
            break;
        }
        case 0x62: case 0x63: case 0x64: { // shl, shr, shr.un
            pop_or(st);
            SlotType v = pop_or(st);
            st.push_back(v);
            break;
        }
        case 0x65: case 0x66: { // neg, not
            SlotType v = pop_or(st);
            st.push_back(v);
            break;
        }
        case 0x67: case 0x68: case 0x69: case 0x6D: case 0xD2: case 0xD1:
        case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7: case 0xB8:
        case 0x82: case 0x83: case 0x84: case 0x85:
            pop_or(st); st.push_back(SlotType::I32); break;
        case 0x6A: case 0x6E: case 0xB9: case 0xBA: case 0x86: case 0x87:
            pop_or(st); st.push_back(SlotType::I64); break;
        case 0xD3: case 0xD4: case 0xD5: case 0xE0:
            pop_or(st); st.push_back(SlotType::Ptr); break;
        case 0xDF: pop_or(st); pop_or(st); break; // stind.i
        case 0x6B: pop_or(st); st.push_back(SlotType::F32); break;
        case 0x6C: case 0x76: pop_or(st); st.push_back(SlotType::F64); break;
        case 0x70: case 0x81: pop_or(st); pop_or(st); break; // cpobj, stobj
        case 0x71: pop_or(st); st.push_back(SlotType::I64); break; // ldobj
        case 0x72: st.push_back(SlotType::Ptr); break; // ldstr
        case 0x74: case 0x75: pop_or(st); st.push_back(SlotType::Ptr); break; // castclass, isinst
        case 0x79: pop_or(st); st.push_back(SlotType::ByRef); break; // unbox
        case 0xA5: pop_or(st); st.push_back(SlotType::I64); break; // unbox.any
        case 0x8C: pop_or(st); st.push_back(SlotType::Ptr); break; // box
        case 0x7A: case 0xFE1A: st.clear(); break; // throw / rethrow
        case 0x7B: { // ldfld
            pop_or(st);
            SlotType ft = SlotType::I64;
            if (auto* f = a.find_field_by_token(in.token)) ft = f->type.slot;
            else if (auto* mr = a.find_member_ref_by_token(in.token)) ft = mr->field_type.slot;
            st.push_back(ft == SlotType::Unknown ? SlotType::I64 : ft);
            break;
        }
        case 0x7C: pop_or(st); st.push_back(SlotType::ByRef); break; // ldflda
        case 0x7D: pop_or(st); pop_or(st); break; // stfld
        case 0x7E: { // ldsfld
            SlotType ft = SlotType::I64;
            if (auto* f = a.find_field_by_token(in.token)) ft = f->type.slot;
            else if (auto* mr = a.find_member_ref_by_token(in.token)) ft = mr->field_type.slot;
            st.push_back(ft == SlotType::Unknown ? SlotType::I64 : ft);
            break;
        }
        case 0x7F: st.push_back(SlotType::ByRef); break; // ldsflda
        case 0x80: pop_or(st); break; // stsfld
        case 0x8D: pop_or(st); st.push_back(SlotType::Ptr); break; // newarr
        case 0x8E: pop_or(st); st.push_back(SlotType::I32); break; // ldlen
        case 0x8F: pop_or(st); pop_or(st); st.push_back(SlotType::ByRef); break; // ldelema
        case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95:
            pop_or(st); pop_or(st); st.push_back(SlotType::I32); break;
        case 0x96: pop_or(st); pop_or(st); st.push_back(SlotType::I64); break;
        case 0x97: case 0x9A: case 0xA3:
            pop_or(st); pop_or(st); st.push_back(SlotType::Ptr); break;
        case 0x98: pop_or(st); pop_or(st); st.push_back(SlotType::F32); break;
        case 0x99: pop_or(st); pop_or(st); st.push_back(SlotType::F64); break;
        case 0x9B: case 0x9C: case 0x9D: case 0x9E: case 0x9F:
        case 0xA0: case 0xA1: case 0xA2: case 0xA4:
            pop_or(st); pop_or(st); pop_or(st); break;
        case 0xD0: st.push_back(SlotType::Ptr); break; // ldtoken
        case 0xDD: case 0xDE: st.clear(); break; // leave / leave.s
        case 0xFE01: case 0xFE02: case 0xFE03: case 0xFE04: case 0xFE05:
            pop_or(st); pop_or(st); st.push_back(SlotType::I32); break;
        case 0xFE06: st.push_back(SlotType::Ptr); break; // ldftn
        case 0xFE07: pop_or(st); st.push_back(SlotType::Ptr); break; // ldvirtftn
        case 0xFE15: pop_or(st); break; // initobj
        case 0xFE1C: st.push_back(SlotType::I32); break; // sizeof
        default: break;
    }
}

} // namespace

DecodedMethod decode_cil_method(const ClrAssembly& asm_info, const MethodDefInfo& method) {
    DecodedMethod out;
    if (!method.has_body) {
        out.ok = true;
        return out;
    }
    const auto& il = method.il_bytes;
    size_t pos = 0;

    auto need = [&](size_t n) -> bool { return pos + n <= il.size(); };

    while (pos < il.size()) {
        CilInsn in;
        in.offset = static_cast<uint32_t>(pos);
        uint8_t b = il[pos++];
        uint16_t op = b;
        if (b == 0xFEu) {
            if (!need(1)) {
                out.error = "Truncated 0xFE prefixed CIL opcode at IL_" + std::to_string(in.offset);
                return out;
            }
            op = static_cast<uint16_t>(0xFE00u | il[pos++]);
        }
        in.opcode = op;

        auto br_s = [&](const char* nm) -> bool {
            in.mnemonic = nm;
            if (!need(1)) return false;
            int8_t rel = static_cast<int8_t>(il[pos++]);
            in.imm_i64 = rel;
            in.branch_target = static_cast<int32_t>(pos) + rel;
            return true;
        };
        auto br_l = [&](const char* nm) -> bool {
            in.mnemonic = nm;
            if (!need(4)) return false;
            int32_t rel = static_cast<int32_t>(rd32(il.data() + pos));
            pos += 4;
            in.imm_i64 = rel;
            in.branch_target = static_cast<int32_t>(pos) + rel;
            return true;
        };
        auto tok = [&](const char* nm) -> bool {
            in.mnemonic = nm;
            if (!need(4)) return false;
            in.token = rd32(il.data() + pos);
            pos += 4;
            return true;
        };
        auto u8 = [&](const char* nm) -> bool {
            in.mnemonic = nm;
            if (!need(1)) return false;
            in.imm_i64 = il[pos++];
            return true;
        };
        auto u16 = [&](const char* nm) -> bool {
            in.mnemonic = nm;
            if (!need(2)) return false;
            in.imm_i64 = rd16(il.data() + pos);
            pos += 2;
            return true;
        };

        bool ok = true;
        switch (op) {
            case 0x00: in.mnemonic = "nop"; break;
            case 0x01: in.mnemonic = "break"; break;
            case 0x02: in.mnemonic = "ldarg.0"; in.imm_i64 = 0; break;
            case 0x03: in.mnemonic = "ldarg.1"; in.imm_i64 = 1; break;
            case 0x04: in.mnemonic = "ldarg.2"; in.imm_i64 = 2; break;
            case 0x05: in.mnemonic = "ldarg.3"; in.imm_i64 = 3; break;
            case 0x06: in.mnemonic = "ldloc.0"; in.imm_i64 = 0; break;
            case 0x07: in.mnemonic = "ldloc.1"; in.imm_i64 = 1; break;
            case 0x08: in.mnemonic = "ldloc.2"; in.imm_i64 = 2; break;
            case 0x09: in.mnemonic = "ldloc.3"; in.imm_i64 = 3; break;
            case 0x0A: in.mnemonic = "stloc.0"; in.imm_i64 = 0; break;
            case 0x0B: in.mnemonic = "stloc.1"; in.imm_i64 = 1; break;
            case 0x0C: in.mnemonic = "stloc.2"; in.imm_i64 = 2; break;
            case 0x0D: in.mnemonic = "stloc.3"; in.imm_i64 = 3; break;
            case 0x0E: ok = u8("ldarg.s"); break;
            case 0x0F: ok = u8("ldarga.s"); break;
            case 0x10: ok = u8("starg.s"); break;
            case 0x11: ok = u8("ldloc.s"); break;
            case 0x12: ok = u8("ldloca.s"); break;
            case 0x13: ok = u8("stloc.s"); break;
            case 0x14: in.mnemonic = "ldnull"; break;
            case 0x15: in.mnemonic = "ldc.i4.m1"; in.imm_i64 = -1; break;
            case 0x16: in.mnemonic = "ldc.i4.0"; in.imm_i64 = 0; break;
            case 0x17: in.mnemonic = "ldc.i4.1"; in.imm_i64 = 1; break;
            case 0x18: in.mnemonic = "ldc.i4.2"; in.imm_i64 = 2; break;
            case 0x19: in.mnemonic = "ldc.i4.3"; in.imm_i64 = 3; break;
            case 0x1A: in.mnemonic = "ldc.i4.4"; in.imm_i64 = 4; break;
            case 0x1B: in.mnemonic = "ldc.i4.5"; in.imm_i64 = 5; break;
            case 0x1C: in.mnemonic = "ldc.i4.6"; in.imm_i64 = 6; break;
            case 0x1D: in.mnemonic = "ldc.i4.7"; in.imm_i64 = 7; break;
            case 0x1E: in.mnemonic = "ldc.i4.8"; in.imm_i64 = 8; break;
            case 0x1F:
                in.mnemonic = "ldc.i4.s";
                ok = need(1);
                if (ok) in.imm_i64 = static_cast<int8_t>(il[pos++]);
                break;
            case 0x20:
                in.mnemonic = "ldc.i4";
                ok = need(4);
                if (ok) { in.imm_i64 = static_cast<int32_t>(rd32(il.data() + pos)); pos += 4; }
                break;
            case 0x21:
                in.mnemonic = "ldc.i8";
                ok = need(8);
                if (ok) { in.imm_i64 = static_cast<int64_t>(rd64(il.data() + pos)); pos += 8; }
                break;
            case 0x22:
                in.mnemonic = "ldc.r4";
                ok = need(4);
                if (ok) {
                    uint32_t bits = rd32(il.data() + pos);
                    std::memcpy(&in.imm_f32, &bits, 4);
                    in.imm_i64 = bits;
                    pos += 4;
                }
                break;
            case 0x23:
                in.mnemonic = "ldc.r8";
                ok = need(8);
                if (ok) {
                    uint64_t bits = rd64(il.data() + pos);
                    std::memcpy(&in.imm_f64, &bits, 8);
                    in.imm_i64 = static_cast<int64_t>(bits);
                    pos += 8;
                }
                break;
            case 0x25: in.mnemonic = "dup"; break;
            case 0x26: in.mnemonic = "pop"; break;
            case 0x27: ok = tok("jmp"); break;
            case 0x28: ok = tok("call"); break;
            case 0x29: ok = tok("calli"); break;
            case 0x2A: in.mnemonic = "ret"; break;
            case 0x2B: ok = br_s("br.s"); break;
            case 0x2C: ok = br_s("brfalse.s"); break;
            case 0x2D: ok = br_s("brtrue.s"); break;
            case 0x2E: ok = br_s("beq.s"); break;
            case 0x2F: ok = br_s("bge.s"); break;
            case 0x30: ok = br_s("bgt.s"); break;
            case 0x31: ok = br_s("ble.s"); break;
            case 0x32: ok = br_s("blt.s"); break;
            case 0x33: ok = br_s("bne.un.s"); break;
            case 0x34: ok = br_s("bge.un.s"); break;
            case 0x35: ok = br_s("bgt.un.s"); break;
            case 0x36: ok = br_s("ble.un.s"); break;
            case 0x37: ok = br_s("blt.un.s"); break;
            case 0x38: ok = br_l("br"); break;
            case 0x39: ok = br_l("brfalse"); break;
            case 0x3A: ok = br_l("brtrue"); break;
            case 0x3B: ok = br_l("beq"); break;
            case 0x3C: ok = br_l("bge"); break;
            case 0x3D: ok = br_l("bgt"); break;
            case 0x3E: ok = br_l("ble"); break;
            case 0x3F: ok = br_l("blt"); break;
            case 0x40: ok = br_l("bne.un"); break;
            case 0x41: ok = br_l("bge.un"); break;
            case 0x42: ok = br_l("bgt.un"); break;
            case 0x43: ok = br_l("ble.un"); break;
            case 0x44: ok = br_l("blt.un"); break;
            case 0x45: {
                in.mnemonic = "switch";
                ok = need(4);
                if (ok) {
                    uint32_t count = rd32(il.data() + pos);
                    pos += 4;
                    if (count > 4096 || !need(static_cast<size_t>(count) * 4)) {
                        ok = false;
                    } else {
                        int32_t base_next = static_cast<int32_t>(pos + count * 4);
                        in.switch_targets.reserve(count);
                        for (uint32_t i = 0; i < count; ++i) {
                            int32_t rel = static_cast<int32_t>(rd32(il.data() + pos));
                            pos += 4;
                            in.switch_targets.push_back(base_next + rel);
                        }
                    }
                }
                break;
            }
            case 0x46: in.mnemonic = "ldind.i1"; break;
            case 0x47: in.mnemonic = "ldind.u1"; break;
            case 0x48: in.mnemonic = "ldind.i2"; break;
            case 0x49: in.mnemonic = "ldind.u2"; break;
            case 0x4A: in.mnemonic = "ldind.i4"; break;
            case 0x4B: in.mnemonic = "ldind.u4"; break;
            case 0x4C: in.mnemonic = "ldind.i8"; break;
            case 0x4D: in.mnemonic = "ldind.i"; break;
            case 0x4E: in.mnemonic = "ldind.r4"; break;
            case 0x4F: in.mnemonic = "ldind.r8"; break;
            case 0x50: in.mnemonic = "ldind.ref"; break;
            case 0x51: in.mnemonic = "stind.ref"; break;
            case 0x52: in.mnemonic = "stind.i1"; break;
            case 0x53: in.mnemonic = "stind.i2"; break;
            case 0x54: in.mnemonic = "stind.i4"; break;
            case 0x55: in.mnemonic = "stind.i8"; break;
            case 0x56: in.mnemonic = "stind.r4"; break;
            case 0x57: in.mnemonic = "stind.r8"; break;
            case 0x58: in.mnemonic = "add"; break;
            case 0x59: in.mnemonic = "sub"; break;
            case 0x5A: in.mnemonic = "mul"; break;
            case 0x5B: in.mnemonic = "div"; break;
            case 0x5C: in.mnemonic = "div.un"; break;
            case 0x5D: in.mnemonic = "rem"; break;
            case 0x5E: in.mnemonic = "rem.un"; break;
            case 0x5F: in.mnemonic = "and"; break;
            case 0x60: in.mnemonic = "or"; break;
            case 0x61: in.mnemonic = "xor"; break;
            case 0x62: in.mnemonic = "shl"; break;
            case 0x63: in.mnemonic = "shr"; break;
            case 0x64: in.mnemonic = "shr.un"; break;
            case 0x65: in.mnemonic = "neg"; break;
            case 0x66: in.mnemonic = "not"; break;
            case 0x67: in.mnemonic = "conv.i1"; break;
            case 0x68: in.mnemonic = "conv.i2"; break;
            case 0x69: in.mnemonic = "conv.i4"; break;
            case 0x6A: in.mnemonic = "conv.i8"; break;
            case 0x6B: in.mnemonic = "conv.r4"; break;
            case 0x6C: in.mnemonic = "conv.r8"; break;
            case 0x6D: in.mnemonic = "conv.u4"; break;
            case 0x6E: in.mnemonic = "conv.u8"; break;
            case 0x6F: ok = tok("callvirt"); break;
            case 0x70: ok = tok("cpobj"); break;
            case 0x71: ok = tok("ldobj"); break;
            case 0x72: ok = tok("ldstr"); break;
            case 0x73: ok = tok("newobj"); break;
            case 0x74: ok = tok("castclass"); break;
            case 0x75: ok = tok("isinst"); break;
            case 0x76: in.mnemonic = "conv.r.un"; break;
            case 0x79: ok = tok("unbox"); break;
            case 0x7A: in.mnemonic = "throw"; break;
            case 0x7B: ok = tok("ldfld"); break;
            case 0x7C: ok = tok("ldflda"); break;
            case 0x7D: ok = tok("stfld"); break;
            case 0x7E: ok = tok("ldsfld"); break;
            case 0x7F: ok = tok("ldsflda"); break;
            case 0x80: ok = tok("stsfld"); break;
            case 0x81: ok = tok("stobj"); break;
            case 0x8C: ok = tok("box"); break;
            case 0x8D: ok = tok("newarr"); break;
            case 0x8E: in.mnemonic = "ldlen"; break;
            case 0x8F: ok = tok("ldelema"); break;
            case 0x90: in.mnemonic = "ldelem.i1"; break;
            case 0x91: in.mnemonic = "ldelem.u1"; break;
            case 0x92: in.mnemonic = "ldelem.i2"; break;
            case 0x93: in.mnemonic = "ldelem.u2"; break;
            case 0x94: in.mnemonic = "ldelem.i4"; break;
            case 0x95: in.mnemonic = "ldelem.u4"; break;
            case 0x96: in.mnemonic = "ldelem.i8"; break;
            case 0x97: in.mnemonic = "ldelem.i"; break;
            case 0x98: in.mnemonic = "ldelem.r4"; break;
            case 0x99: in.mnemonic = "ldelem.r8"; break;
            case 0x9A: in.mnemonic = "ldelem.ref"; break;
            case 0x9B: in.mnemonic = "stelem.i"; break;
            case 0x9C: in.mnemonic = "stelem.i1"; break;
            case 0x9D: in.mnemonic = "stelem.i2"; break;
            case 0x9E: in.mnemonic = "stelem.i4"; break;
            case 0x9F: in.mnemonic = "stelem.i8"; break;
            case 0xA0: in.mnemonic = "stelem.r4"; break;
            case 0xA1: in.mnemonic = "stelem.r8"; break;
            case 0xA2: in.mnemonic = "stelem.ref"; break;
            case 0xA3: ok = tok("ldelem"); break;
            case 0xA4: ok = tok("stelem"); break;
            case 0xA5: ok = tok("unbox.any"); break;
            case 0xB3: in.mnemonic = "conv.ovf.i1"; break;
            case 0xB4: in.mnemonic = "conv.ovf.u1"; break;
            case 0xB5: in.mnemonic = "conv.ovf.i2"; break;
            case 0xB6: in.mnemonic = "conv.ovf.u2"; break;
            case 0xB7: in.mnemonic = "conv.ovf.i4"; break;
            case 0xB8: in.mnemonic = "conv.ovf.u4"; break;
            case 0xB9: in.mnemonic = "conv.ovf.i8"; break;
            case 0xBA: in.mnemonic = "conv.ovf.u8"; break;
            case 0xD0: ok = tok("ldtoken"); break;
            case 0xD1: in.mnemonic = "conv.u2"; break;
            case 0xD2: in.mnemonic = "conv.u1"; break;
            case 0xD3: in.mnemonic = "conv.i"; break;
            case 0xD4: in.mnemonic = "conv.ovf.i"; break;
            case 0xD5: in.mnemonic = "conv.ovf.u"; break;
            case 0xD6: in.mnemonic = "add.ovf"; break;
            case 0xD7: in.mnemonic = "add.ovf.un"; break;
            case 0xD8: in.mnemonic = "mul.ovf"; break;
            case 0xD9: in.mnemonic = "mul.ovf.un"; break;
            case 0xDA: in.mnemonic = "sub.ovf"; break;
            case 0xDB: in.mnemonic = "sub.ovf.un"; break;
            case 0xDC: in.mnemonic = "endfinally"; break;
            case 0xDD: ok = br_l("leave"); break;
            case 0xDE: ok = br_s("leave.s"); break;
            case 0xDF: in.mnemonic = "stind.i"; break;
            case 0xE0: in.mnemonic = "conv.u"; break;
            case 0xFE01: in.mnemonic = "ceq"; break;
            case 0xFE02: in.mnemonic = "cgt"; break;
            case 0xFE03: in.mnemonic = "cgt.un"; break;
            case 0xFE04: in.mnemonic = "clt"; break;
            case 0xFE05: in.mnemonic = "clt.un"; break;
            case 0xFE06: ok = tok("ldftn"); break;
            case 0xFE07: ok = tok("ldvirtftn"); break;
            case 0xFE09: ok = u16("ldarg"); break;
            case 0xFE0A: ok = u16("ldarga"); break;
            case 0xFE0B: ok = u16("starg"); break;
            case 0xFE0C: ok = u16("ldloc"); break;
            case 0xFE0D: ok = u16("ldloca"); break;
            case 0xFE0E: ok = u16("stloc"); break;
            case 0xFE0F: in.mnemonic = "localloc"; break;
            case 0xFE11: in.mnemonic = "endfilter"; break;
            case 0xFE12: ok = u8("unaligned."); break;
            case 0xFE13: in.mnemonic = "volatile."; break;
            case 0xFE14: in.mnemonic = "tail."; break;
            case 0xFE15: ok = tok("initobj"); break;
            case 0xFE16: ok = tok("constrained."); break;
            case 0xFE17: in.mnemonic = "cpblk"; break;
            case 0xFE18: in.mnemonic = "initblk"; break;
            case 0xFE1A: in.mnemonic = "rethrow"; break;
            case 0xFE1C: ok = tok("sizeof"); break;
            case 0xFE1D: in.mnemonic = "refanytype"; break;
            case 0xFE1E: in.mnemonic = "readonly."; break;
            default: {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "unknown_0x%04X", op);
                in.mnemonic = buf;
                break;
            }
        }
        if (!ok) {
            out.error = "Truncated operand for " + in.mnemonic + " at IL_" + std::to_string(in.offset);
            return out;
        }
        in.length = static_cast<uint32_t>(pos - in.offset);
        out.insns.push_back(std::move(in));
    }

    // Build offset -> instruction index map and collect branch targets.
    std::unordered_map<uint32_t, size_t> off_to_idx;
    std::unordered_set<uint32_t> targets;
    for (size_t i = 0; i < out.insns.size(); ++i) {
        off_to_idx[out.insns[i].offset] = i;
        if (out.insns[i].branch_target >= 0) {
            targets.insert(static_cast<uint32_t>(out.insns[i].branch_target));
        }
        for (int32_t t : out.insns[i].switch_targets) {
            if (t >= 0) targets.insert(static_cast<uint32_t>(t));
        }
    }
    out.branch_target_offsets.assign(targets.begin(), targets.end());
    std::sort(out.branch_target_offsets.begin(), out.branch_target_offsets.end());

    // Forward dataflow pass for operand stack typing.
    if (!out.insns.empty()) {
        std::queue<size_t> wl;
        out.insns[0].reachable = true;
        wl.push(0);
        for (const auto& eh : method.eh_clauses) {
            if (auto it = off_to_idx.find(eh.handler_offset); it != off_to_idx.end()) {
                if (!out.insns[it->second].reachable) {
                    out.insns[it->second].reachable = true;
                    if (eh.flags == 0) out.insns[it->second].stack_before = {SlotType::Ptr};
                    wl.push(it->second);
                }
            }
        }

        auto propagate = [&](size_t next_idx, const std::vector<SlotType>& state) {
            if (next_idx >= out.insns.size()) return;
            auto& dst = out.insns[next_idx];
            if (!dst.reachable) {
                dst.reachable = true;
                dst.stack_before = state;
                wl.push(next_idx);
            } else {
                bool changed = false;
                size_t n = std::min(dst.stack_before.size(), state.size());
                for (size_t k = 0; k < n; ++k) {
                    SlotType m = merge_slot(dst.stack_before[k], state[k]);
                    if (m != dst.stack_before[k]) {
                        dst.stack_before[k] = m;
                        changed = true;
                    }
                }
                if (changed) wl.push(next_idx);
            }
        };

        while (!wl.empty()) {
            size_t i = wl.front();
            wl.pop();
            const auto& in = out.insns[i];
            std::vector<SlotType> after = in.stack_before;
            if (after.size() > out.max_observed_stack) {
                out.max_observed_stack = static_cast<uint32_t>(after.size());
            }
            simulate_insn(asm_info, method, in, after);
            if (after.size() > out.max_observed_stack) {
                out.max_observed_stack = static_cast<uint32_t>(after.size());
            }
            if (in.branch_target >= 0) {
                auto it = off_to_idx.find(static_cast<uint32_t>(in.branch_target));
                if (it != off_to_idx.end()) propagate(it->second, after);
            }
            for (int32_t t : in.switch_targets) {
                if (t >= 0) {
                    auto it = off_to_idx.find(static_cast<uint32_t>(t));
                    if (it != off_to_idx.end()) propagate(it->second, after);
                }
            }
            if (!is_unconditional_term(in.opcode) && i + 1 < out.insns.size()) {
                propagate(i + 1, after);
            }
        }
    }

    out.ok = true;
    return out;
}

std::string format_cil_insn(const ClrAssembly& asm_info, const CilInsn& insn) {
    char prefix[32];
    std::snprintf(prefix, sizeof(prefix), "IL_%04X: %s", insn.offset, insn.mnemonic.c_str());
    std::string s = prefix;
    if (insn.token != 0) {
        s += " ";
        s += asm_info.describe_token(insn.token);
    } else if (insn.branch_target >= 0) {
        char tb[24];
        std::snprintf(tb, sizeof(tb), " IL_%04X", static_cast<unsigned>(insn.branch_target));
        s += tb;
    } else if (!insn.switch_targets.empty()) {
        s += " (";
        for (size_t i = 0; i < insn.switch_targets.size(); ++i) {
            if (i > 0) s += ", ";
            char tb[16];
            std::snprintf(tb, sizeof(tb), "IL_%04X", static_cast<unsigned>(insn.switch_targets[i]));
            s += tb;
        }
        s += ")";
    } else if (insn.opcode == 0x22) {
        char fb[32];
        std::snprintf(fb, sizeof(fb), " %gf", insn.imm_f32);
        s += fb;
    } else if (insn.opcode == 0x23) {
        char db[40];
        std::snprintf(db, sizeof(db), " %g", insn.imm_f64);
        s += db;
    } else if (insn.opcode == 0x1F || insn.opcode == 0x20 || insn.opcode == 0x21 ||
               (insn.opcode >= 0x0E && insn.opcode <= 0x13) ||
               (insn.opcode >= 0xFE09 && insn.opcode <= 0xFE0E)) {
        s += " " + std::to_string(insn.imm_i64);
    }
    return s;
}

} // namespace dartloader
