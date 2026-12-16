#include "dartloader/translator.hpp"
#include "dartloader/cil_decoder.hpp"
#include "dartloader/codegen_arm32.hpp"
#include "dartloader/codegen_arm64.hpp"
#include "dartloader/disasm.hpp"
#include "dartloader/json_util.hpp"

#include <cctype>
#include <unordered_map>

namespace dartloader {

std::string sanitize_symbol(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) out = "anon";
    return out;
}

uint32_t ConstantPool::intern_string(const std::string& s) {
    for (size_t i = 0; i < user_strings.size(); ++i) {
        if (user_strings[i] == s) return static_cast<uint32_t>(i);
    }
    user_strings.push_back(s);
    return static_cast<uint32_t>(user_strings.size() - 1);
}

uint32_t ConstantPool::add_call_site(CallSiteDesc desc) {
    for (size_t i = 0; i < call_sites.size(); ++i) {
        const auto& c = call_sites[i];
        if (c.token == desc.token && c.kind == desc.kind && c.argc == desc.argc) {
            return static_cast<uint32_t>(i);
        }
    }
    call_sites.push_back(std::move(desc));
    return static_cast<uint32_t>(call_sites.size() - 1);
}

uint32_t ConstantPool::add_field_site(FieldSiteDesc desc) {
    for (size_t i = 0; i < field_sites.size(); ++i) {
        const auto& f = field_sites[i];
        if (f.token == desc.token && f.is_static == desc.is_static) {
            return static_cast<uint32_t>(i);
        }
    }
    if (desc.is_static && desc.is_internal) {
        desc.internal_static_slot = static_field_count++;
    }
    field_sites.push_back(std::move(desc));
    return static_cast<uint32_t>(field_sites.size() - 1);
}

uint32_t ConstantPool::add_type_site(TypeSiteDesc desc) {
    for (size_t i = 0; i < type_sites.size(); ++i) {
        if (type_sites[i].token == desc.token) return static_cast<uint32_t>(i);
    }
    type_sites.push_back(std::move(desc));
    return static_cast<uint32_t>(type_sites.size() - 1);
}

const CompiledMethod* CompiledModule::find_method(const std::string& name_or_full) const {
    for (const auto& m : methods) {
        if (m.full_name == name_or_full || m.symbol_name == name_or_full) return &m;
    }
    for (const auto& m : methods) {
        if (m.name == name_or_full) return &m;
    }
    return nullptr;
}

CompiledModule translate_assembly(const ClrAssembly& asm_info, const TranslateOptions& opts) {
    CompiledModule mod;
    mod.arch = opts.arch;
    mod.assembly_name = asm_info.assembly_name;
    mod.assembly_sha256 = asm_info.sha256;
    mod.melon = asm_info.melon;
    mod.uses_btd_mod_helper = asm_info.uses_btd_mod_helper;
    mod.main_mod_type = asm_info.main_mod_type;
    mod.lifecycle_hooks = asm_info.lifecycle_hooks;
    mod.harmony_patches = asm_info.harmony_patches;

    for (const auto& w : asm_info.warnings) {
        mod.diagnostics.push_back(Diagnostic{DiagSeverity::Warning, 0, "", w});
    }

    mod.methods.reserve(asm_info.methods.size());
    for (uint32_t i = 0; i < asm_info.methods.size(); ++i) {
        const auto& m = asm_info.methods[i];
        DecodedMethod dec = decode_cil_method(asm_info, m);
        if (!dec.ok) {
            mod.diagnostics.push_back(Diagnostic{DiagSeverity::Error, 0, m.full_name(), dec.error});
            CompiledMethod skipped;
            skipped.method_index = i;
            skipped.token = m.token;
            skipped.owner_type = m.owner_full_name;
            skipped.name = m.name;
            skipped.full_name = m.full_name();
            skipped.symbol_name = "dm_" + sanitize_symbol(skipped.full_name) + "_" + std::to_string(i);
            mod.methods.push_back(std::move(skipped));
            ++mod.skipped_method_count;
            continue;
        }
        CompiledMethod cm = (opts.arch == Arch::Arm64)
                                ? compile_method_arm64(asm_info, i, dec, mod.pool, opts)
                                : compile_method_arm32(asm_info, i, dec, mod.pool, opts);
        if (cm.compiled) {
            if (opts.emit_native_thunks) {
                if (opts.arch == Arch::Arm64) emit_native_thunk_arm64(cm);
                else emit_native_thunk_arm32(cm);
            }
            if (opts.dump_disasm) {
                cm.asm_listing = disassemble_buffer(opts.arch, cm.code.data(), cm.code.size(), 0);
            }
            ++mod.compiled_method_count;
            mod.total_il_insns += cm.il_insn_count;
            mod.supported_il_insns += cm.supported_il_count;
        } else {
            ++mod.skipped_method_count;
        }
        for (const auto& d : cm.diagnostics) mod.diagnostics.push_back(d);
        mod.methods.push_back(std::move(cm));
    }

    // Link all compiled method bodies and native thunks into one contiguous `.text` blob.
    CodeBuffer linked;
    const uint32_t nop_word = (opts.arch == Arch::Arm64) ? 0xD503201Fu : 0xE320F000u;
    for (auto& cm : mod.methods) {
        if (!cm.compiled) continue;
        linked.align(16, nop_word);
        cm.linked_offset = linked.pc();
        for (size_t off = 0; off + 4 <= cm.code.size(); off += 4) {
            uint32_t w = static_cast<uint32_t>(cm.code[off]) |
                         (static_cast<uint32_t>(cm.code[off + 1]) << 8) |
                         (static_cast<uint32_t>(cm.code[off + 2]) << 16) |
                         (static_cast<uint32_t>(cm.code[off + 3]) << 24);
            linked.emit32(w);
        }
        if (!cm.thunk_code.empty()) {
            linked.align(16, nop_word);
            cm.linked_thunk_offset = linked.pc();
            for (const auto& tr : cm.thunk_relocs) {
                mod.relocs.push_back(CompiledModule::GlobalReloc{
                    cm.linked_thunk_offset + tr.offset, cm.method_index, tr.kind
                });
            }
            for (size_t off = 0; off + 4 <= cm.thunk_code.size(); off += 4) {
                uint32_t w = static_cast<uint32_t>(cm.thunk_code[off]) |
                             (static_cast<uint32_t>(cm.thunk_code[off + 1]) << 8) |
                             (static_cast<uint32_t>(cm.thunk_code[off + 2]) << 16) |
                             (static_cast<uint32_t>(cm.thunk_code[off + 3]) << 24);
                linked.emit32(w);
            }
        }
    }
    mod.text_blob = linked.take();

    // Patch intra-module sibling `bl` calls.
    for (const auto& cm : mod.methods) {
        if (!cm.compiled) continue;
        for (const auto& fx : cm.sibling_fixups) {
            if (fx.target_method_index >= mod.methods.size() || !mod.methods[fx.target_method_index].compiled) {
                mod.diagnostics.push_back(Diagnostic{
                    DiagSeverity::Error, fx.code_offset, cm.full_name,
                    "Sibling call target method index " + std::to_string(fx.target_method_index) + " was not compiled"
                });
                continue;
            }
            uint32_t from = cm.linked_offset + fx.code_offset;
            uint32_t to = mod.methods[fx.target_method_index].linked_offset;
            bool ok = (opts.arch == Arch::Arm64)
                          ? patch_arm64_bl(mod.text_blob, from, to)
                          : patch_arm32_bl(mod.text_blob, from, to);
            if (!ok) {
                mod.diagnostics.push_back(Diagnostic{
                    DiagSeverity::Error, fx.code_offset, cm.full_name,
                    "Sibling call branch out of range"
                });
            }
        }
    }

    mod.ok = true;
    return mod;
}

std::string assembly_to_json(const ClrAssembly& a) {
    JsonWriter j;
    j.begin_object();
    j.kv("ok", true);
    j.kv("assemblyName", a.assembly_name);
    j.kv("assemblyVersion", a.assembly_version);
    j.kv("runtimeVersion", a.runtime_version);
    j.kv("sha256", a.sha256);
    j.kv("isPe32Plus", a.is_pe32_plus);
    j.kv("usesBtdModHelper", a.uses_btd_mod_helper);
    j.kv("mainModType", a.main_mod_type);

    j.key("melon");
    j.begin_object();
    j.kv("found", a.melon.found);
    j.kv("name", a.melon.name.empty() ? a.assembly_name : a.melon.name);
    j.kv("version", a.melon.version);
    j.kv("author", a.melon.author);
    j.kv("downloadLink", a.melon.download_link);
    j.kv("systemType", a.melon.system_type);
    j.kv("priority", a.melon.priority);
    j.kv("colorHex", a.melon.color_hex);
    j.kv("verifyLoaderVersion", a.melon.verify_loader_version);
    j.kv("targetsBtd6", a.melon.targets_btd6());
    j.kv("isUniversal", a.melon.is_universal());
    j.key("games");
    j.begin_array();
    for (const auto& g : a.melon.games) {
        j.begin_object();
        j.kv("developer", g.developer);
        j.kv("name", g.name);
        j.end_object();
    }
    j.end_array();
    j.key("dependencies");
    j.begin_array();
    for (const auto& d : a.melon.additional_dependencies) j.value(d);
    j.end_array();
    j.end_object();

    j.key("lifecycleHooks");
    j.begin_array();
    for (const auto& h : a.lifecycle_hooks) j.value(h);
    j.end_array();

    j.key("harmonyPatches");
    j.begin_array();
    for (const auto& p : a.harmony_patches) {
        j.begin_object();
        j.kv("patchClass", p.patch_class);
        j.kv("patchMethod", p.patch_method);
        j.kv("kind", harmony_kind_name(p.kind));
        j.kv("targetType", p.target_type);
        j.kv("targetMethod", p.target_method);
        j.kv("methodType", p.method_type);
        j.kv("priority", p.priority);
        j.end_object();
    }
    j.end_array();

    j.key("assemblyRefs");
    j.begin_array();
    for (const auto& r : a.assembly_refs) j.value(r);
    j.end_array();

    j.kv("typeCount", static_cast<uint32_t>(a.type_defs.size()));
    j.kv("methodCount", static_cast<uint32_t>(a.methods.size()));

    j.key("warnings");
    j.begin_array();
    for (const auto& w : a.warnings) j.value(w);
    j.end_array();
    j.end_object();
    return j.str();
}

std::string module_to_json(const CompiledModule& mod, bool include_disasm, const std::string& filter_method) {
    JsonWriter j;
    j.begin_object();
    j.kv("ok", mod.ok);
    j.kv("error", mod.error);
    j.kv("arch", arch_name(mod.arch));
    j.kv("androidAbi", arch_android_abi(mod.arch));
    j.kv("assemblyName", mod.assembly_name);
    j.kv("sha256", mod.assembly_sha256);
    j.kv("modName", mod.melon.name.empty() ? mod.assembly_name : mod.melon.name);
    j.kv("modVersion", mod.melon.version);
    j.kv("modAuthor", mod.melon.author);
    j.kv("targetsBtd6", mod.melon.targets_btd6());
    j.kv("usesBtdModHelper", mod.uses_btd_mod_helper);
    j.kv("compiledMethods", mod.compiled_method_count);
    j.kv("skippedMethods", mod.skipped_method_count);
    j.kv("totalIlInsns", mod.total_il_insns);
    j.kv("supportedIlInsns", mod.supported_il_insns);
    j.kv("coveragePercent", mod.coverage_percent());
    j.kv("textBytes", static_cast<uint32_t>(mod.text_blob.size()));
    j.kv("stringCount", static_cast<uint32_t>(mod.pool.user_strings.size()));
    j.kv("callSiteCount", static_cast<uint32_t>(mod.pool.call_sites.size()));
    j.kv("fieldSiteCount", static_cast<uint32_t>(mod.pool.field_sites.size()));
    j.kv("harmonyPatchCount", static_cast<uint32_t>(mod.harmony_patches.size()));

    j.key("harmonyPatches");
    j.begin_array();
    for (const auto& p : mod.harmony_patches) {
        j.begin_object();
        j.kv("patchClass", p.patch_class);
        j.kv("patchMethod", p.patch_method);
        j.kv("kind", harmony_kind_name(p.kind));
        j.kv("targetType", p.target_type);
        j.kv("targetMethod", p.target_method);
        j.kv("priority", p.priority);
        j.end_object();
    }
    j.end_array();

    j.key("methods");
    j.begin_array();
    for (const auto& m : mod.methods) {
        if (!filter_method.empty() && m.name != filter_method && m.full_name != filter_method) {
            continue;
        }
        j.begin_object();
        j.kv("index", m.method_index);
        j.kv("token", m.token);
        j.kv("name", m.name);
        j.kv("fullName", m.full_name);
        j.kv("symbol", m.symbol_name);
        j.kv("compiled", m.compiled);
        j.kv("hasUnsupportedOpcodes", m.has_unsupported_opcodes);
        j.kv("ilInsnCount", m.il_insn_count);
        j.kv("supportedIlCount", m.supported_il_count);
        j.kv("argc", m.argc);
        j.kv("nlocals", m.nlocals);
        j.kv("frameSize", m.frame_size);
        j.kv("returnType", slot_type_name(m.return_type));
        j.kv("codeBytes", static_cast<uint32_t>(m.code.size()));
        j.kv("linkedOffset", m.linked_offset);
        j.kv("thunkBytes", static_cast<uint32_t>(m.thunk_code.size()));
        j.kv("linkedThunkOffset", m.linked_thunk_offset);
        if (include_disasm) {
            j.key("cil");
            j.begin_array();
            for (const auto& line : m.cil_listing) j.value(line);
            j.end_array();
            j.key("asm");
            j.begin_array();
            if (!m.asm_listing.empty()) {
                for (const auto& line : m.asm_listing) j.value(line);
            } else if (m.compiled) {
                auto lines = disassemble_buffer(mod.arch, mod.text_blob.data() + m.linked_offset, m.code.size(), m.linked_offset);
                for (const auto& line : lines) j.value(line);
            }
            j.end_array();
        }
        j.end_object();
    }
    j.end_array();

    j.key("userStrings");
    j.begin_array();
    for (const auto& s : mod.pool.user_strings) j.value(s);
    j.end_array();

    j.key("callSites");
    j.begin_array();
    for (const auto& cs : mod.pool.call_sites) {
        j.begin_object();
        j.kv("owner", cs.owner_type);
        j.kv("name", cs.name);
        j.kv("argc", cs.argc);
        j.kv("hasReturn", cs.has_return);
        j.kv("kind", cs.kind == CallKind::Call ? "call" : (cs.kind == CallKind::CallVirt ? "callvirt" : "newobj"));
        j.end_object();
    }
    j.end_array();

    j.key("relocs");
    j.begin_array();
    for (const auto& r : mod.relocs) {
        j.begin_object();
        j.kv("textOffset", r.text_offset);
        j.kv("methodIndex", r.method_index);
        j.kv("kind", r.kind == ThunkReloc::Kind::VmContextPtr ? "ctx" : "body");
        j.end_object();
    }
    j.end_array();

    j.key("diagnostics");
    j.begin_array();
    for (const auto& d : mod.diagnostics) {
        j.begin_object();
        j.kv("severity", d.severity == DiagSeverity::Error ? "error" : (d.severity == DiagSeverity::Warning ? "warning" : "info"));
        j.kv("method", d.method);
        j.kv("ilOffset", d.il_offset);
        j.kv("message", d.message);
        j.end_object();
    }
    j.end_array();
    j.end_object();
    return j.str();
}

} // namespace dartloader
