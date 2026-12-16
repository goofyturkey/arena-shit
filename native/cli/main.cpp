#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "dartloader/cil_decoder.hpp"
#include "dartloader/disasm.hpp"
#include "dartloader/elf_emitter.hpp"
#include "dartloader/il2cpp_bridge.hpp"
#include "dartloader/pe_clr.hpp"
#include "dartloader/translator.hpp"

namespace {

void print_usage() {
    std::cout
        << "DartLoader CLI v" << dartloader::DARTLOADER_VERSION
        << " — BTD6 MelonLoader CIL -> Native ARM64/ARM32 Translator\n\n"
        << "Usage:\n"
        << "  dartloader-cli inspect <mod.dll> [--json] [--cil]\n"
        << "  dartloader-cli translate <mod.dll> --arch <arm64|arm32> [options]\n"
        << "      --out-elf <file.so>    Write standalone ET_DYN ELF64/ELF32 shared object\n"
        << "      --out-dmod <file.dmod> Write DartLoader AOT cache container\n"
        << "      --out-bin <file.bin>   Write raw linked .text machine code blob\n"
        << "      --method <Name>        Filter output to a single method\n"
        << "      --disasm               Include CIL and ARM disassembly\n"
        << "      --no-thunks            Skip native AAPCS wrapper thunks\n"
        << "      --no-sibling-link      Disable direct intra-mod BL call linking\n"
        << "      --strict               Fail methods containing unsupported CIL opcodes\n"
        << "      --json                 Emit machine-readable JSON\n"
        << "  dartloader-cli verify-metadata <global-metadata.dat>\n";
}

bool write_raw(const std::string& path, const std::vector<uint8_t>& data) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        print_usage();
        return 1;
    }
    std::string cmd = argv[1];
    std::string input = argv[2];

    if (cmd == "inspect") {
        bool as_json = false;
        bool show_cil = false;
        for (int i = 3; i < argc; ++i) {
            if (std::strcmp(argv[i], "--json") == 0) as_json = true;
            else if (std::strcmp(argv[i], "--cil") == 0) show_cil = true;
        }
        auto res = dartloader::parse_clr_assembly_file(input);
        if (!res.ok) {
            std::cerr << "Error: " << res.error << "\n";
            return 2;
        }
        if (as_json) {
            std::cout << dartloader::assembly_to_json(res.assembly) << "\n";
            return 0;
        }
        const auto& a = res.assembly;
        std::cout << "Assembly: " << a.assembly_name << " (" << a.assembly_version << ")\n"
                  << "Runtime:  " << a.runtime_version << " | " << (a.is_pe32_plus ? "PE32+" : "PE32") << "\n"
                  << "SHA-256:  " << a.sha256 << "\n";
        if (a.melon.found) {
            std::cout << "MelonMod: " << a.melon.name << " v" << a.melon.version
                      << " by " << a.melon.author << " (priority=" << a.melon.priority << ")\n"
                      << "Targets:  " << (a.melon.is_universal() ? "Universal" : "");
            for (size_t i = 0; i < a.melon.games.size(); ++i) {
                if (i > 0) std::cout << ", ";
                std::cout << a.melon.games[i].developer << " / " << a.melon.games[i].name;
            }
            std::cout << " [BTD6=" << (a.melon.targets_btd6() ? "yes" : "no") << "]\n";
        } else {
            std::cout << "MelonMod: <no MelonInfo attribute>\n";
        }
        std::cout << "Types:    " << a.type_defs.size() << " | Methods: " << a.methods.size()
                  << " | Harmony patches: " << a.harmony_patches.size() << "\n";
        if (!a.lifecycle_hooks.empty()) {
            std::cout << "Hooks:    ";
            for (size_t i = 0; i < a.lifecycle_hooks.size(); ++i) {
                if (i > 0) std::cout << ", ";
                std::cout << a.lifecycle_hooks[i];
            }
            std::cout << "\n";
        }
        for (const auto& p : a.harmony_patches) {
            std::cout << "  [Harmony" << dartloader::harmony_kind_name(p.kind) << "] "
                      << p.patch_class << "::" << p.patch_method << " -> "
                      << p.target_type << "::" << p.target_method << "\n";
        }
        for (const auto& w : a.warnings) {
            std::cout << "  WARN: " << w << "\n";
        }
        if (show_cil) {
            for (const auto& m : a.methods) {
                if (!m.has_body) continue;
                std::cout << "\n--- " << m.full_name() << " (" << m.il_bytes.size() << " IL bytes) ---\n";
                auto dec = dartloader::decode_cil_method(a, m);
                for (const auto& in : dec.insns) {
                    std::cout << "  " << dartloader::format_cil_insn(a, in) << "\n";
                }
            }
        }
        return 0;
    }

    if (cmd == "translate") {
        dartloader::TranslateOptions opts;
        std::string out_elf, out_dmod, out_bin, filter_method;
        bool as_json = false;
        for (int i = 3; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--arch" && i + 1 < argc) {
                std::string v = argv[++i];
                if (v == "arm32" || v == "armeabi-v7a") opts.arch = dartloader::Arch::Arm32;
                else if (v == "arm64" || v == "arm64-v8a") opts.arch = dartloader::Arch::Arm64;
                else { std::cerr << "Unknown arch: " << v << "\n"; return 1; }
            } else if (arg == "--out-elf" && i + 1 < argc) out_elf = argv[++i];
            else if (arg == "--out-dmod" && i + 1 < argc) out_dmod = argv[++i];
            else if (arg == "--out-bin" && i + 1 < argc) out_bin = argv[++i];
            else if (arg == "--method" && i + 1 < argc) filter_method = argv[++i];
            else if (arg == "--disasm") opts.dump_disasm = true;
            else if (arg == "--no-thunks") opts.emit_native_thunks = false;
            else if (arg == "--no-sibling-link") opts.link_sibling_calls = false;
            else if (arg == "--strict") opts.strict_opcodes = true;
            else if (arg == "--json") as_json = true;
        }
        auto pr = dartloader::parse_clr_assembly_file(input);
        if (!pr.ok) {
            std::cerr << "Error: " << pr.error << "\n";
            return 2;
        }
        auto mod = dartloader::translate_assembly(pr.assembly, opts);
        std::string err;
        if (!out_elf.empty() && !dartloader::write_elf_shared_object(mod, out_elf, &err)) {
            std::cerr << "Error writing ELF: " << err << "\n";
            return 3;
        }
        if (!out_dmod.empty() && !dartloader::write_dmod(mod, out_dmod, &err)) {
            std::cerr << "Error writing DMOD: " << err << "\n";
            return 3;
        }
        if (!out_bin.empty() && !write_raw(out_bin, mod.text_blob)) {
            std::cerr << "Error writing raw bin: " << out_bin << "\n";
            return 3;
        }
        if (as_json) {
            std::cout << dartloader::module_to_json(mod, opts.dump_disasm, filter_method) << "\n";
            return 0;
        }
        std::cout << "Translated " << mod.assembly_name << " -> "
                  << dartloader::arch_android_abi(mod.arch) << "\n"
                  << "Methods:  " << mod.compiled_method_count << " compiled, "
                  << mod.skipped_method_count << " skipped\n"
                  << "Coverage: " << mod.supported_il_insns << "/" << mod.total_il_insns
                  << " CIL insns (" << mod.coverage_percent() << "%)\n"
                  << "Code:     " << mod.text_blob.size() << " bytes | "
                  << mod.pool.user_strings.size() << " strings | "
                  << mod.pool.call_sites.size() << " call sites | "
                  << mod.relocs.size() << " thunk relocs\n";
        for (const auto& m : mod.methods) {
            if (!filter_method.empty() && m.name != filter_method && m.full_name != filter_method) continue;
            if (!m.compiled) continue;
            std::cout << "\n[" << m.symbol_name << "] " << m.full_name
                      << " @ 0x" << std::hex << m.linked_offset << std::dec
                      << " (" << m.code.size() << " bytes, frame=" << m.frame_size << ")\n";
            if (opts.dump_disasm) {
                for (const auto& line : m.cil_listing) std::cout << "  ; " << line << "\n";
                auto dis = dartloader::disassemble_buffer(mod.arch, mod.text_blob.data() + m.linked_offset, m.code.size(), m.linked_offset);
                for (const auto& line : dis) std::cout << "  " << line << "\n";
            }
        }
        return 0;
    }

    if (cmd == "verify-metadata") {
        auto info = dartloader::inspect_global_metadata_file(input);
        if (!info.valid) {
            std::cerr << "Invalid metadata: " << info.error << "\n";
            return 2;
        }
        std::cout << "Valid IL2CPP global-metadata.dat | version=" << info.version
                  << " | stringLiterals~=" << info.string_literal_count
                  << " | typeDefs~=" << info.type_defs_count << "\n";
        return 0;
    }

    print_usage();
    return 1;
}
