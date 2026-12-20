#include "dartloader/melon_runtime.hpp"
#include "dartloader/elf_emitter.hpp"
#include "dartloader/json_util.hpp"
#include "dartloader/pe_clr.hpp"
#include "dartloader/translator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>

#if defined(__linux__) || defined(__ANDROID__)
#include <sys/mman.h>
#include <unistd.h>
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace dartloader {

uint64_t execute_math_op(MathOpKind op, const uint64_t* args) {
    if (!args) return 0;
    auto as_f32 = [](uint64_t v) {
        uint32_t u = static_cast<uint32_t>(v & 0xFFFFFFFFull);
        float f = 0.0f;
        std::memcpy(&f, &u, 4);
        return f;
    };
    auto from_f32 = [](float f) {
        uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        return static_cast<uint64_t>(u);
    };
    auto as_f64 = [](uint64_t v) {
        double d = 0.0;
        std::memcpy(&d, &v, 8);
        return d;
    };
    auto from_f64 = [](double d) {
        uint64_t u = 0;
        std::memcpy(&u, &d, 8);
        return u;
    };

    switch (op) {
        case MathOpKind::F32Rem: return from_f32(std::fmod(as_f32(args[0]), as_f32(args[1])));
        case MathOpKind::F64Rem: return from_f64(std::fmod(as_f64(args[0]), as_f64(args[1])));
        case MathOpKind::I32SDiv: {
            int32_t a = static_cast<int32_t>(args[0]);
            int32_t b = static_cast<int32_t>(args[1]);
            if (b == 0) return 0;
            if (a == std::numeric_limits<int32_t>::min() && b == -1) return static_cast<uint64_t>(static_cast<int64_t>(a));
            return static_cast<uint64_t>(static_cast<int64_t>(a / b));
        }
        case MathOpKind::I32UDiv: {
            uint32_t a = static_cast<uint32_t>(args[0]);
            uint32_t b = static_cast<uint32_t>(args[1]);
            return b == 0 ? 0 : static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(a / b)));
        }
        case MathOpKind::I32SRem: {
            int32_t a = static_cast<int32_t>(args[0]);
            int32_t b = static_cast<int32_t>(args[1]);
            if (b == 0) return 0;
            if (a == std::numeric_limits<int32_t>::min() && b == -1) return 0;
            return static_cast<uint64_t>(static_cast<int64_t>(a % b));
        }
        case MathOpKind::I32URem: {
            uint32_t a = static_cast<uint32_t>(args[0]);
            uint32_t b = static_cast<uint32_t>(args[1]);
            return b == 0 ? 0 : static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(a % b)));
        }
        case MathOpKind::I64SDiv: {
            int64_t a = static_cast<int64_t>(args[0]);
            int64_t b = static_cast<int64_t>(args[1]);
            if (b == 0) return 0;
            if (a == std::numeric_limits<int64_t>::min() && b == -1) return static_cast<uint64_t>(a);
            return static_cast<uint64_t>(a / b);
        }
        case MathOpKind::I64UDiv:
            return args[1] == 0 ? 0 : (args[0] / args[1]);
        case MathOpKind::I64SRem: {
            int64_t a = static_cast<int64_t>(args[0]);
            int64_t b = static_cast<int64_t>(args[1]);
            if (b == 0) return 0;
            if (a == std::numeric_limits<int64_t>::min() && b == -1) return 0;
            return static_cast<uint64_t>(a % b);
        }
        case MathOpKind::I64URem:
            return args[1] == 0 ? 0 : (args[0] % args[1]);
        case MathOpKind::I64Shl:
            return args[0] << (args[1] & 63u);
        case MathOpKind::I64Shr:
            return static_cast<uint64_t>(static_cast<int64_t>(args[0]) >> (args[1] & 63u));
        case MathOpKind::I64ShrUn:
            return args[0] >> (args[1] & 63u);
        case MathOpKind::I64ToF32: return from_f32(static_cast<float>(static_cast<int64_t>(args[0])));
        case MathOpKind::U64ToF32: return from_f32(static_cast<float>(args[0]));
        case MathOpKind::I64ToF64: return from_f64(static_cast<double>(static_cast<int64_t>(args[0])));
        case MathOpKind::U64ToF64: return from_f64(static_cast<double>(args[0]));
        case MathOpKind::F32ToI64: return static_cast<uint64_t>(static_cast<int64_t>(as_f32(args[0])));
        case MathOpKind::F32ToU64: return static_cast<uint64_t>(as_f32(args[0]));
        case MathOpKind::F64ToI64: return static_cast<uint64_t>(static_cast<int64_t>(as_f64(args[0])));
        case MathOpKind::F64ToU64: return static_cast<uint64_t>(as_f64(args[0]));
        default: return 0;
    }
}

namespace {

std::string to_lower_copy(const std::string& s) {
    std::string r = s;
    for (char& c : r) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return r;
}

const char* level_str(LogLevel l) {
    switch (l) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}

#if defined(__aarch64__)
constexpr bool kHostMatchesArm64 = true;
constexpr bool kHostMatchesArm32 = false;
#elif defined(__arm__)
constexpr bool kHostMatchesArm64 = false;
constexpr bool kHostMatchesArm32 = true;
#else
constexpr bool kHostMatchesArm64 = false;
constexpr bool kHostMatchesArm32 = false;
#endif

struct HarmonyCallback {
    LoadedMod* mod = nullptr;
    CanonicalMethodFn fn = nullptr;
    HarmonyPatchKind kind = HarmonyPatchKind::Prefix;
    int32_t priority = 400;
    uint32_t argc = 0;
    bool returns_bool = false;
    std::vector<bool> arg_is_byref;
};

using HarmonyOrigFn = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                    uintptr_t, uintptr_t, uintptr_t, uintptr_t);

struct HarmonyChain {
    HarmonyOrigFn original = nullptr;
    std::vector<HarmonyCallback> prefixes;
    std::vector<HarmonyCallback> postfixes;
};

constexpr size_t kMaxHarmonyChains = 64;
std::mutex g_harmony_mu;
std::unordered_map<void*, size_t> g_harmony_target_slot;
HarmonyChain g_harmony_chains[kMaxHarmonyChains];
size_t g_harmony_next_slot = 0;

uintptr_t dispatch_harmony_slot(size_t slot, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                                uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7) {
    HarmonyChain ch;
    {
        std::lock_guard<std::mutex> lk(g_harmony_mu);
        if (slot >= kMaxHarmonyChains) return 0;
        ch = g_harmony_chains[slot];
    }
    uint64_t raw[8] = {a0, a1, a2, a3, a4, a5, a6, a7};
    bool run_orig = true;
    for (const auto& cb : ch.prefixes) {
        uint64_t call_args[8] = {};
        for (uint32_t i = 0; i < cb.argc && i < 8; ++i) {
            call_args[i] = (i < cb.arg_is_byref.size() && cb.arg_is_byref[i])
                               ? reinterpret_cast<uintptr_t>(&raw[i])
                               : raw[i];
        }
        uint64_t r = cb.fn(&cb.mod->ctx, call_args);
        if (cb.returns_bool && (r & 0xFFu) == 0) {
            run_orig = false;
            break;
        }
    }
    uint64_t result = 0;
    if (run_orig && ch.original) {
        result = ch.original(static_cast<uintptr_t>(raw[0]), static_cast<uintptr_t>(raw[1]),
                             static_cast<uintptr_t>(raw[2]), static_cast<uintptr_t>(raw[3]),
                             static_cast<uintptr_t>(raw[4]), static_cast<uintptr_t>(raw[5]),
                             static_cast<uintptr_t>(raw[6]), static_cast<uintptr_t>(raw[7]));
    }
    for (const auto& cb : ch.postfixes) {
        uint64_t call_args[8] = {};
        for (uint32_t i = 0; i < cb.argc && i < 8; ++i) {
            call_args[i] = (i < cb.arg_is_byref.size() && cb.arg_is_byref[i])
                               ? reinterpret_cast<uintptr_t>(&result)
                               : raw[i];
        }
        cb.fn(&cb.mod->ctx, call_args);
    }
    return static_cast<uintptr_t>(result);
}

template <size_t Slot>
uintptr_t harmony_trampoline_entry(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                                   uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7) {
    return dispatch_harmony_slot(Slot, a0, a1, a2, a3, a4, a5, a6, a7);
}

template <size_t... Is>
constexpr std::array<HarmonyOrigFn, sizeof...(Is)> make_harmony_table(std::index_sequence<Is...>) {
    return {&harmony_trampoline_entry<Is>...};
}

const auto kHarmonyEntries = make_harmony_table(std::make_index_sequence<kMaxHarmonyChains>{});

} // namespace

MelonRuntime::MelonRuntime() = default;
MelonRuntime::~MelonRuntime() { unload_all(); }

void MelonRuntime::configure(const RuntimeConfig& cfg) {
    config_ = cfg;
    log(LogLevel::Info, "DartLoader",
        std::string("Configured runtime v") + DARTLOADER_VERSION +
        " | target=" + arch_android_abi(config_.host_arch) +
        (config_.safe_mode ? " | SAFE MODE" : ""));
}

bool MelonRuntime::attach_il2cpp(void* libil2cpp_handle, std::string* error) {
    bool ok = il2cpp_.attach(libil2cpp_handle, error);
    log(ok ? LogLevel::Info : LogLevel::Warn, "IL2CPP", il2cpp_.status_summary());
    return ok;
}

std::vector<size_t> MelonRuntime::sort_mod_load_order(const std::vector<MelonInfo>& infos) {
    size_t n = infos.size();
    std::unordered_map<std::string, size_t> name_to_idx;
    for (size_t i = 0; i < n; ++i) {
        if (!infos[i].name.empty()) name_to_idx[to_lower_copy(infos[i].name)] = i;
    }
    std::vector<std::vector<size_t>> adj(n);
    std::vector<size_t> indeg(n, 0);
    for (size_t i = 0; i < n; ++i) {
        for (const auto& dep : infos[i].additional_dependencies) {
            auto it = name_to_idx.find(to_lower_copy(dep));
            if (it != name_to_idx.end() && it->second != i) {
                adj[it->second].push_back(i);
                ++indeg[i];
            }
        }
    }
    auto cmp = [&](size_t a, size_t b) {
        if (infos[a].priority != infos[b].priority) return infos[a].priority > infos[b].priority;
        return infos[a].name > infos[b].name;
    };
    std::priority_queue<size_t, std::vector<size_t>, decltype(cmp)> pq(cmp);
    for (size_t i = 0; i < n; ++i) if (indeg[i] == 0) pq.push(i);

    std::vector<size_t> order;
    order.reserve(n);
    std::vector<bool> seen(n, false);
    while (!pq.empty()) {
        size_t u = pq.top();
        pq.pop();
        seen[u] = true;
        order.push_back(u);
        for (size_t v : adj[u]) {
            if (--indeg[v] == 0) pq.push(v);
        }
    }
    // Break any dependency cycle deterministically
    for (size_t i = 0; i < n; ++i) {
        if (!seen[i]) order.push_back(i);
    }
    return order;
}

bool MelonRuntime::load_mods(const std::vector<std::string>& dll_paths) {
    unload_all();
    if (config_.safe_mode) {
        log(LogLevel::Warn, "MelonRuntime", "Safe mode active — skipping all mods.");
        return true;
    }

    struct Pending {
        std::string path;
        ClrAssembly asm_info;
    };
    std::vector<Pending> parsed;
    std::vector<MelonInfo> infos;

    for (const auto& p : dll_paths) {
        auto pr = parse_clr_assembly_file(p);
        if (!pr.ok) {
            log(LogLevel::Error, "MelonRuntime", "Failed to parse " + p + ": " + pr.error);
            continue;
        }
        if (pr.assembly.melon.found && !pr.assembly.melon.targets_btd6()) {
            log(LogLevel::Warn, "MelonRuntime",
                "Skipping '" + pr.assembly.melon.name + "' — targets a different game, not BloonsTD6.");
            continue;
        }
        if (pr.assembly.melon.is_universal() && !config_.allow_universal_mods) {
            continue;
        }
        infos.push_back(pr.assembly.melon);
        parsed.push_back(Pending{p, std::move(pr.assembly)});
    }

    auto order = sort_mod_load_order(infos);
    TranslateOptions opts;
    opts.arch = config_.host_arch;
    opts.emit_native_thunks = true;
    opts.link_sibling_calls = true;
    opts.emit_il_map = true;

    for (size_t idx : order) {
        const auto& item = parsed[idx];
        auto lm = std::make_unique<LoadedMod>();
        lm->dll_path = item.path;
        lm->module = translate_assembly(item.asm_info, opts);
        lm->static_fields.assign(lm->module.pool.static_field_count, 0);
        lm->ctx.vtable = &runtime_vtable();
        lm->ctx.mod_instance = lm.get();
        lm->ctx.runtime = this;
        lm->ctx.const_pool = &lm->module.pool;
        lm->ctx.static_fields = lm->static_fields.data();
        lm->ctx.last_exception = &lm->last_exception;
        lm->managed_instance = next_handle_++;

        if (!config_.cache_dir.empty() && !lm->module.assembly_sha256.empty()) {
            std::string short_hash = lm->module.assembly_sha256.substr(0, 16);
            std::string base = config_.cache_dir + "/" + short_hash + "_" + arch_name(opts.arch);
            write_dmod(lm->module, base + ".dmod");
            if (config_.emit_aot_elf) {
                write_elf_shared_object(lm->module, base + ".so");
            }
        }

        bool can_exec = (opts.arch == Arch::Arm64 && kHostMatchesArm64) ||
                        (opts.arch == Arch::Arm32 && kHostMatchesArm32);
        if (can_exec && !lm->module.text_blob.empty()) {
            if (map_mod_executable(*lm)) {
                bind_lifecycle_methods(*lm);
                install_harmony_patches(*lm);
            }
        } else {
            lm->hooks_pending = static_cast<uint32_t>(lm->module.harmony_patches.size());
        }

        std::string label = lm->module.melon.name.empty() ? lm->module.assembly_name : lm->module.melon.name;
        log(LogLevel::Info, "MelonRuntime",
            "Loaded " + label + " v" + lm->module.melon.version +
            " -> " + std::to_string(lm->module.compiled_method_count) + " methods (" +
            std::to_string(lm->module.text_blob.size()) + " bytes " + arch_name(opts.arch) +
            ", " + std::to_string(static_cast<int>(lm->module.coverage_percent())) + "% IL coverage)");
        mods_.push_back(std::move(lm));
    }
    return true;
}

bool MelonRuntime::map_mod_executable(LoadedMod& mod) {
    // Copy text blob, patch load-time thunk relocations, then map with strict W^X (RW -> RX).
    std::vector<uint8_t> patched = mod.module.text_blob;
#if defined(__linux__) || defined(__ANDROID__)
    // Allocate RW buffer first to obtain its final base address for canonical body relocs.
    long pg = sysconf(_SC_PAGESIZE);
    size_t page_sz = pg > 0 ? static_cast<size_t>(pg) : 4096u;
    size_t alloc_sz = (patched.size() + page_sz - 1) & ~(page_sz - 1);
    void* mem = HookEngine::alloc_wx_code(patched.data(), patched.size(), &alloc_sz);
    if (!mem) {
        mod.load_error = "Failed to map executable memory page for translated mod";
        log(LogLevel::Error, "MelonRuntime", mod.load_error);
        return false;
    }
    mod.exec_mem = mem;
    mod.exec_mem_size = alloc_sz;
    mod.ctx.module_base = reinterpret_cast<uintptr_t>(mem);
    // Re-apply relocations against the exact mapped base address
    if (!mod.module.relocs.empty()) {
        // Flip temporarily RW -> patch -> RX
        if (mprotect(mem, alloc_sz, PROT_READ | PROT_WRITE) == 0) {
            uint8_t* base = static_cast<uint8_t*>(mem);
            for (const auto& r : mod.module.relocs) {
                uintptr_t val = 0;
                if (r.kind == ThunkReloc::Kind::VmContextPtr) {
                    val = reinterpret_cast<uintptr_t>(&mod.ctx);
                } else if (r.method_index < mod.module.methods.size()) {
                    val = reinterpret_cast<uintptr_t>(base + mod.module.methods[r.method_index].linked_offset);
                }
                if (r.text_offset + sizeof(uintptr_t) <= patched.size()) {
                    std::memcpy(base + r.text_offset, &val, sizeof(uintptr_t));
                }
            }
            mprotect(mem, alloc_sz, PROT_READ | PROT_EXEC);
#if defined(__aarch64__) || defined(__arm__)
            __builtin___clear_cache(static_cast<char*>(mem), static_cast<char*>(mem) + patched.size());
#endif
        }
    }
    mod.loaded_executable = true;
    return true;
#else
    (void)mod;
    return false;
#endif
}

void MelonRuntime::bind_lifecycle_methods(LoadedMod& mod) {
    if (!mod.loaded_executable || !mod.exec_mem) return;
    uint8_t* base = static_cast<uint8_t*>(mod.exec_mem);
    for (const auto& m : mod.module.methods) {
        if (!m.compiled) continue;
        if (!mod.module.main_mod_type.empty() && m.owner_type != mod.module.main_mod_type) continue;
        auto fn = reinterpret_cast<CanonicalMethodFn>(base + m.linked_offset);
        if (m.name == "OnInitializeMelon" || m.name == "OnApplicationStart") mod.fn_on_init = fn;
        else if (m.name == "OnLateInitializeMelon" || m.name == "OnApplicationLateStart") mod.fn_on_late_init = fn;
        else if (m.name == "OnUpdate") mod.fn_on_update = fn;
        else if (m.name == "OnSceneWasLoaded") mod.fn_on_scene_loaded = fn;
        else if (m.name == "OnApplicationQuit" || m.name == "OnDeinitializeMelon") mod.fn_on_quit = fn;
    }
}

void MelonRuntime::install_harmony_patches(LoadedMod& mod) {
    for (const auto& p : mod.module.harmony_patches) {
        if (p.kind == HarmonyPatchKind::Transpiler) {
            log(LogLevel::Warn, "Harmony", "Skipping unsupported transpiler " + p.patch_class + "::" + p.patch_method);
            continue;
        }
        if (!il2cpp_.is_attached()) {
            ++mod.hooks_pending;
            continue;
        }
        int argc = static_cast<int>(p.arg_types.size());
        void* mi = il2cpp_.find_method(p.target_type, p.target_method, argc > 0 ? argc : -1);
        if (!mi) {
            log(LogLevel::Warn, "Harmony",
                "Could not resolve IL2CPP target " + p.target_type + "::" + p.target_method);
            ++mod.hooks_pending;
            continue;
        }
        void* target_ptr = il2cpp_.get_method_pointer(mi);
        if (!target_ptr || p.patch_method_index >= mod.module.methods.size()) {
            ++mod.hooks_pending;
            continue;
        }
        const auto& cm = mod.module.methods[p.patch_method_index];
        if (!cm.compiled) {
            ++mod.hooks_pending;
            continue;
        }

        HarmonyCallback cb;
        cb.mod = &mod;
        cb.fn = reinterpret_cast<CanonicalMethodFn>(static_cast<uint8_t*>(mod.exec_mem) + cm.linked_offset);
        cb.kind = p.kind;
        cb.priority = p.priority;
        cb.argc = cm.argc;
        cb.returns_bool = (cm.return_type == SlotType::I32);
        for (SlotType st : cm.arg_types) cb.arg_is_byref.push_back(st == SlotType::ByRef);

        std::string label = p.patch_class + "::" + p.patch_method + " -> " + p.target_type + "::" + p.target_method;
        std::lock_guard<std::mutex> lk(g_harmony_mu);
        auto it = g_harmony_target_slot.find(target_ptr);
        size_t slot = 0;
        if (it == g_harmony_target_slot.end()) {
            if (g_harmony_next_slot >= kMaxHarmonyChains) {
                log(LogLevel::Error, "Harmony", "Exceeded max Harmony hook chains (" + std::to_string(kMaxHarmonyChains) + ")");
                ++mod.hooks_pending;
                continue;
            }
            slot = g_harmony_next_slot;
            void* tramp = nullptr;
            std::string err;
            if (!hooks_.install(label, target_ptr, reinterpret_cast<void*>(kHarmonyEntries[slot]), &tramp, &err)) {
                ++mod.hooks_pending;
                log(LogLevel::Error, "Harmony", "Failed hook " + label + ": " + err);
                continue;
            }
            g_harmony_chains[slot] = HarmonyChain{};
            g_harmony_chains[slot].original = reinterpret_cast<HarmonyOrigFn>(tramp);
            g_harmony_target_slot[target_ptr] = slot;
            ++g_harmony_next_slot;
        } else {
            slot = it->second;
        }
        auto& vec = (p.kind == HarmonyPatchKind::Prefix) ? g_harmony_chains[slot].prefixes
                                                         : g_harmony_chains[slot].postfixes;
        vec.push_back(std::move(cb));
        std::stable_sort(vec.begin(), vec.end(),
                         [](const HarmonyCallback& a, const HarmonyCallback& b) { return a.priority > b.priority; });
        ++mod.hooks_installed;
        log(LogLevel::Info, "Harmony", std::string("Hooked [") + harmony_kind_name(p.kind) + "] " + label);
    }
}

void MelonRuntime::unload_all() {
    hooks_.uninstall_all();
    {
        std::lock_guard<std::mutex> lk(g_harmony_mu);
        g_harmony_target_slot.clear();
        for (auto& ch : g_harmony_chains) ch = HarmonyChain{};
        g_harmony_next_slot = 0;
    }
    for (auto& m : mods_) {
        if (m->exec_mem) {
            HookEngine::free_wx_code(m->exec_mem, m->exec_mem_size);
            m->exec_mem = nullptr;
            m->loaded_executable = false;
        }
    }
    mods_.clear();
}

void MelonRuntime::dispatch_initialize() {
    for (auto& m : mods_) {
        if (m->fn_on_init) {
            uint64_t args[1] = {m->managed_instance};
            m->fn_on_init(&m->ctx, args);
        }
    }
}

void MelonRuntime::dispatch_late_initialize() {
    for (auto& m : mods_) {
        if (m->fn_on_late_init) {
            uint64_t args[1] = {m->managed_instance};
            m->fn_on_late_init(&m->ctx, args);
        }
    }
}

void MelonRuntime::dispatch_update() {
    for (auto& m : mods_) {
        if (m->fn_on_update) {
            uint64_t args[1] = {m->managed_instance};
            m->fn_on_update(&m->ctx, args);
        }
    }
}

void MelonRuntime::dispatch_scene_loaded(int32_t build_index, const std::string& scene_name) {
    uint64_t s_handle = il2cpp_.is_attached()
                            ? reinterpret_cast<uintptr_t>(il2cpp_.create_string_utf8(scene_name))
                            : alloc_synthetic_string(scene_name);
    for (auto& m : mods_) {
        if (m->fn_on_scene_loaded) {
            uint64_t args[3] = {m->managed_instance, static_cast<uint64_t>(static_cast<int64_t>(build_index)), s_handle};
            m->fn_on_scene_loaded(&m->ctx, args);
        }
    }
}

void MelonRuntime::dispatch_quit() {
    for (auto& m : mods_) {
        if (m->fn_on_quit) {
            uint64_t args[1] = {m->managed_instance};
            m->fn_on_quit(&m->ctx, args);
        }
    }
}

uint64_t MelonRuntime::alloc_synthetic_string(const std::string& s) {
    std::lock_guard<std::mutex> lk(heap_mu_);
    uint64_t h = next_handle_++;
    synthetic_strings_[h] = s;
    return h;
}

std::string MelonRuntime::resolve_handle_string(uint64_t handle) const {
    if (handle == 0) return "";
    {
        std::lock_guard<std::mutex> lk(heap_mu_);
        auto it = synthetic_strings_.find(handle);
        if (it != synthetic_strings_.end()) return it->second;
    }
    if (il2cpp_.is_attached()) {
        return il2cpp_.read_string_utf8(reinterpret_cast<void*>(static_cast<uintptr_t>(handle)));
    }
    return "<obj:0x" + std::to_string(handle) + ">";
}

uint64_t MelonRuntime::handle_invoke(LoadedMod& mod, uint32_t call_site_idx, uint64_t* args, uint32_t argc) {
    if (call_site_idx >= mod.module.pool.call_sites.size()) return 0;
    const auto& cs = mod.module.pool.call_sites[call_site_idx];
    const std::string& tag = mod.module.melon.name.empty() ? mod.module.assembly_name : mod.module.melon.name;

    // Built-in MelonLoader compatibility shim
    if (cs.owner_type == "MelonLoader.MelonLogger" || cs.owner_type == "MelonLoader.MelonLogger+Instance") {
        uint32_t msg_idx = (cs.owner_type.find("Instance") != std::string::npos) ? 1u : 0u;
        std::string msg = (msg_idx < argc) ? resolve_handle_string(args[msg_idx]) : "";
        LogLevel lvl = LogLevel::Info;
        if (cs.name == "Warning") lvl = LogLevel::Warn;
        else if (cs.name == "Error" || cs.name == "BigError") lvl = LogLevel::Error;
        log(lvl, tag, msg);
        return 0;
    }
    if (cs.name == "get_LoggerInstance") {
        return mod.managed_instance;
    }
    if (cs.name == ".ctor" &&
        (cs.owner_type == "System.Object" || cs.owner_type == "MelonLoader.MelonMod" ||
         cs.owner_type == "MelonLoader.MelonBase" || cs.owner_type == "BTD_Mod_Helper.BloonsTD6Mod" ||
         cs.owner_type == "HarmonyLib.Harmony")) {
        return cs.kind == CallKind::NewObj ? next_handle_++ : 0;
    }
    if (cs.owner_type == "System.Console" && cs.name == "WriteLine") {
        std::string msg = (argc > 0) ? resolve_handle_string(args[0]) : "";
        log(LogLevel::Info, tag, msg);
        return 0;
    }
    if (cs.owner_type == "System.String" && cs.name == "Concat") {
        std::string joined;
        for (uint32_t i = 0; i < argc; ++i) joined += resolve_handle_string(args[i]);
        return il2cpp_.is_attached()
                   ? reinterpret_cast<uintptr_t>(il2cpp_.create_string_utf8(joined))
                   : alloc_synthetic_string(joined);
    }
    if (cs.owner_type == "System.String" && cs.name == "IsNullOrEmpty") {
        return (argc == 0 || resolve_handle_string(args[0]).empty()) ? 1ull : 0ull;
    }
    if (cs.owner_type == "System.Math" || cs.owner_type == "System.MathF") {
        auto as_d = [](uint64_t v) { double d; std::memcpy(&d, &v, 8); return d; };
        auto to_d = [](double d) { uint64_t v; std::memcpy(&v, &d, 8); return v; };
        auto as_f = [](uint64_t v) { uint32_t u = static_cast<uint32_t>(v); float f; std::memcpy(&f, &u, 4); return f; };
        auto to_f = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return static_cast<uint64_t>(u); };
        bool is_f = (cs.owner_type == "System.MathF" || cs.return_type == SlotType::F32);
        if (cs.name == "Abs" && argc >= 1) return is_f ? to_f(std::fabs(as_f(args[0]))) : to_d(std::fabs(as_d(args[0])));
        if (cs.name == "Min" && argc >= 2) return is_f ? to_f(std::min(as_f(args[0]), as_f(args[1]))) : to_d(std::min(as_d(args[0]), as_d(args[1])));
        if (cs.name == "Max" && argc >= 2) return is_f ? to_f(std::max(as_f(args[0]), as_f(args[1]))) : to_d(std::max(as_d(args[0]), as_d(args[1])));
        if (cs.name == "Floor" && argc >= 1) return is_f ? to_f(std::floor(as_f(args[0]))) : to_d(std::floor(as_d(args[0])));
        if (cs.name == "Ceiling" && argc >= 1) return is_f ? to_f(std::ceil(as_f(args[0]))) : to_d(std::ceil(as_d(args[0])));
        if (cs.name == "Sqrt" && argc >= 1) return is_f ? to_f(std::sqrt(as_f(args[0]))) : to_d(std::sqrt(as_d(args[0])));
        if (cs.name == "Pow" && argc >= 2) return to_d(std::pow(as_d(args[0]), as_d(args[1])));
    }

    // Forward to live Unity IL2CPP runtime when attached
    if (il2cpp_.is_attached()) {
        il2cpp_.ensure_thread_attached();
        bool has_this = (cs.kind == CallKind::CallVirt) ||
                        (!cs.arg_types.empty() && cs.kind == CallKind::Call && cs.name.rfind("get_", 0) == 0);
        int il_argc = static_cast<int>(has_this && argc > 0 ? argc - 1 : argc);
        void* mi = il2cpp_.find_method(cs.owner_type, cs.name, il_argc);
        if (!mi && has_this) {
            has_this = false;
            mi = il2cpp_.find_method(cs.owner_type, cs.name, static_cast<int>(argc));
        }
        if (mi) {
            void* inst = has_this && argc > 0 ? reinterpret_cast<void*>(static_cast<uintptr_t>(args[0])) : nullptr;
            if (cs.kind == CallKind::NewObj) {
                void* klass = il2cpp_.find_class(cs.owner_type);
                inst = il2cpp_.alloc_object(klass);
            }
            uint32_t start = has_this ? 1u : 0u;
            std::vector<void*> pptrs;
            for (uint32_t i = start; i < argc; ++i) {
                SlotType st = (i < cs.arg_types.size()) ? cs.arg_types[i] : SlotType::Ptr;
                if (st == SlotType::Ptr) pptrs.push_back(reinterpret_cast<void*>(static_cast<uintptr_t>(args[i])));
                else pptrs.push_back(&args[i]);
            }
            void* exc = nullptr;
            void* ret = il2cpp_.invoke_runtime(mi, inst, pptrs.empty() ? nullptr : pptrs.data(), &exc);
            if (exc) {
                log(LogLevel::Error, tag, "IL2CPP exception invoking " + cs.owner_type + "::" + cs.name);
            }
            if (cs.kind == CallKind::NewObj) return reinterpret_cast<uintptr_t>(inst);
            return reinterpret_cast<uintptr_t>(ret);
        }
    }

    log(LogLevel::Debug, tag, "Unresolved external call: " + cs.owner_type + "::" + cs.name);
    return 0;
}

const DartRuntimeVtable& MelonRuntime::runtime_vtable() {
    static const DartRuntimeVtable vt = {
        // get_user_string
        [](DartVmContext* ctx, uint32_t idx) -> uint64_t {
            if (!ctx || !ctx->mod_instance || !ctx->runtime) return 0;
            auto* mod = static_cast<LoadedMod*>(ctx->mod_instance);
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            if (idx >= mod->module.pool.user_strings.size()) return 0;
            if (mod->interned_string_handles.size() != mod->module.pool.user_strings.size()) {
                mod->interned_string_handles.assign(mod->module.pool.user_strings.size(), 0);
            }
            if (mod->interned_string_handles[idx] == 0) {
                const auto& s = mod->module.pool.user_strings[idx];
                mod->interned_string_handles[idx] = rt->il2cpp_.is_attached()
                    ? reinterpret_cast<uintptr_t>(rt->il2cpp_.create_string_utf8(s))
                    : rt->alloc_synthetic_string(s);
            }
            return mod->interned_string_handles[idx];
        },
        // invoke_method
        [](DartVmContext* ctx, uint32_t cs_idx, uint64_t* args, uint32_t argc) -> uint64_t {
            if (!ctx || !ctx->mod_instance || !ctx->runtime) return 0;
            return static_cast<MelonRuntime*>(ctx->runtime)->handle_invoke(
                *static_cast<LoadedMod*>(ctx->mod_instance), cs_idx, args, argc);
        },
        // load_field
        [](DartVmContext* ctx, uint32_t fs_idx, uint64_t* obj_slot) -> uint64_t {
            if (!ctx || !obj_slot || *obj_slot == 0) return 0;
            auto* mod = static_cast<LoadedMod*>(ctx->mod_instance);
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            if (fs_idx >= mod->module.pool.field_sites.size()) return 0;
            const auto& fs = mod->module.pool.field_sites[fs_idx];
            int32_t off = rt->il2cpp_.find_field_offset(fs.owner_type, fs.name);
            if (off < 0) return 0;
            uint8_t* ptr = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(*obj_slot)) + off;
            uint64_t val = 0;
            if (fs.value_type == SlotType::I32 || fs.value_type == SlotType::F32) std::memcpy(&val, ptr, 4);
            else if (fs.value_type == SlotType::I64 || fs.value_type == SlotType::F64) std::memcpy(&val, ptr, 8);
            else { uintptr_t p = 0; std::memcpy(&p, ptr, sizeof(p)); val = p; }
            return val;
        },
        // store_field
        [](DartVmContext* ctx, uint32_t fs_idx, uint64_t* pair) {
            if (!ctx || !pair || pair[0] == 0) return;
            auto* mod = static_cast<LoadedMod*>(ctx->mod_instance);
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            if (fs_idx >= mod->module.pool.field_sites.size()) return;
            const auto& fs = mod->module.pool.field_sites[fs_idx];
            int32_t off = rt->il2cpp_.find_field_offset(fs.owner_type, fs.name);
            if (off < 0) return;
            uint8_t* ptr = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(pair[0])) + off;
            if (fs.value_type == SlotType::I32 || fs.value_type == SlotType::F32) std::memcpy(ptr, &pair[1], 4);
            else if (fs.value_type == SlotType::I64 || fs.value_type == SlotType::F64) std::memcpy(ptr, &pair[1], 8);
            else { uintptr_t p = static_cast<uintptr_t>(pair[1]); std::memcpy(ptr, &p, sizeof(p)); }
        },
        // load_field_addr
        [](DartVmContext* ctx, uint32_t fs_idx, uint64_t* obj_slot) -> uint64_t {
            if (!ctx || !obj_slot || *obj_slot == 0) return 0;
            auto* mod = static_cast<LoadedMod*>(ctx->mod_instance);
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            if (fs_idx >= mod->module.pool.field_sites.size()) return 0;
            const auto& fs = mod->module.pool.field_sites[fs_idx];
            int32_t off = rt->il2cpp_.find_field_offset(fs.owner_type, fs.name);
            return off >= 0 ? (*obj_slot + static_cast<uint64_t>(off)) : 0;
        },
        // load_static
        [](DartVmContext* ctx, uint32_t fs_idx) -> uint64_t {
            auto* mod = static_cast<LoadedMod*>(ctx->mod_instance);
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            if (fs_idx >= mod->module.pool.field_sites.size()) return 0;
            const auto& fs = mod->module.pool.field_sites[fs_idx];
            if (fs.is_internal && fs.internal_static_slot < mod->static_fields.size()) {
                return mod->static_fields[fs.internal_static_slot];
            }
            uint64_t v = 0;
            if (void* fi = rt->il2cpp_.find_field_info(fs.owner_type, fs.name)) {
                rt->il2cpp_.get_static_field_value(fi, &v);
            }
            return v;
        },
        // store_static
        [](DartVmContext* ctx, uint32_t fs_idx, uint64_t* val_slot) {
            if (!val_slot) return;
            auto* mod = static_cast<LoadedMod*>(ctx->mod_instance);
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            if (fs_idx >= mod->module.pool.field_sites.size()) return;
            const auto& fs = mod->module.pool.field_sites[fs_idx];
            if (fs.is_internal && fs.internal_static_slot < mod->static_fields.size()) {
                mod->static_fields[fs.internal_static_slot] = *val_slot;
                return;
            }
            if (void* fi = rt->il2cpp_.find_field_info(fs.owner_type, fs.name)) {
                rt->il2cpp_.set_static_field_value(fi, val_slot);
            }
        },
        // load_static_addr
        [](DartVmContext* ctx, uint32_t fs_idx) -> uint64_t {
            auto* mod = static_cast<LoadedMod*>(ctx->mod_instance);
            if (fs_idx >= mod->module.pool.field_sites.size()) return 0;
            const auto& fs = mod->module.pool.field_sites[fs_idx];
            if (fs.is_internal && fs.internal_static_slot < mod->static_fields.size()) {
                return reinterpret_cast<uintptr_t>(&mod->static_fields[fs.internal_static_slot]);
            }
            return 0;
        },
        // new_array
        [](DartVmContext* ctx, uint32_t ts_idx, uint32_t length) -> uint64_t {
            auto* mod = static_cast<LoadedMod*>(ctx->mod_instance);
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            if (rt->il2cpp_.is_attached() && ts_idx < mod->module.pool.type_sites.size()) {
                void* k = rt->il2cpp_.find_class(mod->module.pool.type_sites[ts_idx].full_name);
                if (k) return reinterpret_cast<uintptr_t>(rt->il2cpp_.new_array(k, length));
            }
            std::lock_guard<std::mutex> lk(rt->heap_mu_);
            uint64_t h = rt->next_handle_++;
            rt->synthetic_arrays_[h].assign(length, 0);
            return h;
        },
        // load_length
        [](DartVmContext* ctx, uint64_t* arr_slot) -> uint64_t {
            if (!arr_slot || *arr_slot == 0) return 0;
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            {
                std::lock_guard<std::mutex> lk(rt->heap_mu_);
                auto it = rt->synthetic_arrays_.find(*arr_slot);
                if (it != rt->synthetic_arrays_.end()) return it->second.size();
            }
            return rt->il2cpp_.array_length(reinterpret_cast<void*>(static_cast<uintptr_t>(*arr_slot)));
        },
        // load_elem
        [](DartVmContext* ctx, uint32_t, uint64_t* pair) -> uint64_t {
            if (!pair) return 0;
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            std::lock_guard<std::mutex> lk(rt->heap_mu_);
            auto it = rt->synthetic_arrays_.find(pair[0]);
            if (it != rt->synthetic_arrays_.end() && pair[1] < it->second.size()) {
                return it->second[static_cast<size_t>(pair[1])];
            }
            return 0;
        },
        // store_elem
        [](DartVmContext* ctx, uint32_t, uint64_t* triple) {
            if (!triple) return;
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            std::lock_guard<std::mutex> lk(rt->heap_mu_);
            auto it = rt->synthetic_arrays_.find(triple[0]);
            if (it != rt->synthetic_arrays_.end() && triple[1] < it->second.size()) {
                it->second[static_cast<size_t>(triple[1])] = triple[2];
            }
        },
        // load_elem_addr
        [](DartVmContext* ctx, uint32_t, uint64_t* pair) -> uint64_t {
            if (!pair) return 0;
            auto* rt = static_cast<MelonRuntime*>(ctx->runtime);
            std::lock_guard<std::mutex> lk(rt->heap_mu_);
            auto it = rt->synthetic_arrays_.find(pair[0]);
            if (it != rt->synthetic_arrays_.end() && pair[1] < it->second.size()) {
                return reinterpret_cast<uintptr_t>(&it->second[static_cast<size_t>(pair[1])]);
            }
            return 0;
        },
        // type_op
        [](DartVmContext* ctx, uint32_t op_kind, uint32_t ts_idx, uint64_t* val_slot) -> uint64_t {
            auto kind = static_cast<TypeOpKind>(op_kind);
            if (kind == TypeOpKind::SizeOf) return 8;
            if (kind == TypeOpKind::Box || kind == TypeOpKind::UnboxAny ||
                kind == TypeOpKind::CastClass || kind == TypeOpKind::IsInst) {
                return val_slot ? *val_slot : 0;
            }
            (void)ctx; (void)ts_idx;
            return 0;
        },
        // throw_ex
        [](DartVmContext* ctx, uint32_t, uint64_t* ex_slot) {
            if (ctx && ctx->last_exception && ex_slot) *ctx->last_exception = *ex_slot;
            if (ctx && ctx->runtime) {
                static_cast<MelonRuntime*>(ctx->runtime)->log(LogLevel::Error, "Exception", "Managed exception thrown in translated mod method");
            }
        },
        // math_op
        [](DartVmContext*, uint32_t op_kind, uint64_t* args) -> uint64_t {
            return execute_math_op(static_cast<MathOpKind>(op_kind), args);
        },
        // unimplemented
        [](DartVmContext* ctx, uint32_t method_idx, uint32_t il_offset, uint32_t opcode) {
            if (!ctx || !ctx->runtime) return;
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Hit unimplemented CIL opcode 0x%04X at method#%u IL_%04X", opcode, method_idx, il_offset);
            static_cast<MelonRuntime*>(ctx->runtime)->log(LogLevel::Warn, "Translator", buf);
        },
    };
    return vt;
}

void MelonRuntime::log(LogLevel level, const std::string& tag, const std::string& message) {
#if defined(__ANDROID__)
    int prio = ANDROID_LOG_INFO;
    if (level == LogLevel::Debug) prio = ANDROID_LOG_DEBUG;
    else if (level == LogLevel::Warn) prio = ANDROID_LOG_WARN;
    else if (level == LogLevel::Error) prio = ANDROID_LOG_ERROR;
    __android_log_print(prio, ("DartLoader/" + tag).c_str(), "%s", message.c_str());
#endif
    std::lock_guard<std::mutex> lk(log_mu_);
    logs_.push_back(LogEntry{next_seq_++, level, tag, message});
    if (logs_.size() > 2000) {
        logs_.erase(logs_.begin(), logs_.begin() + 400);
    }
}

std::vector<LogEntry> MelonRuntime::recent_logs(uint64_t since_seq, size_t max_count) const {
    std::lock_guard<std::mutex> lk(log_mu_);
    std::vector<LogEntry> out;
    for (const auto& e : logs_) {
        if (e.seq > since_seq) out.push_back(e);
    }
    if (out.size() > max_count) {
        out.erase(out.begin(), out.end() - static_cast<std::ptrdiff_t>(max_count));
    }
    return out;
}

void MelonRuntime::clear_logs() {
    std::lock_guard<std::mutex> lk(log_mu_);
    logs_.clear();
}

std::string MelonRuntime::status_json() const {
    JsonWriter j;
    j.begin_object();
    j.kv("version", DARTLOADER_VERSION);
    j.kv("hostArch", arch_name(config_.host_arch));
    j.kv("hostAbi", arch_android_abi(config_.host_arch));
    j.kv("safeMode", config_.safe_mode);
    j.kv("il2cppAttached", il2cpp_.is_attached());
    j.kv("il2cppStatus", il2cpp_.status_summary());
    j.kv("activeHooks", static_cast<uint32_t>(hooks_.active_count()));
    j.key("mods");
    j.begin_array();
    for (const auto& m : mods_) {
        j.begin_object();
        j.kv("name", m->module.melon.name.empty() ? m->module.assembly_name : m->module.melon.name);
        j.kv("version", m->module.melon.version);
        j.kv("author", m->module.melon.author);
        j.kv("loadedExecutable", m->loaded_executable);
        j.kv("compiledMethods", m->module.compiled_method_count);
        j.kv("textBytes", static_cast<uint32_t>(m->module.text_blob.size()));
        j.kv("coveragePercent", m->module.coverage_percent());
        j.kv("hooksInstalled", m->hooks_installed);
        j.kv("hooksPending", m->hooks_pending);
        j.kv("error", m->load_error);
        j.end_object();
    }
    j.end_array();
    j.key("logs");
    j.begin_array();
    auto recent = recent_logs(0, 120);
    for (const auto& e : recent) {
        j.begin_object();
        j.kv("seq", e.seq);
        j.kv("level", level_str(e.level));
        j.kv("tag", e.tag);
        j.kv("message", e.message);
        j.end_object();
    }
    j.end_array();
    j.end_object();
    return j.str();
}

} // namespace dartloader
