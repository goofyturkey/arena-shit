#include "dartloader/disasm.hpp"

#include <cstdio>

namespace dartloader {

namespace {

const char* kCond[16] = {
    "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc",
    "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"
};

std::string xreg(uint32_t r, bool sf, bool sp_ok = false) {
    if (r == 31) return sp_ok ? (sf ? "sp" : "wsp") : (sf ? "xzr" : "wzr");
    char b[8];
    std::snprintf(b, sizeof(b), "%c%u", sf ? 'x' : 'w', r);
    return b;
}

std::string rreg(uint32_t r) {
    if (r == 12) return "ip";
    if (r == 13) return "sp";
    if (r == 14) return "lr";
    if (r == 15) return "pc";
    char b[8];
    std::snprintf(b, sizeof(b), "r%u", r);
    return b;
}

int32_t sext(uint32_t v, int bits) {
    uint32_t m = 1u << (bits - 1);
    return static_cast<int32_t>((v ^ m) - m);
}

std::string fmt_reglist(uint16_t mask) {
    std::string s = "{";
    bool first = true;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((mask >> i) & 1u) {
            if (!first) s += ", ";
            s += rreg(i);
            first = false;
        }
    }
    s += "}";
    return s;
}

} // namespace

std::string disassemble_arm64_insn(uint32_t w, uint64_t pc) {
    char buf[128];
    if (w == 0xD503201Fu) return "nop";
    if (w == 0xD65F03C0u) return "ret";

    if ((w & 0xFFFFFC1Fu) == 0xD63F0000u) {
        std::snprintf(buf, sizeof(buf), "blr x%u", (w >> 5) & 31u);
        return buf;
    }
    if ((w & 0xFFFFFC1Fu) == 0xD61F0000u) {
        std::snprintf(buf, sizeof(buf), "br x%u", (w >> 5) & 31u);
        return buf;
    }
    if ((w & 0xFC000000u) == 0x14000000u || (w & 0xFC000000u) == 0x94000000u) {
        int32_t off = sext(w & 0x03FFFFFFu, 26) * 4;
        std::snprintf(buf, sizeof(buf), "%s 0x%llx", (w >> 31) ? "bl" : "b",
                      static_cast<unsigned long long>(static_cast<int64_t>(pc) + off));
        return buf;
    }
    if ((w & 0xFF000010u) == 0x54000000u) {
        int32_t off = sext((w >> 5) & 0x7FFFFu, 19) * 4;
        std::snprintf(buf, sizeof(buf), "b.%s 0x%llx", kCond[w & 0xFu],
                      static_cast<unsigned long long>(static_cast<int64_t>(pc) + off));
        return buf;
    }
    if ((w & 0x7E000000u) == 0x34000000u) {
        bool sf = (w >> 31) != 0;
        bool nz = ((w >> 24) & 1u) != 0;
        int32_t off = sext((w >> 5) & 0x7FFFFu, 19) * 4;
        std::snprintf(buf, sizeof(buf), "%s %s, 0x%llx", nz ? "cbnz" : "cbz",
                      xreg(w & 31u, sf).c_str(),
                      static_cast<unsigned long long>(static_cast<int64_t>(pc) + off));
        return buf;
    }
    if ((w & 0xFF000000u) == 0x58000000u) {
        int32_t off = sext((w >> 5) & 0x7FFFFu, 19) * 4;
        std::snprintf(buf, sizeof(buf), "ldr x%u, 0x%llx", w & 31u,
                      static_cast<unsigned long long>(static_cast<int64_t>(pc) + off));
        return buf;
    }
    if ((w & 0x9F000000u) == 0x10000000u) {
        uint32_t imm = (((w >> 5) & 0x7FFFFu) << 2) | ((w >> 29) & 3u);
        int32_t off = sext(imm, 21);
        std::snprintf(buf, sizeof(buf), "adr x%u, 0x%llx", w & 31u,
                      static_cast<unsigned long long>(static_cast<int64_t>(pc) + off));
        return buf;
    }
    if ((w & 0xFFC00000u) == 0xA9800000u || (w & 0xFFC00000u) == 0xA9000000u ||
        (w & 0xFFC00000u) == 0xA8C00000u || (w & 0xFFC00000u) == 0xA9400000u) {
        bool is_ld = ((w >> 22) & 1u) != 0;
        uint32_t mode = (w >> 23) & 3u;
        int32_t imm = sext((w >> 15) & 0x7Fu, 7) * 8;
        auto r1 = xreg(w & 31u, true);
        auto r2 = xreg((w >> 10) & 31u, true);
        auto rn = xreg((w >> 5) & 31u, true, true);
        if (mode == 3) std::snprintf(buf, sizeof(buf), "%s %s, %s, [%s, #%d]!", is_ld ? "ldp" : "stp", r1.c_str(), r2.c_str(), rn.c_str(), imm);
        else if (mode == 1) std::snprintf(buf, sizeof(buf), "%s %s, %s, [%s], #%d", is_ld ? "ldp" : "stp", r1.c_str(), r2.c_str(), rn.c_str(), imm);
        else std::snprintf(buf, sizeof(buf), "%s %s, %s, [%s, #%d]", is_ld ? "ldp" : "stp", r1.c_str(), r2.c_str(), rn.c_str(), imm);
        return buf;
    }
    if ((w & 0xFFE00C00u) == 0xF8000400u) {
        int32_t imm = sext((w >> 12) & 0x1FFu, 9);
        std::snprintf(buf, sizeof(buf), "str %s, [%s], #%d", xreg(w & 31u, true).c_str(), xreg((w >> 5) & 31u, true, true).c_str(), imm);
        return buf;
    }
    if ((w & 0xFFE00C00u) == 0xF8400C00u) {
        int32_t imm = sext((w >> 12) & 0x1FFu, 9);
        std::snprintf(buf, sizeof(buf), "ldr %s, [%s, #%d]!", xreg(w & 31u, true).c_str(), xreg((w >> 5) & 31u, true, true).c_str(), imm);
        return buf;
    }
    if ((w & 0xFFE00C00u) == 0xF8400000u) {
        int32_t imm = sext((w >> 12) & 0x1FFu, 9);
        std::snprintf(buf, sizeof(buf), "ldur %s, [%s, #%d]", xreg(w & 31u, true).c_str(), xreg((w >> 5) & 31u, true, true).c_str(), imm);
        return buf;
    }
    if ((w & 0xFFC00000u) == 0xF9400000u || (w & 0xFFC00000u) == 0xF9000000u) {
        bool ld = ((w >> 22) & 1u) != 0;
        uint32_t imm = ((w >> 10) & 0xFFFu) * 8u;
        std::snprintf(buf, sizeof(buf), "%s %s, [%s, #%u]", ld ? "ldr" : "str",
                      xreg(w & 31u, true).c_str(), xreg((w >> 5) & 31u, true, true).c_str(), imm);
        return buf;
    }
    if ((w & 0x1F800000u) == 0x12800000u) {
        bool sf = (w >> 31) != 0;
        uint32_t opc = (w >> 29) & 3u;
        uint32_t hw = (w >> 21) & 3u;
        uint32_t imm = (w >> 5) & 0xFFFFu;
        const char* mn = (opc == 0) ? "movn" : (opc == 2 ? "movz" : "movk");
        if (hw == 0) std::snprintf(buf, sizeof(buf), "%s %s, #0x%x", mn, xreg(w & 31u, sf).c_str(), imm);
        else std::snprintf(buf, sizeof(buf), "%s %s, #0x%x, lsl #%u", mn, xreg(w & 31u, sf).c_str(), imm, hw * 16u);
        return buf;
    }
    if ((w & 0x1F000000u) == 0x11000000u) {
        bool sf = (w >> 31) != 0;
        bool sub = ((w >> 30) & 1u) != 0;
        bool s = ((w >> 29) & 1u) != 0;
        uint32_t imm = (w >> 10) & 0xFFFu;
        uint32_t rd = w & 31u, rn = (w >> 5) & 31u;
        if (sub && s && rd == 31) {
            std::snprintf(buf, sizeof(buf), "cmp %s, #%u", xreg(rn, sf, true).c_str(), imm);
        } else if (!sub && !s && imm == 0 && (rd == 31 || rn == 31)) {
            std::snprintf(buf, sizeof(buf), "mov %s, %s", xreg(rd, sf, true).c_str(), xreg(rn, sf, true).c_str());
        } else {
            std::snprintf(buf, sizeof(buf), "%s %s, %s, #%u", sub ? (s ? "subs" : "sub") : "add",
                          xreg(rd, sf, true).c_str(), xreg(rn, sf, true).c_str(), imm);
        }
        return buf;
    }
    if ((w & 0x7FE0FFE0u) == 0x2A0003E0u) {
        bool sf = (w >> 31) != 0;
        std::snprintf(buf, sizeof(buf), "mov %s, %s", xreg(w & 31u, sf).c_str(), xreg((w >> 16) & 31u, sf).c_str());
        return buf;
    }
    if ((w & 0x7FE0FC00u) == 0x0B000000u || (w & 0x7FE0FC00u) == 0x4B000000u || (w & 0x7FE0FC1Fu) == 0x6B00001Fu) {
        bool sf = (w >> 31) != 0;
        uint32_t rd = w & 31u, rn = (w >> 5) & 31u, rm = (w >> 16) & 31u;
        if (((w >> 29) & 1u) && rd == 31) std::snprintf(buf, sizeof(buf), "cmp %s, %s", xreg(rn, sf).c_str(), xreg(rm, sf).c_str());
        else std::snprintf(buf, sizeof(buf), "%s %s, %s, %s", ((w >> 30) & 1u) ? "sub" : "add", xreg(rd, sf).c_str(), xreg(rn, sf).c_str(), xreg(rm, sf).c_str());
        return buf;
    }
    if ((w & 0x7FE0FC00u) == 0x1B007C00u) {
        bool sf = (w >> 31) != 0;
        std::snprintf(buf, sizeof(buf), "mul %s, %s, %s", xreg(w & 31u, sf).c_str(), xreg((w >> 5) & 31u, sf).c_str(), xreg((w >> 16) & 31u, sf).c_str());
        return buf;
    }
    if ((w & 0x7FE0F800u) == 0x1AC00800u) {
        bool sf = (w >> 31) != 0;
        bool s = ((w >> 10) & 1u) != 0;
        std::snprintf(buf, sizeof(buf), "%s %s, %s, %s", s ? "sdiv" : "udiv", xreg(w & 31u, sf).c_str(), xreg((w >> 5) & 31u, sf).c_str(), xreg((w >> 16) & 31u, sf).c_str());
        return buf;
    }
    if ((w & 0xFFFFFC00u) == 0x93407C00u) {
        std::snprintf(buf, sizeof(buf), "sxtw x%u, w%u", w & 31u, (w >> 5) & 31u);
        return buf;
    }
    if ((w & 0xFFA03C00u) == 0x1E200800u || (w & 0xFFA03C00u) == 0x1E201800u ||
        (w & 0xFFA03C00u) == 0x1E202800u || (w & 0xFFA03C00u) == 0x1E203800u) {
        char p = ((w >> 22) & 1u) ? 'd' : 's';
        uint32_t op = (w >> 12) & 3u;
        const char* mn = (op == 0) ? "fmul" : (op == 1 ? "fdiv" : (op == 2 ? "fadd" : "fsub"));
        std::snprintf(buf, sizeof(buf), "%s %c%u, %c%u, %c%u", mn, p, w & 31u, p, (w >> 5) & 31u, p, (w >> 16) & 31u);
        return buf;
    }
    if ((w & 0xFFA03C1Fu) == 0x1E202000u) {
        char p = ((w >> 22) & 1u) ? 'd' : 's';
        std::snprintf(buf, sizeof(buf), "fcmp %c%u, %c%u", p, (w >> 5) & 31u, p, (w >> 16) & 31u);
        return buf;
    }
    if ((w & 0xFFFFFC00u) == 0x1E270000u) {
        std::snprintf(buf, sizeof(buf), "fmov s%u, w%u", w & 31u, (w >> 5) & 31u);
        return buf;
    }
    if ((w & 0xFFFFFC00u) == 0x1E260000u) {
        std::snprintf(buf, sizeof(buf), "fmov w%u, s%u", w & 31u, (w >> 5) & 31u);
        return buf;
    }
    if ((w & 0xFFFFFC00u) == 0x9E670000u) {
        std::snprintf(buf, sizeof(buf), "fmov d%u, x%u", w & 31u, (w >> 5) & 31u);
        return buf;
    }
    if ((w & 0xFFFFFC00u) == 0x9E660000u) {
        std::snprintf(buf, sizeof(buf), "fmov x%u, d%u", w & 31u, (w >> 5) & 31u);
        return buf;
    }
    if ((w & 0xFFFF0FE0u) == 0x1A9F07E0u) {
        std::snprintf(buf, sizeof(buf), "cset w%u, %s", w & 31u, kCond[((w >> 12) & 0xFu) ^ 1u]);
        return buf;
    }
    std::snprintf(buf, sizeof(buf), ".word 0x%08x", w);
    return buf;
}

std::string disassemble_arm32_insn(uint32_t w, uint32_t pc) {
    char buf[128];
    if (w == 0xE320F000u) return "nop";
    if (w == 0xEEF1FA10u) return "vmrs apsr_nzcv, fpscr";
    uint32_t c = (w >> 28) & 0xFu;
    const char* cs = (c == 0xE) ? "" : kCond[c];

    if ((w & 0x0FFFFFF0u) == 0x012FFF10u) {
        std::snprintf(buf, sizeof(buf), "bx%s %s", cs, rreg(w & 0xFu).c_str());
        return buf;
    }
    if ((w & 0x0FFFFFF0u) == 0x012FFF30u) {
        std::snprintf(buf, sizeof(buf), "blx%s %s", cs, rreg(w & 0xFu).c_str());
        return buf;
    }
    if ((w & 0x0E000000u) == 0x0A000000u) {
        bool link = ((w >> 24) & 1u) != 0;
        int32_t off = sext(w & 0x00FFFFFFu, 24) * 4 + 8;
        std::snprintf(buf, sizeof(buf), "%s%s 0x%x", link ? "bl" : "b", cs,
                      static_cast<uint32_t>(static_cast<int32_t>(pc) + off));
        return buf;
    }
    if ((w & 0xFFFF0000u) == 0xE92D0000u) {
        std::snprintf(buf, sizeof(buf), "push %s", fmt_reglist(static_cast<uint16_t>(w & 0xFFFFu)).c_str());
        return buf;
    }
    if ((w & 0xFFFF0000u) == 0xE8BD0000u) {
        std::snprintf(buf, sizeof(buf), "pop %s", fmt_reglist(static_cast<uint16_t>(w & 0xFFFFu)).c_str());
        return buf;
    }
    if ((w & 0xFFF00000u) == 0xE8A00000u) {
        std::snprintf(buf, sizeof(buf), "stmia %s!, %s", rreg((w >> 16) & 15u).c_str(), fmt_reglist(static_cast<uint16_t>(w & 0xFFFFu)).c_str());
        return buf;
    }
    if ((w & 0xFFF00000u) == 0xE9300000u) {
        std::snprintf(buf, sizeof(buf), "ldmdb %s!, %s", rreg((w >> 16) & 15u).c_str(), fmt_reglist(static_cast<uint16_t>(w & 0xFFFFu)).c_str());
        return buf;
    }
    if ((w & 0x0FB00000u) == 0x03000000u) {
        bool is_t = ((w >> 22) & 1u) != 0;
        uint32_t imm = (((w >> 16) & 0xFu) << 12) | (w & 0xFFFu);
        std::snprintf(buf, sizeof(buf), "%s%s %s, #0x%x", is_t ? "movt" : "movw", cs, rreg((w >> 12) & 15u).c_str(), imm);
        return buf;
    }
    if ((w & 0x0FE00FF0u) == 0x01A00000u) {
        std::snprintf(buf, sizeof(buf), "mov%s %s, %s", cs, rreg((w >> 12) & 15u).c_str(), rreg(w & 15u).c_str());
        return buf;
    }
    if ((w & 0x0FEF0F00u) == 0x03A00000u) {
        std::snprintf(buf, sizeof(buf), "mov%s %s, #%u", cs, rreg((w >> 12) & 15u).c_str(), w & 0xFFu);
        return buf;
    }
    if ((w & 0x0F600000u) == 0x05000000u) {
        bool ld = ((w >> 20) & 1u) != 0;
        bool u = ((w >> 23) & 1u) != 0;
        int32_t off = static_cast<int32_t>(w & 0xFFFu);
        if (!u) off = -off;
        std::snprintf(buf, sizeof(buf), "%s%s %s, [%s, #%d]", ld ? "ldr" : "str", cs,
                      rreg((w >> 12) & 15u).c_str(), rreg((w >> 16) & 15u).c_str(), off);
        return buf;
    }
    if ((w & 0x0FE00F00u) == 0x02800000u || (w & 0x0FE00F00u) == 0x02400000u) {
        bool sub = ((w >> 22) & 1u) != 0;
        std::snprintf(buf, sizeof(buf), "%s%s %s, %s, #%u", sub ? "sub" : "add",
                      cs, rreg((w >> 12) & 15u).c_str(), rreg((w >> 16) & 15u).c_str(), w & 0xFFu);
        return buf;
    }
    if ((w & 0x0FE00FF0u) == 0x00800000u || (w & 0x0FE00FF0u) == 0x00400000u) {
        bool sub = ((w >> 22) & 1u) != 0;
        bool s = ((w >> 20) & 1u) != 0;
        std::snprintf(buf, sizeof(buf), "%s%s %s, %s, %s", sub ? (s ? "subs" : "sub") : (s ? "adds" : "add"),
                      cs, rreg((w >> 12) & 15u).c_str(), rreg((w >> 16) & 15u).c_str(), rreg(w & 15u).c_str());
        return buf;
    }
    if ((w & 0xFFE00FF0u) == 0xEC400B10u) {
        bool to_arm = ((w >> 20) & 1u) != 0;
        uint32_t rt = (w >> 12) & 15u, rt2 = (w >> 16) & 15u, dm = w & 15u;
        if (to_arm) std::snprintf(buf, sizeof(buf), "vmov %s, %s, d%u", rreg(rt).c_str(), rreg(rt2).c_str(), dm);
        else std::snprintf(buf, sizeof(buf), "vmov d%u, %s, %s", dm, rreg(rt).c_str(), rreg(rt2).c_str());
        return buf;
    }
    if ((w & 0x0FFF0FF0u) == 0x01500000u) {
        std::snprintf(buf, sizeof(buf), "cmp %s, %s", rreg((w >> 16) & 15u).c_str(), rreg(w & 15u).c_str());
        return buf;
    }
    if ((w & 0x0FFF0000u) == 0x03500000u) {
        std::snprintf(buf, sizeof(buf), "cmp %s, #%u", rreg((w >> 16) & 15u).c_str(), w & 0xFFu);
        return buf;
    }
    if ((w & 0x0FF0F0F0u) == 0x00000090u) {
        std::snprintf(buf, sizeof(buf), "mul %s, %s, %s", rreg((w >> 16) & 15u).c_str(), rreg(w & 15u).c_str(), rreg((w >> 8) & 15u).c_str());
        return buf;
    }
    if ((w & 0xFFF00F40u) == 0xEE300B00u || (w & 0xFFF00F40u) == 0xEE300B40u ||
        (w & 0xFFF00F40u) == 0xEE200B00u || (w & 0xFFF00F40u) == 0xEE800B00u) {
        const char* mn = "vadd.f64";
        if ((w & 0x00F00000u) == 0x00200000u) mn = "vmul.f64";
        else if ((w & 0x00F00000u) == 0x00800000u) mn = "vdiv.f64";
        else if (w & 0x40u) mn = "vsub.f64";
        std::snprintf(buf, sizeof(buf), "%s d%u, d%u, d%u", mn, (w >> 12) & 15u, (w >> 16) & 15u, w & 15u);
        return buf;
    }
    std::snprintf(buf, sizeof(buf), ".word 0x%08x", w);
    return buf;
}

std::vector<std::string> disassemble_buffer(Arch arch, const uint8_t* data, size_t size, uint64_t base_pc) {
    std::vector<std::string> out;
    if (!data) return out;
    out.reserve(size / 4);
    for (size_t off = 0; off + 4 <= size; off += 4) {
        uint32_t w = static_cast<uint32_t>(data[off]) |
                     (static_cast<uint32_t>(data[off + 1]) << 8) |
                     (static_cast<uint32_t>(data[off + 2]) << 16) |
                     (static_cast<uint32_t>(data[off + 3]) << 24);
        std::string insn = (arch == Arch::Arm64)
                               ? disassemble_arm64_insn(w, base_pc + off)
                               : disassemble_arm32_insn(w, static_cast<uint32_t>(base_pc + off));
        char line[192];
        std::snprintf(line, sizeof(line), "0x%04llx:  %08x  %s",
                      static_cast<unsigned long long>(base_pc + off), w, insn.c_str());
        out.push_back(line);
    }
    return out;
}

} // namespace dartloader
