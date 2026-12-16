#!/usr/bin/env python3
"""Builds genuine, spec-compliant ECMA-335 PE32 .NET MelonLoader BTD6 mod DLLs.

Every output DLL contains valid DOS/PE32/COFF/Section headers, IMAGE_COR20_HEADER
(CLR header), BSJB metadata root, #~, #Strings, #US, #GUID, and #Blob streams,
real CustomAttribute blobs for [MelonInfo], [MelonGame], [MelonPriority],
[MelonAdditionalDependencies], [HarmonyPatch], [HarmonyPrefix], [HarmonyPostfix],
StandAloneSig local variable signatures, and Tiny/Fat CIL method bodies.
"""

import os
import struct
import sys

# ECMA-335 table IDs
TBL_MODULE = 0x00
TBL_TYPEREF = 0x01
TBL_TYPEDEF = 0x02
TBL_FIELD = 0x04
TBL_METHODDEF = 0x06
TBL_PARAM = 0x08
TBL_MEMBERREF = 0x0A
TBL_CUSTOMATTR = 0x0C
TBL_STANDALONESIG = 0x11
TBL_ASSEMBLY = 0x20
TBL_ASSEMBLYREF = 0x23

# Element types
ET_VOID = 0x01
ET_BOOL = 0x02
ET_I1 = 0x04
ET_U1 = 0x05
ET_I2 = 0x06
ET_U2 = 0x07
ET_I4 = 0x08
ET_U4 = 0x09
ET_I8 = 0x0A
ET_U8 = 0x0B
ET_R4 = 0x0C
ET_R8 = 0x0D
ET_STRING = 0x0E
ET_BYREF = 0x10
ET_CLASS = 0x12
ET_OBJECT = 0x1C
ET_SZARRAY = 0x1D


def c_uint(v: int) -> bytes:
    if v < 0x80:
        return bytes([v])
    if v < 0x4000:
        return struct.pack(">H", 0x8000 | v)
    return struct.pack(">I", 0xC0000000 | v)


def ser_str(s: str) -> bytes:
    if s is None:
        return b"\xFF"
    raw = s.encode("utf-8")
    return c_uint(len(raw)) + raw


def align4(b: bytes) -> bytes:
    rem = len(b) % 4
    return b if rem == 0 else b + b"\x00" * (4 - rem)


def pad_to(b: bytearray, n: int) -> None:
    rem = len(b) % n
    if rem:
        b.extend(b"\x00" * (n - rem))


class IlBuilder:
    def __init__(self):
        self.code = bytearray()
        self.labels = {}
        self.fixups = []  # (pos, kind, base_next, label)

    def mark(self, name: str):
        self.labels[name] = len(self.code)
        return self

    def op(self, *bs):
        self.code.extend(bs)
        return self

    def i8(self, v: int):
        self.code.extend(struct.pack("<b", v))
        return self

    def u8(self, v: int):
        self.code.extend(struct.pack("<B", v))
        return self

    def i32(self, v: int):
        self.code.extend(struct.pack("<i", v))
        return self

    def u32(self, v: int):
        self.code.extend(struct.pack("<I", v))
        return self

    def i64(self, v: int):
        self.code.extend(struct.pack("<q", v))
        return self

    def f32(self, v: float):
        self.code.extend(struct.pack("<f", v))
        return self

    def f64(self, v: float):
        self.code.extend(struct.pack("<d", v))
        return self

    def br_l(self, opcode: int, label: str):
        self.code.append(opcode)
        pos = len(self.code)
        self.code.extend(b"\x00\x00\x00\x00")
        self.fixups.append((pos, "l", len(self.code), label))
        return self

    def switch(self, target_labels):
        self.code.append(0x45)
        self.u32(len(target_labels))
        base_next = len(self.code) + 4 * len(target_labels)
        for lbl in target_labels:
            pos = len(self.code)
            self.code.extend(b"\x00\x00\x00\x00")
            self.fixups.append((pos, "l", base_next, lbl))
        return self

    def finish(self) -> bytes:
        for pos, kind, base_next, label in self.fixups:
            rel = self.labels[label] - base_next
            if kind == "l":
                struct.pack_into("<i", self.code, pos, rel)
            else:
                struct.pack_into("<b", self.code, pos, rel)
        return bytes(self.code)


class ClrBuilder:
    def __init__(self, asm_name: str, version=(1, 0, 0, 0), pe32_plus=False):
        self.asm_name = asm_name
        self.version = version
        self.pe32_plus = pe32_plus
        self.strings = bytearray(b"\x00")
        self.string_map = {"": 0}
        self.blobs = bytearray(b"\x00")
        self.blob_map = {b"": 0}
        self.us = bytearray(b"\x00")
        self.guids = bytearray(b"\x11\x22\x33\x44\x55\x66\x77\x88\x99\xAA\xBB\xCC\xDD\xEE\xFF\x00")

        self.asm_refs = []
        self.type_refs = []
        self.type_defs = []  # dicts
        self.fields = []     # dicts
        self.methods = []    # dicts
        self.member_refs = []
        self.custom_attrs = []
        self.standalone_sigs = []

        # Default <Module> type
        self.add_typedef("", "<Module>", 0, 0)

    def add_str(self, s: str) -> int:
        if s in self.string_map:
            return self.string_map[s]
        off = len(self.strings)
        self.strings.extend(s.encode("utf-8") + b"\x00")
        self.string_map[s] = off
        return off

    def add_blob(self, data: bytes) -> int:
        if data in self.blob_map:
            return self.blob_map[data]
        off = len(self.blobs)
        self.blobs.extend(c_uint(len(data)) + data)
        self.blob_map[data] = off
        return off

    def add_us(self, s: str) -> int:
        off = len(self.us)
        u16 = s.encode("utf-16-le")
        term = 1 if any(ord(ch) > 0x7F for ch in s) else 0
        self.us.extend(c_uint(len(u16) + 1) + u16 + bytes([term]))
        return 0x70000000 | off

    def add_asm_ref(self, name: str, ver=(1, 0, 0, 0)) -> int:
        self.asm_refs.append((ver, self.add_str(name)))
        return len(self.asm_refs)  # 1-based

    def add_typeref(self, asm_ref_row: int, ns: str, name: str) -> int:
        # ResolutionScope: tag 2 = AssemblyRef
        scope = (asm_ref_row << 2) | 2
        self.type_refs.append((scope, self.add_str(name), self.add_str(ns)))
        return len(self.type_refs)  # 1-based

    @staticmethod
    def td_or_ref(tag: int, row: int) -> int:
        # tag 0 = TypeDef, 1 = TypeRef
        return (row << 2) | tag

    def sig_class_ref(self, typeref_row: int) -> bytes:
        return bytes([ET_CLASS]) + c_uint(self.td_or_ref(1, typeref_row))

    @staticmethod
    def method_sig(has_this: bool, ret: bytes, params: list) -> bytes:
        cc = 0x20 if has_this else 0x00
        return bytes([cc]) + c_uint(len(params)) + ret + b"".join(params)

    def add_member_ref(self, parent_tag: int, parent_row: int, name: str, sig: bytes) -> int:
        # MemberRefParent: 0=TypeDef, 1=TypeRef
        ci = (parent_row << 3) | parent_tag
        self.member_refs.append((ci, self.add_str(name), self.add_blob(sig)))
        return 0x0A000000 | len(self.member_refs)

    def add_standalone_locals(self, local_types: list) -> int:
        if not local_types:
            return 0
        blob = bytes([0x07]) + c_uint(len(local_types)) + b"".join(local_types)
        self.standalone_sigs.append(self.add_blob(blob))
        return 0x11000000 | len(self.standalone_sigs)

    def add_typedef(self, ns: str, name: str, flags: int, extends_ci: int) -> int:
        self.type_defs.append({
            "flags": flags,
            "name": self.add_str(name),
            "ns": self.add_str(ns),
            "extends": extends_ci,
            "fields": [],
            "methods": [],
        })
        return len(self.type_defs)  # 1-based

    def add_field(self, typedef_row: int, name: str, flags: int, type_sig: bytes) -> int:
        idx = len(self.fields) + 1
        rec = {
            "flags": flags,
            "name": self.add_str(name),
            "sig": self.add_blob(bytes([0x06]) + type_sig),
        }
        self.fields.append(rec)
        self.type_defs[typedef_row - 1]["fields"].append(rec)
        return 0x04000000 | idx

    def add_method(self, typedef_row: int, name: str, flags: int, sig: bytes,
                   il: bytes, max_stack: int = 8, locals_types=None, force_fat: bool = False) -> int:
        rec = {
            "name": self.add_str(name),
            "flags": flags,
            "sig": self.add_blob(sig),
            "il": il,
            "max_stack": max_stack,
            "local_tok": self.add_standalone_locals(locals_types or []),
            "force_fat": force_fat or bool(locals_types) or max_stack > 8 or len(il) >= 64,
            "token": 0,
        }
        self.type_defs[typedef_row - 1]["methods"].append(rec)
        return rec  # caller can read rec["token"] or we assign immediately when added in type order

    def finalize_method_tokens(self):
        self.ordered_fields = []
        self.ordered_methods = []
        for td in self.type_defs:
            td["field_list"] = len(self.ordered_fields) + 1
            for f in td["fields"]:
                self.ordered_fields.append(f)
            td["method_list"] = len(self.ordered_methods) + 1
            for m in td["methods"]:
                m["token"] = 0x06000000 | (len(self.ordered_methods) + 1)
                self.ordered_methods.append(m)

    @staticmethod
    def has_custom_attr(token: int) -> int:
        tag_map = {0x06: 0, 0x04: 1, 0x01: 2, 0x02: 3, 0x0A: 6, 0x00: 7, 0x20: 14, 0x23: 15}
        tbl = (token >> 24) & 0xFF
        row = token & 0xFFFFFF
        return (row << 5) | tag_map[tbl]

    @staticmethod
    def custom_attr_type(token: int) -> int:
        tbl = (token >> 24) & 0xFF
        row = token & 0xFFFFFF
        tag = 2 if tbl == 0x06 else 3
        return (row << 3) | tag

    def add_custom_attr(self, parent_token: int, ctor_token: int, payload: bytes):
        self.custom_attrs.append((
            self.has_custom_attr(parent_token),
            self.custom_attr_type(ctor_token),
            self.add_blob(b"\x01\x00" + payload + b"\x00\x00"),
        ))

    def build_bytes(self) -> bytes:
        self.finalize_method_tokens()
        TEXT_RVA = 0x2000
        TEXT_RAW = 0x0200

        # Layout inside .text:
        # [0..71]   CLR Header (IMAGE_COR20_HEADER)
        # [72..]    Method bodies (4-byte aligned)
        # [..]      BSJB Metadata Root + Streams
        text = bytearray(72)
        method_rvas = []
        for m in self.ordered_methods:
            pad_to(text, 4)
            if not m["il"]:
                method_rvas.append(0)
                continue
            method_rvas.append(TEXT_RVA + len(text))
            il = m["il"]
            if not m["force_fat"]:
                text.append((len(il) << 2) | 0x02)
                text.extend(il)
            else:
                # Fat header: flags=0x3013 (Size=3 dwords, InitLocals=0x10, FatFormat=0x03)
                text.extend(struct.pack("<HHII", 0x3013, m["max_stack"], len(il), m["local_tok"]))
                text.extend(il)

        pad_to(text, 4)
        md_off_in_text = len(text)
        md_rva = TEXT_RVA + md_off_in_text

        # Build #~ stream (all heaps < 64KB, all tables < 32K)
        mod_row = struct.pack("<HHHHH", 0, self.add_str(self.asm_name + ".dll"), 1, 0, 0)
        # Assembly row: HashAlg(4) Maj(2) Min(2) Bld(2) Rev(2) Flags(4) PubKey(2) Name(2) Culture(2)
        asm_row = struct.pack("<IHHHHIHHH", 0x8004, *self.version, 0, 0, self.add_str(self.asm_name), 0)

        tables = {}
        tables[TBL_MODULE] = (1, mod_row)
        if self.type_refs:
            tables[TBL_TYPEREF] = (len(self.type_refs), b"".join(struct.pack("<HHH", *r) for r in self.type_refs))
        if self.type_defs:
            tables[TBL_TYPEDEF] = (len(self.type_defs), b"".join(
                struct.pack("<IHHHHH", td["flags"], td["name"], td["ns"], td["extends"], td["field_list"], td["method_list"])
                for td in self.type_defs
            ))
        if self.ordered_fields:
            tables[TBL_FIELD] = (len(self.ordered_fields), b"".join(
                struct.pack("<HHH", f["flags"], f["name"], f["sig"]) for f in self.ordered_fields
            ))
        if self.ordered_methods:
            tables[TBL_METHODDEF] = (len(self.ordered_methods), b"".join(
                struct.pack("<IHHHHH", method_rvas[i], 0, m["flags"], m["name"], m["sig"], 1)
                for i, m in enumerate(self.ordered_methods)
            ))
        if self.member_refs:
            tables[TBL_MEMBERREF] = (len(self.member_refs), b"".join(struct.pack("<HHH", *r) for r in self.member_refs))
        if self.custom_attrs:
            tables[TBL_CUSTOMATTR] = (len(self.custom_attrs), b"".join(struct.pack("<HHH", *r) for r in self.custom_attrs))
        if self.standalone_sigs:
            tables[TBL_STANDALONESIG] = (len(self.standalone_sigs), b"".join(struct.pack("<H", b) for b in self.standalone_sigs))
        tables[TBL_ASSEMBLY] = (1, asm_row)
        if self.asm_refs:
            tables[TBL_ASSEMBLYREF] = (len(self.asm_refs), b"".join(
                struct.pack("<HHHHIHHHH", *ver, 0, 0, nm, 0, 0) for ver, nm in self.asm_refs
            ))

        valid_mask = 0
        for tid in sorted(tables.keys()):
            valid_mask |= (1 << tid)
        tilde = bytearray(struct.pack("<IBBBBQQ", 0, 2, 0, 0, 1, valid_mask, 0))
        for tid in sorted(tables.keys()):
            tilde.extend(struct.pack("<I", tables[tid][0]))
        for tid in sorted(tables.keys()):
            tilde.extend(tables[tid][1])

        streams = [
            (b"#~\x00", align4(bytes(tilde))),
            (b"#Strings\x00", align4(bytes(self.strings))),
            (b"#US\x00", align4(bytes(self.us))),
            (b"#GUID\x00", align4(bytes(self.guids))),
            (b"#Blob\x00", align4(bytes(self.blobs))),
        ]
        ver_str = b"v4.0.30319\x00\x00"
        md_hdr_size = 16 + len(ver_str) + 4 + sum(8 + len(align4(nm)) for nm, _ in streams)
        md = bytearray(struct.pack("<IHHI I".replace(" ", ""), 0x424A5342, 1, 1, 0, len(ver_str)))
        md.extend(ver_str)
        md.extend(struct.pack("<HH", 0, len(streams)))
        cur_s = md_hdr_size
        for nm, payload in streams:
            md.extend(struct.pack("<II", cur_s, len(payload)))
            md.extend(align4(nm))
            cur_s += len(payload)
        for _, payload in streams:
            md.extend(payload)

        text.extend(md)
        md_size = len(md)

        # Fill CLR header at text[0..71] (flags=1 = COMIMAGE_FLAGS_ILONLY)
        struct.pack_into("<IHHIIIII", text, 0, 72, 2, 5, md_rva, md_size, 1, 0, 0)

        text_vsize = len(text)
        text_raw_bytes = bytearray(text)
        pad_to(text_raw_bytes, 0x200)

        # DOS + PE headers
        dos = bytearray(0x80)
        dos[0:2] = b"MZ"
        struct.pack_into("<I", dos, 0x3C, 0x80)

        opt = bytearray(240 if self.pe32_plus else 224)
        if self.pe32_plus:
            struct.pack_into("<H", opt, 0, 0x020B)
            struct.pack_into("<I", opt, 108, 16)
            struct.pack_into("<II", opt, 112 + 14 * 8, TEXT_RVA, 72)
        else:
            struct.pack_into("<H", opt, 0, 0x010B)
            struct.pack_into("<I", opt, 92, 16)
            struct.pack_into("<II", opt, 96 + 14 * 8, TEXT_RVA, 72)

        coff = struct.pack("<4sHHIIIHH", b"PE\x00\x00", 0x8664 if self.pe32_plus else 0x014C,
                           1, 0, 0, 0, len(opt), 0x2102)
        sec = struct.pack("<8sIIIIIIHHI", b".text\x00\x00\x00", text_vsize, TEXT_RVA,
                          len(text_raw_bytes), TEXT_RAW, 0, 0, 0, 0, 0x60000020)

        out = bytearray(dos + coff + opt + sec)
        assert len(out) <= TEXT_RAW
        out.extend(b"\x00" * (TEXT_RAW - len(out)))
        out.extend(text_raw_bytes)
        return bytes(out)


def add_common_refs(b: ClrBuilder):
    r_sys = b.add_asm_ref("System.Runtime", (6, 0, 0, 0))
    r_ml = b.add_asm_ref("MelonLoader", (0, 6, 4, 0))
    r_hm = b.add_asm_ref("0Harmony", (2, 10, 0, 0))

    tr_obj = b.add_typeref(r_sys, "System", "Object")
    tr_type = b.add_typeref(r_sys, "System", "Type")
    tr_mmod = b.add_typeref(r_ml, "MelonLoader", "MelonMod")
    tr_minfo = b.add_typeref(r_ml, "MelonLoader", "MelonInfoAttribute")
    tr_mgame = b.add_typeref(r_ml, "MelonLoader", "MelonGameAttribute")
    tr_mprio = b.add_typeref(r_ml, "MelonLoader", "MelonPriorityAttribute")
    tr_mdep = b.add_typeref(r_ml, "MelonLoader", "MelonAdditionalDependenciesAttribute")
    tr_mlog = b.add_typeref(r_ml, "MelonLoader", "MelonLogger")
    tr_hp = b.add_typeref(r_hm, "HarmonyLib", "HarmonyPatch")
    tr_hpre = b.add_typeref(r_hm, "HarmonyLib", "HarmonyPrefix")
    tr_hpost = b.add_typeref(r_hm, "HarmonyLib", "HarmonyPostfix")

    s_type = b.sig_class_ref(tr_type)
    s_void = bytes([ET_VOID])
    s_str = bytes([ET_STRING])
    s_i4 = bytes([ET_I4])

    return {
        "r_sys": r_sys, "r_ml": r_ml, "r_hm": r_hm,
        "tr_obj": tr_obj, "tr_type": tr_type, "tr_mmod": tr_mmod,
        "ctor_minfo5": b.add_member_ref(1, tr_minfo, ".ctor", b.method_sig(True, s_void, [s_type, s_str, s_str, s_str, s_str])),
        "ctor_mgame2": b.add_member_ref(1, tr_mgame, ".ctor", b.method_sig(True, s_void, [s_str, s_str])),
        "ctor_mprio1": b.add_member_ref(1, tr_mprio, ".ctor", b.method_sig(True, s_void, [s_i4])),
        "ctor_mdep": b.add_member_ref(1, tr_mdep, ".ctor", b.method_sig(True, s_void, [bytes([ET_SZARRAY, ET_STRING])])),
        "mlog_msg": b.add_member_ref(1, tr_mlog, "Msg", b.method_sig(False, s_void, [s_str])),
        "ctor_mmod": b.add_member_ref(1, tr_mmod, ".ctor", b.method_sig(True, s_void, [])),
        "ctor_obj": b.add_member_ref(1, tr_obj, ".ctor", b.method_sig(True, s_void, [])),
        "ctor_hp_ts": b.add_member_ref(1, tr_hp, ".ctor", b.method_sig(True, s_void, [s_type, s_str])),
        "ctor_hpre": b.add_member_ref(1, tr_hpre, ".ctor", b.method_sig(True, s_void, [])),
        "ctor_hpost": b.add_member_ref(1, tr_hpost, ".ctor", b.method_sig(True, s_void, [])),
    }


def build_double_cash(out_path: str):
    b = ClrBuilder("DoubleCashMod", (1, 2, 0, 0))
    c = add_common_refs(b)
    us_loaded = b.add_us("Double Cash Native loaded!")

    td_main = b.add_typedef("DoubleCashMod", "Main", 0x100001, b.td_or_ref(1, c["tr_mmod"]))
    # Method 1 (token 0x06000001): public static double Scale(double x) => x * 2.0
    il_scale = IlBuilder().op(0x02, 0x23).f64(2.0).op(0x5A, 0x2A).finish()
    b.add_method(td_main, "Scale", 0x0016, b.method_sig(False, bytes([ET_R8]), [bytes([ET_R8])]), il_scale)

    # Method 2 (token 0x06000002): public static double ComputeBonus(double amount, int round)
    #   double total = Scale(amount);
    #   if (round >= 40) total += 25.5;
    #   return total;
    il_bonus = (
        IlBuilder()
        .op(0x02)                       # ldarg.0 (amount)
        .op(0x28).u32(0x06000001)       # call Scale
        .op(0x0A)                       # stloc.0 (total)
        .op(0x03, 0x1F).i8(40)          # ldarg.1 (round), 40
        .br_l(0x3F, "done")             # blt done
        .op(0x06, 0x23).f64(25.5).op(0x58, 0x0A)  # total += 25.5
        .mark("done")
        .op(0x06, 0x2A)                 # ldloc.0; ret
        .finish()
    )
    b.add_method(td_main, "ComputeBonus", 0x0016,
                 b.method_sig(False, bytes([ET_R8]), [bytes([ET_R8]), bytes([ET_I4])]),
                 il_bonus, locals_types=[bytes([ET_R8])])

    # Method 3: public override void OnInitializeMelon() { MelonLogger.Msg("Double Cash Native loaded!"); }
    il_init = IlBuilder().op(0x72).u32(us_loaded).op(0x28).u32(c["mlog_msg"]).op(0x2A).finish()
    b.add_method(td_main, "OnInitializeMelon", 0x0046, b.method_sig(True, bytes([ET_VOID]), []), il_init)

    # HarmonyPatch class targeting Simulation.AddCash
    td_patch = b.add_typedef("DoubleCashMod", "Simulation_AddCash_Patch", 0x100001, b.td_or_ref(1, c["tr_obj"]))
    # Method 4: public static bool Prefix(ref double amount) { amount = amount * 2.0; return true; }
    il_pre = (
        IlBuilder()
        .op(0x02)         # ldarg.0 (addr)
        .op(0x02)         # ldarg.0 (addr)
        .op(0x4F)         # ldind.r8
        .op(0x23).f64(2.0)
        .op(0x5A)         # mul
        .op(0x57)         # stind.r8
        .op(0x17, 0x2A)   # ldc.i4.1; ret
        .finish()
    )
    m_pre = b.add_method(td_patch, "Prefix", 0x0016,
                         b.method_sig(False, bytes([ET_BOOL]), [bytes([ET_BYREF, ET_R8])]), il_pre)

    b.finalize_method_tokens()
    b.add_custom_attr(0x20000001, c["ctor_minfo5"],
                      ser_str("DoubleCashMod.Main, DoubleCashMod") + ser_str("Double Cash Native") +
                      ser_str("1.2.0") + ser_str("DartLoader") + ser_str("https://example.invalid/doublecash"))
    b.add_custom_attr(0x20000001, c["ctor_mgame2"], ser_str("Ninja Kiwi") + ser_str("BloonsTD6"))
    b.add_custom_attr(0x20000001, c["ctor_mprio1"], struct.pack("<i", 5))
    b.add_custom_attr(0x02000000 | td_patch, c["ctor_hp_ts"],
                      ser_str("Il2CppAssets.Scripts.Simulation.Simulation, Assembly-CSharp") + ser_str("AddCash"))
    b.add_custom_attr(m_pre["token"], c["ctor_hpre"], b"")

    with open(out_path, "wb") as f:
        f.write(b.build_bytes())


def build_cheap_towers(out_path: str):
    b = ClrBuilder("CheapTowersMod", (2, 0, 1, 0), pe32_plus=True)
    c = add_common_refs(b)

    td_main = b.add_typedef("CheapTowersMod", "Main", 0x100001, b.td_or_ref(1, c["tr_mmod"]))
    # Method 1 (0x06000001): int Factorial(int n)
    il_fact = (
        IlBuilder()
        .op(0x02, 0x17).br_l(0x3E, "base")  # if n <= 1 goto base
        .op(0x02)
        .op(0x02, 0x17, 0x59)               # n - 1
        .op(0x28).u32(0x06000001)           # Factorial(n - 1)
        .op(0x5A, 0x2A)                     # mul; ret
        .mark("base").op(0x17, 0x2A)
        .finish()
    )
    b.add_method(td_main, "Factorial", 0x0016, b.method_sig(False, bytes([ET_I4]), [bytes([ET_I4])]), il_fact)

    # Method 2: int DiscountTier(int tier) using switch
    il_sw = (
        IlBuilder()
        .op(0x02)
        .switch(["c0", "c1", "c2", "c3"])
        .op(0x1F).i8(50).op(0x2A)
        .mark("c0").op(0x16, 0x2A)
        .mark("c1").op(0x1F).i8(10).op(0x2A)
        .mark("c2").op(0x1F).i8(25).op(0x2A)
        .mark("c3").op(0x1F).i8(40).op(0x2A)
        .finish()
    )
    b.add_method(td_main, "DiscountTier", 0x0016, b.method_sig(False, bytes([ET_I4]), [bytes([ET_I4])]), il_sw)

    td_patch = b.add_typedef("CheapTowersMod", "TowerModel_Cost_Patch", 0x100001, b.td_or_ref(1, c["tr_obj"]))
    # Method 3: void Postfix(ref float __result) { float v = __result * 0.5f; if (v < 50f) v = 50f; __result = v; }
    il_post = (
        IlBuilder()
        .op(0x02, 0x4E, 0x22).f32(0.5).op(0x5A, 0x0A)  # v = *r * 0.5f
        .op(0x06, 0x22).f32(50.0).br_l(0x3C, "ok")     # if v >= 50f goto ok
        .op(0x22).f32(50.0).op(0x0A)
        .mark("ok")
        .op(0x02, 0x06, 0x56, 0x2A)                    # *r = v; ret
        .finish()
    )
    m_post = b.add_method(td_patch, "Postfix", 0x0016,
                          b.method_sig(False, bytes([ET_VOID]), [bytes([ET_BYREF, ET_R4])]),
                          il_post, locals_types=[bytes([ET_R4])])

    b.finalize_method_tokens()
    b.add_custom_attr(0x20000001, c["ctor_minfo5"],
                      ser_str("CheapTowersMod.Main") + ser_str("Cheap Towers") +
                      ser_str("2.0.1") + ser_str("DartLoader") + ser_str(""))
    b.add_custom_attr(0x20000001, c["ctor_mgame2"], ser_str("Ninja Kiwi") + ser_str("BloonsTD6"))
    b.add_custom_attr(0x20000001, c["ctor_mprio1"], struct.pack("<i", 1))
    b.add_custom_attr(0x20000001, c["ctor_mdep"], struct.pack("<I", 1) + ser_str("Double Cash Native"))
    b.add_custom_attr(0x02000000 | td_patch, c["ctor_hp_ts"],
                      ser_str("Il2CppAssets.Scripts.Models.Towers.TowerModel") + ser_str("get_cost"))
    b.add_custom_attr(m_post["token"], c["ctor_hpost"], b"")

    with open(out_path, "wb") as f:
        f.write(b.build_bytes())


def build_math_bench(out_path: str):
    b = ClrBuilder("MathBenchMod", (1, 0, 0, 0))
    c = add_common_refs(b)
    td = b.add_typedef("MathBenchMod", "Bench", 0x100001, b.td_or_ref(1, c["tr_mmod"]))
    f_counter = b.add_field(td, "Counter", 0x0016, bytes([ET_I4]))

    s_i4 = bytes([ET_I4])
    s_i8 = bytes([ET_I8])
    s_r8 = bytes([ET_R8])

    # 1. Fib(int n) iterative loop
    il_fib = (
        IlBuilder()
        .op(0x16, 0x0A)  # a = 0
        .op(0x17, 0x0B)  # b = 1
        .op(0x16, 0x0C)  # i = 0
        .mark("loop")
        .op(0x08, 0x02).br_l(0x3C, "end")  # if i >= n break
        .op(0x06, 0x07, 0x58, 0x0D)        # t = a + b
        .op(0x07, 0x0A)                    # a = b
        .op(0x09, 0x0B)                    # b = t
        .op(0x08, 0x17, 0x58, 0x0C)        # i++
        .br_l(0x38, "loop")
        .mark("end").op(0x06, 0x2A)
        .finish()
    )
    b.add_method(td, "Fib", 0x0016, b.method_sig(False, s_i4, [s_i4]), il_fib, locals_types=[s_i4]*4)

    # 2. DivRemSum(int a, int b) => (a / b) * 100 + (a % b)
    il_dr = (
        IlBuilder()
        .op(0x02, 0x03, 0x5B)       # a / b
        .op(0x1F).i8(100).op(0x5A)  # * 100
        .op(0x02, 0x03, 0x5D)       # a % b
        .op(0x58, 0x2A)
        .finish()
    )
    b.add_method(td, "DivRemSum", 0x0016, b.method_sig(False, s_i4, [s_i4, s_i4]), il_dr)

    # 3. I64Ops(long a, long b) => ((a + b) * 3L - a) ^ (b << 2)
    il_i64 = (
        IlBuilder()
        .op(0x02, 0x03, 0x58)           # a + b
        .op(0x21).i64(3).op(0x5A)       # * 3
        .op(0x02, 0x59)                 # - a
        .op(0x03, 0x18, 0x62)           # b << 2
        .op(0x61, 0x2A)                 # ^
        .finish()
    )
    b.add_method(td, "I64Ops", 0x0016, b.method_sig(False, s_i8, [s_i8, s_i8]), il_i64)

    # 4. I64Compare(long a, long b) => (a > b ? 1 : 0) + (a == b ? 2 : 0) + (a < b ? 4 : 0)
    il_i64c = (
        IlBuilder()
        .op(0x02, 0x03, 0xFE, 0x02)              # cgt
        .op(0x02, 0x03, 0xFE, 0x01, 0x18, 0x5A)  # ceq * 2
        .op(0x58)
        .op(0x02, 0x03, 0xFE, 0x04, 0x1A, 0x5A)  # clt * 4
        .op(0x58, 0x2A)
        .finish()
    )
    b.add_method(td, "I64Compare", 0x0016, b.method_sig(False, s_i4, [s_i8, s_i8]), il_i64c)

    # 5. BitShiftConv(int x) => (int)(sbyte)((((x & 0xFF0F) | 0x0010) ^ 0x55) >> 1) + (~0)
    il_bit = (
        IlBuilder()
        .op(0x02, 0x20).u32(0xFF0F).op(0x5F)
        .op(0x1F).i8(0x10).op(0x60)
        .op(0x1F).i8(0x55).op(0x61)
        .op(0x17, 0x64)   # shr.un 1
        .op(0x67)         # conv.i1
        .op(0x16, 0x66)   # ~0 = -1
        .op(0x58, 0x2A)
        .finish()
    )
    b.add_method(td, "BitShiftConv", 0x0016, b.method_sig(False, s_i4, [s_i4]), il_bit)

    # 6. DoubleMix(int a, double b) => ((double)a - b) / 2.0
    il_dm = (
        IlBuilder()
        .op(0x02, 0x6C)           # conv.r8
        .op(0x03, 0x59)           # sub
        .op(0x23).f64(2.0).op(0x5B)
        .op(0x2A)
        .finish()
    )
    b.add_method(td, "DoubleMix", 0x0016, b.method_sig(False, s_r8, [s_i4, s_r8]), il_dm)

    # 7. RefSwapSum(int a, int b): exercises ldloca, stind.i4, ldind.i4, dup
    il_ref = (
        IlBuilder()
        .op(0x02, 0x0A)           # loc0 = a
        .op(0x12).u8(0)           # &loc0
        .op(0x12).u8(0).op(0x4A)  # loc0
        .op(0x03, 0x58)           # loc0 + b
        .op(0x54)                 # *(&loc0) = loc0 + b
        .op(0x06, 0x25, 0x58, 0x2A)  # dup; add; ret => 2*(a+b)
        .finish()
    )
    b.add_method(td, "RefSwapSum", 0x0016, b.method_sig(False, s_i4, [s_i4, s_i4]), il_ref, locals_types=[s_i4])

    # 8. IncStatic(int delta): ldsfld, add, dup, stsfld, ret
    il_sf = (
        IlBuilder()
        .op(0x7E).u32(f_counter)
        .op(0x02, 0x58, 0x25)
        .op(0x80).u32(f_counter)
        .op(0x2A)
        .finish()
    )
    b.add_method(td, "IncStatic", 0x0016, b.method_sig(False, s_i4, [s_i4]), il_sf)

    # 9. NaNOrderedLt(double a, double b) => a < b ? 1 : 0 (must return 0 for NaN!)
    il_nan = IlBuilder().op(0x02, 0x03, 0xFE, 0x04, 0x2A).finish()
    b.add_method(td, "NaNOrderedLt", 0x0016, b.method_sig(False, s_i4, [s_r8, s_r8]), il_nan)

    # 10. I32Add(int a, int b) => a + b (great for testing native AAPCS thunk!)
    il_add = IlBuilder().op(0x02, 0x03, 0x58, 0x2A).finish()
    b.add_method(td, "I32Add", 0x0016, b.method_sig(False, s_i4, [s_i4, s_i4]), il_add)

    # 11. FloatToInt(double x) => (int)x
    il_f2i = IlBuilder().op(0x02, 0x69, 0x2A).finish()
    b.add_method(td, "FloatToInt", 0x0016, b.method_sig(False, s_i4, [s_r8]), il_f2i)

    # 12. UnsignedDiv(uint a, uint b) => a / b
    il_udiv = IlBuilder().op(0x02, 0x03, 0x5C, 0x2A).finish()
    b.add_method(td, "UnsignedDiv", 0x0016, b.method_sig(False, s_i4, [s_i4, s_i4]), il_udiv)

    b.finalize_method_tokens()
    b.add_custom_attr(0x20000001, c["ctor_minfo5"],
                      ser_str("MathBenchMod.Bench") + ser_str("Math Bench") +
                      ser_str("1.0.0") + ser_str("DartLoader") + ser_str(""))
    b.add_custom_attr(0x20000001, c["ctor_mgame2"], ser_str("Ninja Kiwi") + ser_str("BloonsTD6"))

    with open(out_path, "wb") as f:
        f.write(b.build_bytes())


def build_other_game(out_path: str):
    b = ClrBuilder("NotForBtd6Mod", (0, 9, 0, 0))
    c = add_common_refs(b)
    td = b.add_typedef("Other", "Mod", 0x100001, b.td_or_ref(1, c["tr_mmod"]))
    b.add_method(td, "Noop", 0x0016, b.method_sig(False, bytes([ET_VOID]), []), b"\x2A")
    b.finalize_method_tokens()
    b.add_custom_attr(0x20000001, c["ctor_minfo5"],
                      ser_str("Other.Mod") + ser_str("Other Game Mod") +
                      ser_str("0.9.0") + ser_str("Someone") + ser_str(""))
    b.add_custom_attr(0x20000001, c["ctor_mgame2"], ser_str("Other Studio") + ser_str("OtherGame"))
    with open(out_path, "wb") as f:
        f.write(b.build_bytes())


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "samples")
    os.makedirs(out_dir, exist_ok=True)
    build_double_cash(os.path.join(out_dir, "DoubleCashMod.dll"))
    build_cheap_towers(os.path.join(out_dir, "CheapTowersMod.dll"))
    build_math_bench(os.path.join(out_dir, "MathBenchMod.dll"))
    build_other_game(os.path.join(out_dir, "NotForBtd6Mod.dll"))
    print(f"Generated 4 sample MelonLoader DLLs in {os.path.abspath(out_dir)}")


if __name__ == "__main__":
    main()
