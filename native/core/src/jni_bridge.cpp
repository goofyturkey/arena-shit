#include <jni.h>

#include <dlfcn.h>
#include <string>
#include <vector>

#include "dartloader/elf_emitter.hpp"
#include "dartloader/il2cpp_bridge.hpp"
#include "dartloader/json_util.hpp"
#include "dartloader/melon_runtime.hpp"
#include "dartloader/pe_clr.hpp"
#include "dartloader/translator.hpp"

namespace {

dartloader::MelonRuntime& g_runtime() {
    static dartloader::MelonRuntime rt;
    return rt;
}

std::string from_jstring(JNIEnv* env, jstring js) {
    if (!js) return "";
    const char* chars = env->GetStringUTFChars(js, nullptr);
    if (!chars) return "";
    std::string out(chars);
    env->ReleaseStringUTFChars(js, chars);
    return out;
}

jstring to_jstring(JNIEnv* env, const std::string& s) {
    return env->NewStringUTF(s.c_str());
}

dartloader::Arch parse_arch(const std::string& s) {
    if (s == "arm32" || s == "armeabi-v7a" || s == "armv7") return dartloader::Arch::Arm32;
    return dartloader::Arch::Arm64;
}

} // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeGetVersion(JNIEnv* env, jobject) {
    return to_jstring(env, dartloader::DARTLOADER_VERSION);
}

JNIEXPORT jstring JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeGetHostAbi(JNIEnv* env, jobject) {
#if defined(__aarch64__)
    return to_jstring(env, "arm64-v8a");
#elif defined(__arm__)
    return to_jstring(env, "armeabi-v7a");
#elif defined(__x86_64__)
    return to_jstring(env, "x86_64");
#else
    return to_jstring(env, "unknown");
#endif
}

JNIEXPORT void JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeConfigure(
    JNIEnv* env, jobject, jstring modsDir, jstring cacheDir, jstring prefsDir,
    jboolean safeMode, jboolean emitAotElf) {
    dartloader::RuntimeConfig cfg;
    cfg.mods_dir = from_jstring(env, modsDir);
    cfg.cache_dir = from_jstring(env, cacheDir);
    cfg.prefs_dir = from_jstring(env, prefsDir);
    cfg.safe_mode = (safeMode == JNI_TRUE);
    cfg.emit_aot_elf = (emitAotElf == JNI_TRUE);
    g_runtime().configure(cfg);
}

JNIEXPORT jstring JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeInspectMod(
    JNIEnv* env, jobject, jstring dllPath) {
    auto res = dartloader::parse_clr_assembly_file(from_jstring(env, dllPath));
    if (!res.ok) {
        dartloader::JsonWriter j;
        j.begin_object();
        j.kv("ok", false);
        j.kv("error", res.error);
        j.end_object();
        return to_jstring(env, j.str());
    }
    return to_jstring(env, dartloader::assembly_to_json(res.assembly));
}

JNIEXPORT jstring JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeTranslateMod(
    JNIEnv* env, jobject, jstring dllPath, jstring archStr,
    jstring outDmodPath, jstring outElfPath, jboolean includeDisasm) {
    auto res = dartloader::parse_clr_assembly_file(from_jstring(env, dllPath));
    if (!res.ok) {
        dartloader::JsonWriter j;
        j.begin_object();
        j.kv("ok", false);
        j.kv("error", res.error);
        j.end_object();
        return to_jstring(env, j.str());
    }
    dartloader::TranslateOptions opts;
    opts.arch = parse_arch(from_jstring(env, archStr));
    opts.emit_native_thunks = true;
    opts.link_sibling_calls = true;
    opts.dump_disasm = (includeDisasm == JNI_TRUE);

    auto mod = dartloader::translate_assembly(res.assembly, opts);
    std::string dmod = from_jstring(env, outDmodPath);
    if (!dmod.empty()) dartloader::write_dmod(mod, dmod);
    std::string elf = from_jstring(env, outElfPath);
    if (!elf.empty()) dartloader::write_elf_shared_object(mod, elf);

    return to_jstring(env, dartloader::module_to_json(mod, includeDisasm == JNI_TRUE));
}

JNIEXPORT jboolean JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeAttachIl2Cpp(
    JNIEnv* env, jobject, jstring libIl2CppPath) {
    std::string path = from_jstring(env, libIl2CppPath);
    void* handle = nullptr;
    if (!path.empty()) {
        handle = dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL | RTLD_NOLOAD);
        if (!handle) handle = dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL);
    }
    std::string err;
    bool ok = g_runtime().attach_il2cpp(handle, &err);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeLoadMods(
    JNIEnv* env, jobject, jobjectArray dllPaths) {
    std::vector<std::string> paths;
    if (dllPaths) {
        jsize n = env->GetArrayLength(dllPaths);
        paths.reserve(static_cast<size_t>(n));
        for (jsize i = 0; i < n; ++i) {
            auto js = static_cast<jstring>(env->GetObjectArrayElement(dllPaths, i));
            paths.push_back(from_jstring(env, js));
            if (js) env->DeleteLocalRef(js);
        }
    }
    return g_runtime().load_mods(paths) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeDispatchInitialize(JNIEnv*, jobject) {
    g_runtime().dispatch_initialize();
}

JNIEXPORT void JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeDispatchLateInitialize(JNIEnv*, jobject) {
    g_runtime().dispatch_late_initialize();
}

JNIEXPORT void JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeDispatchUpdate(JNIEnv*, jobject) {
    g_runtime().dispatch_update();
}

JNIEXPORT void JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeDispatchSceneLoaded(
    JNIEnv* env, jobject, jint buildIndex, jstring sceneName) {
    g_runtime().dispatch_scene_loaded(buildIndex, from_jstring(env, sceneName));
}

JNIEXPORT void JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeDispatchQuit(JNIEnv*, jobject) {
    g_runtime().dispatch_quit();
    g_runtime().unload_all();
}

JNIEXPORT jstring JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeGetStatusJson(JNIEnv* env, jobject) {
    return to_jstring(env, g_runtime().status_json());
}

JNIEXPORT void JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeClearLogs(JNIEnv*, jobject) {
    g_runtime().clear_logs();
}

JNIEXPORT jstring JNICALL
Java_com_dartloader_launcher_nativebridge_NativeBridge_nativeInspectMetadata(
    JNIEnv* env, jobject, jstring metadataPath) {
    auto info = dartloader::inspect_global_metadata_file(from_jstring(env, metadataPath));
    dartloader::JsonWriter j;
    j.begin_object();
    j.kv("valid", info.valid);
    j.kv("version", info.version);
    j.kv("stringLiteralCount", info.string_literal_count);
    j.kv("typeDefsCount", info.type_defs_count);
    j.kv("error", info.error);
    j.end_object();
    return to_jstring(env, j.str());
}

} // extern "C"
