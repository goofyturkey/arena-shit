#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

#include "dartloader/elf_emitter.hpp"
#include "dartloader/hook_engine.hpp"
#include "dartloader/il2cpp_bridge.hpp"
#include "dartloader/melon_runtime.hpp"
#include "dartloader/pe_clr.hpp"
#include "dartloader/runtime_abi.hpp"
#include "dartloader/sha256.hpp"
#include "dartloader/translator.hpp"

using namespace dartloader;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": " #cond "\n";  \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

int main() {
    // 1. SHA-256 known vector
    CHECK(sha256_hex(reinterpret_cast<const uint8_t*>("abc"), 3) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    // 2. Reject invalid PE inputs gracefully
    {
        uint8_t junk[4] = {0, 1, 2, 3};
        auto r = parse_clr_assembly(junk, sizeof(junk));
        CHECK(!r.ok);
    }

    // 3. Parse DoubleCashMod.dll (PE32)
    auto dc = parse_clr_assembly_file("samples/DoubleCashMod.dll");
    CHECK(dc.ok);
    CHECK(!dc.assembly.is_pe32_plus);
    CHECK(dc.assembly.melon.found);
    CHECK(dc.assembly.melon.name == "Double Cash Native");
    CHECK(dc.assembly.melon.version == "1.2.0");
    CHECK(dc.assembly.melon.author == "DartLoader");
    CHECK(dc.assembly.melon.priority == 5);
    CHECK(dc.assembly.melon.targets_btd6());
    CHECK(dc.assembly.harmony_patches.size() == 1);
    CHECK(dc.assembly.harmony_patches[0].kind == HarmonyPatchKind::Prefix);
    CHECK(dc.assembly.harmony_patches[0].target_type == "Il2CppAssets.Scripts.Simulation.Simulation");
    CHECK(dc.assembly.harmony_patches[0].target_method == "AddCash");
    CHECK(dc.assembly.lifecycle_hooks.size() == 1);
    CHECK(dc.assembly.lifecycle_hooks[0] == "OnInitializeMelon");

    // 4. Parse CheapTowersMod.dll (PE32+) + dependencies
    auto ct = parse_clr_assembly_file("samples/CheapTowersMod.dll");
    CHECK(ct.ok);
    CHECK(ct.assembly.is_pe32_plus);
    CHECK(ct.assembly.melon.name == "Cheap Towers");
    CHECK(ct.assembly.melon.priority == 1);
    CHECK(ct.assembly.melon.additional_dependencies.size() == 1);
    CHECK(ct.assembly.melon.additional_dependencies[0] == "Double Cash Native");
    CHECK(ct.assembly.harmony_patches.size() == 1);
    CHECK(ct.assembly.harmony_patches[0].kind == HarmonyPatchKind::Postfix);

    // 5. Dependency sorting: Cheap Towers has lower priority (1 < 5) but depends on Double Cash Native
    {
        std::vector<MelonInfo> infos = {ct.assembly.melon, dc.assembly.melon};
        auto order = MelonRuntime::sort_mod_load_order(infos);
        CHECK(order.size() == 2);
        CHECK(infos[order[0]].name == "Double Cash Native");
        CHECK(infos[order[1]].name == "Cheap Towers");
    }

    // 6. Other-game filtering
    auto og = parse_clr_assembly_file("samples/NotForBtd6Mod.dll");
    CHECK(og.ok);
    CHECK(!og.assembly.melon.targets_btd6());

    // 7. Translate DoubleCashMod to ARM64 & ARM32 and verify ELF + DMOD round-trip
    for (Arch arch : {Arch::Arm64, Arch::Arm32}) {
        TranslateOptions opts;
        opts.arch = arch;
        opts.dump_disasm = true;
        auto mod = translate_assembly(dc.assembly, opts);
        CHECK(mod.ok);
        CHECK(mod.compiled_method_count == 4);
        CHECK(mod.coverage_percent() == 100.0);
        CHECK(!mod.text_blob.empty());
        CHECK(mod.pool.user_strings.size() == 1);
        CHECK(mod.pool.user_strings[0] == "Double Cash Native loaded!");

        auto dmod = serialize_dmod(mod);
        auto sum = inspect_dmod(dmod.data(), dmod.size());
        CHECK(sum.valid);
        CHECK(sum.arch == arch);
        CHECK(sum.text_size == mod.text_blob.size());
        CHECK(sum.sha256 == dc.assembly.sha256);

        auto elf = emit_elf_shared_object(mod);
        CHECK(elf.size() > 64);
        CHECK(elf[0] == 0x7F && elf[1] == 'E' && elf[2] == 'L' && elf[3] == 'F');
        CHECK(elf[4] == (arch == Arch::Arm64 ? 2 : 1));
    }

    // 8. IL2CPP namespace normalization & global-metadata.dat validation
    CHECK(normalize_il2cpp_type_name("Il2CppAssets.Scripts.Simulation.Simulation, Assembly-CSharp") ==
          "Assets.Scripts.Simulation.Simulation");
    CHECK(normalize_il2cpp_type_name("Il2CppNinjaKiwi.Common.TimeHelper") ==
          "NinjaKiwi.Common.TimeHelper");
    {
        uint8_t meta[32] = {};
        uint32_t sanity = 0xFAB11BAFu;
        int32_t ver = 29;
        uint32_t sl_sz = 800;
        std::memcpy(meta, &sanity, 4);
        std::memcpy(meta + 4, &ver, 4);
        std::memcpy(meta + 12, &sl_sz, 4);
        auto mi = inspect_global_metadata(meta, sizeof(meta));
        CHECK(mi.valid);
        CHECK(mi.version == 29);
        CHECK(mi.string_literal_count == 100);
    }

    // 9. Hook engine detour encodings & trampoline relocation
    {
        auto d64 = encode_arm64_detour(0x00007F1234567890ull);
        uint32_t w0 = 0, w1 = 0;
        uint64_t tgt = 0;
        std::memcpy(&w0, d64.data(), 4);
        std::memcpy(&w1, d64.data() + 4, 4);
        std::memcpy(&tgt, d64.data() + 8, 8);
        CHECK(w0 == 0x58000050u);
        CHECK(w1 == 0xD61F0200u);
        CHECK(tgt == 0x00007F1234567890ull);

        auto d32 = encode_arm32_detour(0xDEADBEEFu);
        uint32_t a0 = 0, a1 = 0;
        std::memcpy(&a0, d32.data(), 4);
        std::memcpy(&a1, d32.data() + 4, 4);
        CHECK(a0 == 0xE51FF004u);
        CHECK(a1 == 0xDEADBEEFu);

        // Relocate ARM64 `adr x0, #0x40` + `nop` + `nop` + `nop`
        uint8_t pro[16] = {};
        uint32_t adr_insn = 0x10000200u; // adr x0, #0x40
        uint32_t nop64 = 0xD503201Fu;
        std::memcpy(pro + 0, &adr_insn, 4);
        std::memcpy(pro + 4, &nop64, 4);
        std::memcpy(pro + 8, &nop64, 4);
        std::memcpy(pro + 12, &nop64, 4);
        std::vector<uint8_t> tramp;
        CHECK(build_trampoline(Arch::Arm64, pro, 16, 0x100000, 0x90000000, tramp));
        CHECK(tramp.size() >= 16 + ARM64_DETOUR_SIZE);
    }

    // 10. Runtime math helpers (negative division, shifts, fmod)
    {
        uint64_t args[2] = {static_cast<uint64_t>(-17ll), static_cast<uint64_t>(5ll)};
        CHECK(static_cast<int32_t>(execute_math_op(MathOpKind::I32SDiv, args)) == -3);
        CHECK(static_cast<int32_t>(execute_math_op(MathOpKind::I32SRem, args)) == -2);
        CHECK(static_cast<int64_t>(execute_math_op(MathOpKind::I64SDiv, args)) == -3);
        uint64_t sh[2] = {0x123456789ABCDEF0ull, 12ull};
        CHECK(execute_math_op(MathOpKind::I64ShrUn, sh) == (0x123456789ABCDEF0ull >> 12));
    }

    // 11. MelonRuntime host load & filtering (skips NotForBtd6Mod, sorts CheapTowers after DoubleCash)
    {
        MelonRuntime rt;
        RuntimeConfig cfg;
        cfg.safe_mode = false;
        rt.configure(cfg);
        CHECK(rt.load_mods({"samples/CheapTowersMod.dll", "samples/NotForBtd6Mod.dll", "samples/DoubleCashMod.dll"}));
        CHECK(rt.mods().size() == 2);
        CHECK(rt.mods()[0]->module.melon.name == "Double Cash Native");
        CHECK(rt.mods()[1]->module.melon.name == "Cheap Towers");
    }

    // 12. MelonRuntime safe mode skips all mods
    {
        MelonRuntime rt;
        RuntimeConfig cfg;
        cfg.safe_mode = true;
        rt.configure(cfg);
        CHECK(rt.load_mods({"samples/DoubleCashMod.dll"}));
        CHECK(rt.mods().empty());
    }

    std::cout << "ALL C++ CORE TESTS PASSED (12/12)\n";
    return 0;
}
