#!/usr/bin/env python3
"""End-to-end ARM64 & ARM32 verification using Capstone + Unicorn Engine + readelf.

1. Translates every sample BTD6 MelonLoader DLL to ARM64 and ARM32 (raw .bin + .so + .dmod).
2. Validates emitted ELF64 (EM_AARCH64) and ELF32 (EM_ARM) files with `readelf -h -l -s`.
3. Disassembles every emitted canonical method body and thunk instructions with Capstone,
   asserting zero undecodable instructions.
4. Executes translated ARM64 code on Unicorn (UC_ARCH_ARM64) AND translated ARM32 code on
   Unicorn (UC_ARCH_ARM with VFPv3-D16 CPACR enabled), trapping DartRuntimeVtable helpers
   (MelonLogger.Msg, ldstr, ldsfld, stsfld, math_op) and asserting exact results, including
   ref/out HarmonyPatch mutations, sibling BL calls, recursion, loops, switch tables,
   signed/unsigned div/rem, 64-bit integer arithmetic/comparisons, NaN ordering, and native
   AAPCS64 / AAPCS32-softfp entry thunks!
"""

import json
import math
import os
import struct
import subprocess
import sys
import tempfile

from capstone import CS_ARCH_ARM, CS_ARCH_ARM64, CS_MODE_ARM, CS_MODE_LITTLE_ENDIAN, Cs
from unicorn import (
    UC_ARCH_ARM,
    UC_ARCH_ARM64,
    UC_HOOK_CODE,
    UC_MODE_ARM,
    UC_MODE_LITTLE_ENDIAN,
    UC_PROT_ALL,
    Uc,
)
from unicorn.arm64_const import (
    UC_ARM64_REG_CPACR_EL1,
    UC_ARM64_REG_D0,
    UC_ARM64_REG_LR,
    UC_ARM64_REG_PC,
    UC_ARM64_REG_S0,
    UC_ARM64_REG_SP,
    UC_ARM64_REG_X0,
    UC_ARM64_REG_X1,
    UC_ARM64_REG_X2,
    UC_ARM64_REG_X3,
)
from unicorn.arm_const import (
    UC_ARM_REG_C1_C0_2,
    UC_ARM_REG_FPEXC,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_SP,
)

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
CLI = os.path.join(REPO, "native", "build", "dartloader-cli")

CODE_BASE = 0x100000
STUB_BASE = 0x200000
DATA_BASE = 0x300000
STACK_BASE = 0x400000
STACK_SIZE = 0x40000
SENTINEL_RET = 0x20F000
NUM_VTABLE = 17


def f64_bits(x: float) -> int:
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def bits_f64(u: int) -> float:
    return struct.unpack("<d", struct.pack("<Q", u & 0xFFFFFFFFFFFFFFFF))[0]


def f32_bits(x: float) -> int:
    return struct.unpack("<I", struct.pack("<f", x))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def s32(u: int) -> int:
    u &= 0xFFFFFFFF
    return u - 0x100000000 if u >= 0x80000000 else u


def s64(u: int) -> int:
    u &= 0xFFFFFFFFFFFFFFFF
    return u - 0x10000000000000000 if u >= 0x8000000000000000 else u


def c_trunc_div(a: int, b: int) -> int:
    if b == 0:
        return 0
    return int(a / b) if abs(a) < (1 << 52) else ((abs(a) // abs(b)) * (-1 if (a < 0) ^ (b < 0) else 1))


def c_trunc_rem(a: int, b: int) -> int:
    if b == 0:
        return 0
    return a - c_trunc_div(a, b) * b


def eval_math_op(op: int, a0: int, a1: int) -> int:
    if op == 0:  # F32Rem
        return f32_bits(math.fmod(bits_f32(a0), bits_f32(a1)))
    if op == 1:  # F64Rem
        return f64_bits(math.fmod(bits_f64(a0), bits_f64(a1)))
    if op == 2:  # I32SDiv
        return c_trunc_div(s32(a0), s32(a1)) & 0xFFFFFFFFFFFFFFFF
    if op == 3:  # I32UDiv
        return s32((a0 & 0xFFFFFFFF) // (a1 & 0xFFFFFFFF)) & 0xFFFFFFFFFFFFFFFF
    if op == 4:  # I32SRem
        return c_trunc_rem(s32(a0), s32(a1)) & 0xFFFFFFFFFFFFFFFF
    if op == 5:  # I32URem
        return s32((a0 & 0xFFFFFFFF) % (a1 & 0xFFFFFFFF)) & 0xFFFFFFFFFFFFFFFF
    if op == 6:  # I64SDiv
        return c_trunc_div(s64(a0), s64(a1)) & 0xFFFFFFFFFFFFFFFF
    if op == 7:  # I64UDiv
        return (a0 // a1) & 0xFFFFFFFFFFFFFFFF
    if op == 8:  # I64SRem
        return c_trunc_rem(s64(a0), s64(a1)) & 0xFFFFFFFFFFFFFFFF
    if op == 9:  # I64URem
        return (a0 % a1) & 0xFFFFFFFFFFFFFFFF
    if op == 10:  # I64Shl
        return (a0 << (a1 & 63)) & 0xFFFFFFFFFFFFFFFF
    if op == 11:  # I64Shr
        return (s64(a0) >> (a1 & 63)) & 0xFFFFFFFFFFFFFFFF
    if op == 12:  # I64ShrUn
        return ((a0 & 0xFFFFFFFFFFFFFFFF) >> (a1 & 63)) & 0xFFFFFFFFFFFFFFFF
    if op == 13:
        return f32_bits(float(s64(a0)))
    if op == 14:
        return f32_bits(float(a0 & 0xFFFFFFFFFFFFFFFF))
    if op == 15:
        return f64_bits(float(s64(a0)))
    if op == 16:
        return f64_bits(float(a0 & 0xFFFFFFFFFFFFFFFF))
    if op == 17:
        return int(bits_f32(a0)) & 0xFFFFFFFFFFFFFFFF
    if op == 18:
        return int(bits_f32(a0)) & 0xFFFFFFFFFFFFFFFF
    if op == 19:
        return int(bits_f64(a0)) & 0xFFFFFFFFFFFFFFFF
    if op == 20:
        return int(bits_f64(a0)) & 0xFFFFFFFFFFFFFFFF
    raise AssertionError(f"Unhandled math_op {op}")


def translate_mod(dll_path: str, arch: str, tmpdir: str):
    tag = f"{os.path.basename(dll_path)}_{arch}"
    out_bin = os.path.join(tmpdir, tag + ".bin")
    out_elf = os.path.join(tmpdir, tag + ".so")
    out_dmod = os.path.join(tmpdir, tag + ".dmod")
    res = subprocess.run(
        [CLI, "translate", dll_path, "--arch", arch,
         "--out-bin", out_bin, "--out-elf", out_elf, "--out-dmod", out_dmod, "--json"],
        check=True, capture_output=True, text=True
    )
    meta = json.loads(res.stdout)
    with open(out_bin, "rb") as f:
        code = f.read()
    return meta, code, out_elf, out_dmod


def check_elf_with_readelf(elf_path: str, arch: str, expected_symbols):
    out = subprocess.check_output(["readelf", "-h", "-l", "--dyn-syms", "-W", elf_path], text=True)
    if arch == "arm64":
        assert "ELF64" in out, out
        assert "AArch64" in out, out
    else:
        assert "ELF32" in out, out
        assert "Machine:                           ARM" in out or "ARM" in out, out
        assert "Version5 EABI" in out, out
        assert "soft-float ABI" in out, out
    assert "DYN" in out, out
    assert "R E" in out, out
    for sym in expected_symbols:
        assert sym in out, f"Missing symbol {sym} in {elf_path}"


def check_capstone_disasm(meta, code: bytes, arch: str):
    md = Cs(CS_ARCH_ARM64 if arch == "arm64" else CS_ARCH_ARM, CS_MODE_LITTLE_ENDIAN | (0 if arch == "arm64" else CS_MODE_ARM))
    ptr_sz = 8 if arch == "arm64" else 4
    total_insns = 0
    for m in meta["methods"]:
        if not m["compiled"]:
            continue
        off = m["linkedOffset"]
        sz = m["codeBytes"]
        chunk = code[off:off + sz]
        insns = list(md.disasm(chunk, CODE_BASE + off))
        if len(insns) * 4 != sz:
            decoded_addrs = {i.address for i in insns}
            bad = [a for a in range(CODE_BASE + off, CODE_BASE + off + sz, 4) if a not in decoded_addrs]
            word = struct.unpack_from("<I", chunk, bad[0] - (CODE_BASE + off))[0]
            raise AssertionError(
                f"[{arch}] Capstone failed on {m['fullName']} at +0x{bad[0]-CODE_BASE-off:x}: word=0x{word:08x}"
            )
        total_insns += len(insns)
        # Also verify thunk instruction prefix (excluding trailing 2 literal pool pointers)
        if m["thunkBytes"] > 0:
            toff = m["linkedThunkOffset"]
            tsz = m["thunkBytes"] - 2 * ptr_sz
            tchunk = code[toff:toff + tsz]
            tinsns = list(md.disasm(tchunk, CODE_BASE + toff))
            assert len(tinsns) * 4 == tsz, f"[{arch}] Capstone failed on thunk of {m['fullName']}"
    return total_insns


class ArmSandbox:
    def __init__(self, arch: str, meta, code: bytes):
        self.arch = arch
        self.meta = meta
        self.ptr_sz = 8 if arch == "arm64" else 4
        self.mu = Uc(UC_ARCH_ARM64 if arch == "arm64" else UC_ARCH_ARM,
                     UC_MODE_LITTLE_ENDIAN | (0 if arch == "arm64" else UC_MODE_ARM))
        self.mu.mem_map(CODE_BASE, max(0x20000, ((len(code) + 0xFFF) & ~0xFFF)), UC_PROT_ALL)
        self.mu.mem_map(STUB_BASE, 0x20000, UC_PROT_ALL)
        self.mu.mem_map(DATA_BASE, 0x20000, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)

        # Enable FP/SIMD
        if arch == "arm64":
            self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        else:
            cpacr = self.mu.reg_read(UC_ARM_REG_C1_C0_2)
            self.mu.reg_write(UC_ARM_REG_C1_C0_2, cpacr | (0xF << 20))
            self.mu.reg_write(UC_ARM_REG_FPEXC, 1 << 30)

        # Apply load-time relocations into code copy
        patched = bytearray(code)
        self.ctx_addr = DATA_BASE
        self.vtable_addr = DATA_BASE + 0x100
        self.args_addr = DATA_BASE + 0x400
        self.scratch_addr = DATA_BASE + 0x800
        methods_by_idx = {m["index"]: m for m in meta["methods"]}
        for r in meta["relocs"]:
            val = self.ctx_addr if r["kind"] == "ctx" else (CODE_BASE + methods_by_idx[r["methodIndex"]]["linkedOffset"])
            struct.pack_into("<Q" if self.ptr_sz == 8 else "<I", patched, r["textOffset"], val)
        self.mu.mem_write(CODE_BASE, bytes(patched))

        # Populate DartVmContext.vtable & DartRuntimeVtable stubs
        self.mu.mem_write(self.ctx_addr, struct.pack("<Q" if self.ptr_sz == 8 else "<I", self.vtable_addr))
        for i in range(NUM_VTABLE):
            stub_pc = STUB_BASE + i * 16
            # Place a NOP + RET instruction at stub_pc (hook runs before executing stub)
            if arch == "arm64":
                self.mu.mem_write(stub_pc, struct.pack("<II", 0xD503201F, 0xD65F03C0))
            else:
                self.mu.mem_write(stub_pc, struct.pack("<II", 0xE320F000, 0xE12FFF1E))
            self.mu.mem_write(self.vtable_addr + i * self.ptr_sz,
                              struct.pack("<Q" if self.ptr_sz == 8 else "<I", stub_pc))

        self.logged = []
        self.static_fields = {}
        self.methods_by_name = {m["name"]: m for m in meta["methods"]}
        self.mu.hook_add(UC_HOOK_CODE, self._on_stub, begin=STUB_BASE, end=STUB_BASE + NUM_VTABLE * 16 - 1)

    def _on_stub(self, uc, address, size, user_data):
        if (address - STUB_BASE) % 16 != 0:
            return
        slot = (address - STUB_BASE) // 16
        if self.arch == "arm64":
            a0 = uc.reg_read(UC_ARM64_REG_X0)
            a1 = uc.reg_read(UC_ARM64_REG_X1)
            a2 = uc.reg_read(UC_ARM64_REG_X2)
            a3 = uc.reg_read(UC_ARM64_REG_X3)
        else:
            a0 = uc.reg_read(UC_ARM_REG_R0)
            a1 = uc.reg_read(UC_ARM_REG_R1)
            a2 = uc.reg_read(UC_ARM_REG_R2)
            a3 = uc.reg_read(UC_ARM_REG_R3)

        ret = 0
        if slot == 0:  # GetUserString
            ret = 0x9000 + a1
        elif slot == 1:  # InvokeMethod
            cs = self.meta["callSites"][a1]
            call_args = [struct.unpack("<Q", uc.mem_read(a2 + i * 8, 8))[0] for i in range(a3)]
            if cs["owner"] == "MelonLoader.MelonLogger" and cs["name"] == "Msg":
                s_idx = call_args[0] - 0x9000
                self.logged.append(self.meta["userStrings"][s_idx])
        elif slot == 5:  # LoadStatic
            ret = self.static_fields.get(a1, 0)
        elif slot == 6:  # StoreStatic
            val = struct.unpack("<Q", uc.mem_read(a2, 8))[0]
            self.static_fields[a1] = val
        elif slot == 15:  # MathOp
            x = struct.unpack("<Q", uc.mem_read(a2, 8))[0]
            y = struct.unpack("<Q", uc.mem_read(a2 + 8, 8))[0]
            ret = eval_math_op(a1, x, y)
        elif slot == 16:
            raise AssertionError(f"Hit unimplemented opcode trap: method={a1} il={a2} op=0x{a3:x}")
        else:
            raise AssertionError(f"Unexpected vtable slot {slot} invoked (a0={a0:#x}, a1={a1:#x})")

        if self.arch == "arm64":
            uc.reg_write(UC_ARM64_REG_X0, ret & 0xFFFFFFFFFFFFFFFF)
        else:
            uc.reg_write(UC_ARM_REG_R0, ret & 0xFFFFFFFF)
            uc.reg_write(UC_ARM_REG_R1, (ret >> 32) & 0xFFFFFFFF)

    def call(self, method_name: str, args) -> int:
        m = self.methods_by_name[method_name]
        for i, v in enumerate(args):
            self.mu.mem_write(self.args_addr + i * 8, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))
        sp = STACK_BASE + STACK_SIZE - 0x100
        entry = CODE_BASE + m["linkedOffset"]
        if self.arch == "arm64":
            self.mu.reg_write(UC_ARM64_REG_SP, sp)
            self.mu.reg_write(UC_ARM64_REG_LR, SENTINEL_RET)
            self.mu.reg_write(UC_ARM64_REG_X0, self.ctx_addr)
            self.mu.reg_write(UC_ARM64_REG_X1, self.args_addr)
            self.mu.emu_start(entry, SENTINEL_RET, timeout=5_000_000, count=200_000)
            assert self.mu.reg_read(UC_ARM64_REG_PC) == SENTINEL_RET
            assert self.mu.reg_read(UC_ARM64_REG_SP) == sp, f"ARM64 SP leaked in {method_name}"
            return self.mu.reg_read(UC_ARM64_REG_X0)
        else:
            self.mu.reg_write(UC_ARM_REG_SP, sp)
            self.mu.reg_write(UC_ARM_REG_LR, SENTINEL_RET)
            self.mu.reg_write(UC_ARM_REG_R0, self.ctx_addr)
            self.mu.reg_write(UC_ARM_REG_R1, self.args_addr)
            self.mu.emu_start(entry, SENTINEL_RET, timeout=5_000_000, count=200_000)
            assert self.mu.reg_read(UC_ARM_REG_PC) == SENTINEL_RET
            assert self.mu.reg_read(UC_ARM_REG_SP) == sp, f"ARM32 SP leaked in {method_name}"
            lo = self.mu.reg_read(UC_ARM_REG_R0)
            hi = self.mu.reg_read(UC_ARM_REG_R1)
            return lo | (hi << 32)

    def call_thunk_i32_2(self, method_name: str, a: int, b: int) -> int:
        m = self.methods_by_name[method_name]
        sp = STACK_BASE + STACK_SIZE - 0x100
        entry = CODE_BASE + m["linkedThunkOffset"]
        if self.arch == "arm64":
            self.mu.reg_write(UC_ARM64_REG_SP, sp)
            self.mu.reg_write(UC_ARM64_REG_LR, SENTINEL_RET)
            self.mu.reg_write(UC_ARM64_REG_X0, a & 0xFFFFFFFFFFFFFFFF)
            self.mu.reg_write(UC_ARM64_REG_X1, b & 0xFFFFFFFFFFFFFFFF)
            self.mu.emu_start(entry, SENTINEL_RET, count=100_000)
            assert self.mu.reg_read(UC_ARM64_REG_SP) == sp
            return s32(self.mu.reg_read(UC_ARM64_REG_X0))
        else:
            self.mu.reg_write(UC_ARM_REG_SP, sp)
            self.mu.reg_write(UC_ARM_REG_LR, SENTINEL_RET)
            self.mu.reg_write(UC_ARM_REG_R0, a & 0xFFFFFFFF)
            self.mu.reg_write(UC_ARM_REG_R1, b & 0xFFFFFFFF)
            self.mu.emu_start(entry, SENTINEL_RET, count=100_000)
            assert self.mu.reg_read(UC_ARM_REG_SP) == sp
            return s32(self.mu.reg_read(UC_ARM_REG_R0))


def verify_arch(arch: str, tmpdir: str):
    total_insns = 0

    # 1. DoubleCashMod
    meta, code, elf, _ = translate_mod(os.path.join(REPO, "samples/DoubleCashMod.dll"), arch, tmpdir)
    check_elf_with_readelf(elf, arch, ["dartmod_manifest_json", "dm_DoubleCashMod_Main__Scale_0", "dm_DoubleCashMod_Simulation_AddCash_Patch__Prefix_3"])
    total_insns += check_capstone_disasm(meta, code, arch)
    sb = ArmSandbox(arch, meta, code)
    assert math.isclose(bits_f64(sb.call("Scale", [f64_bits(42.5)])), 85.0)
    assert math.isclose(bits_f64(sb.call("ComputeBonus", [f64_bits(100.0), 10])), 200.0)
    assert math.isclose(bits_f64(sb.call("ComputeBonus", [f64_bits(100.0), 40])), 225.5)
    sb.call("OnInitializeMelon", [0x1234])
    assert sb.logged == ["Double Cash Native loaded!"], sb.logged
    # HarmonyPrefix ref double mutation
    sb.mu.mem_write(sb.scratch_addr, struct.pack("<d", 125.5))
    ret = s32(sb.call("Prefix", [sb.scratch_addr]))
    assert ret == 1
    assert math.isclose(struct.unpack("<d", sb.mu.mem_read(sb.scratch_addr, 8))[0], 251.0)

    # 2. CheapTowersMod (PE32+, recursion, switch, float clamp HarmonyPostfix)
    meta, code, elf, _ = translate_mod(os.path.join(REPO, "samples/CheapTowersMod.dll"), arch, tmpdir)
    check_elf_with_readelf(elf, arch, ["dm_CheapTowersMod_Main__Factorial_0", "dm_CheapTowersMod_Main__DiscountTier_1"])
    total_insns += check_capstone_disasm(meta, code, arch)
    sb = ArmSandbox(arch, meta, code)
    assert s32(sb.call("Factorial", [0])) == 1
    assert s32(sb.call("Factorial", [6])) == 720
    assert s32(sb.call("Factorial", [10])) == 3628800
    for tier, exp in [(0, 0), (1, 10), (2, 25), (3, 40), (4, 50), (-1, 50)]:
        got = s32(sb.call("DiscountTier", [tier]))
        assert got == exp, f"[{arch}] DiscountTier({tier})={got}, expected {exp}"
    # HarmonyPostfix ref float clamp
    sb.mu.mem_write(sb.scratch_addr, struct.pack("<f", 650.0))
    sb.call("Postfix", [sb.scratch_addr])
    assert math.isclose(struct.unpack("<f", sb.mu.mem_read(sb.scratch_addr, 4))[0], 325.0, rel_tol=1e-6)
    sb.mu.mem_write(sb.scratch_addr, struct.pack("<f", 40.0))
    sb.call("Postfix", [sb.scratch_addr])
    assert math.isclose(struct.unpack("<f", sb.mu.mem_read(sb.scratch_addr, 4))[0], 50.0, rel_tol=1e-6)

    # 3. MathBenchMod
    meta, code, elf, _ = translate_mod(os.path.join(REPO, "samples/MathBenchMod.dll"), arch, tmpdir)
    check_elf_with_readelf(elf, arch, ["dm_MathBenchMod_Bench__Fib_0", "dm_thunk_MathBenchMod_Bench__I32Add_9"])
    total_insns += check_capstone_disasm(meta, code, arch)
    sb = ArmSandbox(arch, meta, code)
    assert s32(sb.call("Fib", [0])) == 0
    assert s32(sb.call("Fib", [1])) == 1
    assert s32(sb.call("Fib", [12])) == 144
    assert s32(sb.call("DivRemSum", [23, 5])) == 403
    assert s32(sb.call("DivRemSum", [-23, 5])) == -403
    a64, b64 = 0x100000005, -0x200000003
    exp64 = (((a64 + b64) * 3 - a64) ^ (b64 << 2)) & 0xFFFFFFFFFFFFFFFF
    assert sb.call("I64Ops", [a64, b64]) == exp64
    assert s32(sb.call("I64Compare", [5, 3])) == 1
    assert s32(sb.call("I64Compare", [5, 5])) == 2
    assert s32(sb.call("I64Compare", [-5, 3])) == 4
    assert s32(sb.call("I64Compare", [1 << 40, (1 << 40) - 1])) == 1
    assert s32(sb.call("I64Compare", [(1 << 40) - 1, 1 << 40])) == 4
    x = 0x12345678
    exp_bit = ((((((x & 0xFF0F) | 0x0010) ^ 0x55) & 0xFFFFFFFF) >> 1) & 0xFF)
    if exp_bit >= 128:
        exp_bit -= 256
    assert s32(sb.call("BitShiftConv", [x])) == exp_bit - 1
    assert math.isclose(bits_f64(sb.call("DoubleMix", [15, f64_bits(4.5)])), 5.25)
    assert s32(sb.call("RefSwapSum", [19, 23])) == 84
    assert s32(sb.call("IncStatic", [7])) == 7
    assert s32(sb.call("IncStatic", [35])) == 42
    assert s32(sb.call("NaNOrderedLt", [f64_bits(1.0), f64_bits(2.0)])) == 1
    assert s32(sb.call("NaNOrderedLt", [f64_bits(float("nan")), f64_bits(2.0)])) == 0
    assert s32(sb.call("NaNOrderedLt", [f64_bits(2.0), f64_bits(float("nan"))])) == 0
    assert s32(sb.call("FloatToInt", [f64_bits(-19.75)])) == -19
    assert s32(sb.call("UnsignedDiv", [0xFFFFFFFE, 2])) == 0x7FFFFFFF
    # Native AAPCS entry thunk test
    assert sb.call_thunk_i32_2("I32Add", 100, -58) == 42

    # 4. Also verify ARM64 & ARM32 detour & Capstone decode of detour bytes
    md = Cs(CS_ARCH_ARM64 if arch == "arm64" else CS_ARCH_ARM, CS_MODE_LITTLE_ENDIAN | (0 if arch == "arm64" else CS_MODE_ARM))
    if arch == "arm64":
        detour = struct.pack("<IIQ", 0x58000050, 0xD61F0200, 0x123456789ABCDEF0)
        dins = [f"{i.mnemonic} {i.op_str}".strip() for i in md.disasm(detour[:8], 0x1000)]
        assert dins == ["ldr x16, #0x1008", "br x16"], dins
    else:
        detour = struct.pack("<II", 0xE51FF004, 0x12345678)
        dins = [f"{i.mnemonic} {i.op_str}".strip() for i in md.disasm(detour[:4], 0x1000)]
        assert dins == ["ldr pc, [pc, #-4]"], dins

    print(f"PASS [{arch:5s}]: ELF readelf valid | {total_insns} Capstone insns valid | all Unicorn execution assertions passed!")


def main():
    with tempfile.TemporaryDirectory(prefix="dartloader_verify_") as td:
        verify_arch("arm64", td)
        verify_arch("arm32", td)


if __name__ == "__main__":
    main()
