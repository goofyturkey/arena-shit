#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "dartloader/codegen.hpp"
#include "dartloader/hook_engine.hpp"
#include "dartloader/il2cpp_bridge.hpp"
#include "dartloader/runtime_abi.hpp"

namespace dartloader {

enum class LogLevel : uint8_t {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
};

struct LogEntry {
    uint64_t seq = 0;
    LogLevel level = LogLevel::Info;
    std::string tag;
    std::string message;
};

struct LoadedMod {
    std::string dll_path;
    CompiledModule module;
    bool loaded_executable = false;
    void* exec_mem = nullptr;
    size_t exec_mem_size = 0;
    std::vector<uint64_t> static_fields;
    std::vector<uint64_t> interned_string_handles;
    DartVmContext ctx = {};
    uint64_t last_exception = 0;
    uint32_t hooks_installed = 0;
    uint32_t hooks_pending = 0;
    std::string load_error;

    // Lifecycle method pointers (null if mod does not override or arch differs from host)
    CanonicalMethodFn fn_on_init = nullptr;
    CanonicalMethodFn fn_on_late_init = nullptr;
    CanonicalMethodFn fn_on_update = nullptr;
    CanonicalMethodFn fn_on_scene_loaded = nullptr;
    CanonicalMethodFn fn_on_quit = nullptr;

    // Managed instance object handle (or synthetic dummy handle when running headless)
    uint64_t managed_instance = 0;
};

struct RuntimeConfig {
    std::string mods_dir;
    std::string cache_dir;
    std::string prefs_dir;
    bool safe_mode = false;
    bool allow_universal_mods = true;
    bool emit_aot_elf = false;
    Arch host_arch =
#if defined(__aarch64__)
        Arch::Arm64;
#elif defined(__arm__)
        Arch::Arm32;
#else
        Arch::Arm64;
#endif
};

class MelonRuntime {
public:
    MelonRuntime();
    ~MelonRuntime();

    void configure(const RuntimeConfig& cfg);
    bool attach_il2cpp(void* libil2cpp_handle, std::string* error = nullptr);

    // Loads, parses, dependency-sorts, translates, maps (W^X on matching ARM arch), and
    // registers Harmony patches for the given list of enabled `.dll` paths.
    bool load_mods(const std::vector<std::string>& dll_paths);
    void unload_all();

    void dispatch_initialize();
    void dispatch_late_initialize();
    void dispatch_update();
    void dispatch_scene_loaded(int32_t build_index, const std::string& scene_name);
    void dispatch_quit();

    void log(LogLevel level, const std::string& tag, const std::string& message);
    std::vector<LogEntry> recent_logs(uint64_t since_seq = 0, size_t max_count = 250) const;
    void clear_logs();

    std::string status_json() const;
    const Il2CppBridge& il2cpp() const { return il2cpp_; }
    const HookEngine& hooks() const { return hooks_; }
    const std::vector<std::unique_ptr<LoadedMod>>& mods() const { return mods_; }

    // Vtable trampoline callbacks invoked by translated ARM64/ARM32 code.
    static const DartRuntimeVtable& runtime_vtable();

    // Resolves deterministic load order using MelonPriority + MelonAdditionalDependencies.
    static std::vector<size_t> sort_mod_load_order(const std::vector<MelonInfo>& infos);

private:
    bool map_mod_executable(LoadedMod& mod);
    void install_harmony_patches(LoadedMod& mod);
    void bind_lifecycle_methods(LoadedMod& mod);
    uint64_t handle_invoke(LoadedMod& mod, uint32_t call_site_idx, uint64_t* args, uint32_t argc);
    std::string resolve_handle_string(uint64_t handle) const;
    uint64_t alloc_synthetic_string(const std::string& s);

    RuntimeConfig config_;
    Il2CppBridge il2cpp_;
    HookEngine hooks_;
    std::vector<std::unique_ptr<LoadedMod>> mods_;

    mutable std::mutex log_mu_;
    std::vector<LogEntry> logs_;
    uint64_t next_seq_ = 1;

    // Fallback in-memory storage for headless/unattached MelonPreferences & synthetic strings
    mutable std::mutex heap_mu_;
    std::unordered_map<std::string, std::string> prefs_;
    std::unordered_map<uint64_t, std::string> synthetic_strings_;
    std::unordered_map<uint64_t, std::vector<uint64_t>> synthetic_arrays_;
    uint64_t next_handle_ = 0xD0000001ull;
};

} // namespace dartloader
