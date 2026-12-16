#include "dartloader/il2cpp_bridge.hpp"

#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

#if defined(__linux__) || defined(__ANDROID__)
#include <dlfcn.h>
#endif

namespace dartloader {

namespace {

inline uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

template <typename Fn>
void resolve_sym(void* handle, const char* name, Fn& out, uint32_t& resolved, uint32_t& total) {
    ++total;
#if defined(__linux__) || defined(__ANDROID__)
    void* sym = dlsym(handle ? handle : RTLD_DEFAULT, name);
    if (sym) {
        out = reinterpret_cast<Fn>(sym);
        ++resolved;
    }
#else
    (void)handle; (void)name; out = nullptr; (void)resolved;
#endif
}

} // namespace

GlobalMetadataInfo inspect_global_metadata(const uint8_t* data, size_t size) {
    GlobalMetadataInfo info;
    if (!data || size < 16) {
        info.error = "global-metadata.dat is too small";
        return info;
    }
    info.sanity = rd32(data);
    info.version = static_cast<int32_t>(rd32(data + 4));
    if (info.sanity != 0xFAB11BAFu) {
        info.error = "Invalid IL2CPP global-metadata sanity (expected 0xFAB11BAF)";
        return info;
    }
    if (info.version < 16 || info.version > 40) {
        info.error = "Unrecognized IL2CPP metadata version: " + std::to_string(info.version);
        return info;
    }
    if (size >= 16) {
        uint32_t sl_count_bytes = rd32(data + 12);
        info.string_literal_count = sl_count_bytes / 8u;
    }
    // Approximate typeDefinitions / images header fields (offset varies slightly across v24-v31)
    if (size >= 256) {
        info.images_offset = rd32(data + 176);
        info.images_size = rd32(data + 180);
        uint32_t td_sz = rd32(data + 164);
        info.type_defs_count = td_sz / 88u;
    }
    info.valid = true;
    return info;
}

GlobalMetadataInfo inspect_global_metadata_file(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        GlobalMetadataInfo info;
        info.error = "Unable to open global-metadata.dat at " + path;
        return info;
    }
    std::vector<uint8_t> hdr(512, 0);
    ifs.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
    return inspect_global_metadata(hdr.data(), static_cast<size_t>(ifs.gcount()));
}

std::string normalize_il2cpp_type_name(const std::string& managed_type) {
    // Strip assembly qualification if present
    auto comma = managed_type.find(',');
    std::string s = (comma == std::string::npos) ? managed_type : managed_type.substr(0, comma);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    // MelonLoader 0.6+ Il2CppInterop prefixes game & BCL namespaces with "Il2Cpp"
    static const char* kPrefixes[] = {
        "Il2CppAssets.", "Il2CppNinjaKiwi.", "Il2CppSystem.", "Il2CppTMPro.",
        "Il2CppUnityEngine.", "Il2CppMono.", "Il2CppInterop.Runtime.InteropTypes."
    };
    for (const char* pfx : kPrefixes) {
        size_t len = std::strlen(pfx);
        if (s.compare(0, len, pfx) == 0 && std::strncmp(pfx, "Il2CppInterop", 13) != 0) {
            return s.substr(6); // remove "Il2Cpp"
        }
    }
    // Also handle generic `Il2Cpp.` prefix
    if (s.compare(0, 7, "Il2Cpp.") == 0) {
        return s.substr(7);
    }
    return s;
}

void split_namespace_and_name(const std::string& full_name, std::string& out_ns, std::string& out_name) {
    auto dot = full_name.rfind('.');
    if (dot == std::string::npos) {
        out_ns.clear();
        out_name = full_name;
    } else {
        out_ns = full_name.substr(0, dot);
        out_name = full_name.substr(dot + 1);
    }
}

bool Il2CppBridge::attach(void* dlopen_handle_or_null, std::string* error) {
    handle_ = dlopen_handle_or_null;
    resolved_exports_ = 0;
    total_exports_ = 0;
    class_cache_.clear();
    method_cache_.clear();
    field_cache_.clear();

    resolve_sym(handle_, "il2cpp_domain_get", domain_get_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_domain_get_assemblies", domain_get_assemblies_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_assembly_get_image", assembly_get_image_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_image_get_name", image_get_name_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_class_from_name", class_from_name_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_class_get_method_from_name", class_get_method_from_name_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_class_get_field_from_name", class_get_field_from_name_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_field_get_offset", field_get_offset_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_field_static_get_value", field_static_get_value_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_field_static_set_value", field_static_set_value_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_object_new", object_new_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_runtime_object_init", runtime_object_init_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_runtime_invoke", runtime_invoke_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_string_new", string_new_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_string_chars", string_chars_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_string_length", string_length_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_array_new", array_new_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_array_length", array_length_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_resolve_icall", resolve_icall_, resolved_exports_, total_exports_);
    resolve_sym(handle_, "il2cpp_thread_attach", thread_attach_, resolved_exports_, total_exports_);

    attached_ = (domain_get_ && domain_get_assemblies_ && assembly_get_image_ &&
                 class_from_name_ && class_get_method_from_name_);
    if (!attached_ && error) {
        *error = "Required libil2cpp.so exports missing (resolved " +
                 std::to_string(resolved_exports_) + "/" + std::to_string(total_exports_) + ")";
    }
    return attached_;
}

std::string Il2CppBridge::status_summary() const {
    std::ostringstream oss;
    oss << (attached_ ? "attached" : "detached")
        << " (" << resolved_exports_ << "/" << total_exports_ << " exports)";
    return oss.str();
}

void* Il2CppBridge::ensure_thread_attached() const {
    if (!domain_get_ || !thread_attach_) return nullptr;
    void* dom = domain_get_();
    return dom ? thread_attach_(dom) : nullptr;
}

void* Il2CppBridge::find_class(const std::string& managed_full_name) {
    if (!attached_) return nullptr;
    std::string norm = normalize_il2cpp_type_name(managed_full_name);
    if (auto it = class_cache_.find(norm); it != class_cache_.end()) return it->second;

    std::string ns, name;
    split_namespace_and_name(norm, ns, name);
    void* dom = domain_get_();
    if (!dom) return nullptr;
    size_t count = 0;
    void** asms = domain_get_assemblies_(dom, &count);
    for (size_t i = 0; i < count; ++i) {
        void* img = assembly_get_image_(asms[i]);
        if (!img) continue;
        void* klass = class_from_name_(img, ns.c_str(), name.c_str());
        if (klass) {
            class_cache_[norm] = klass;
            return klass;
        }
    }
    return nullptr;
}

void* Il2CppBridge::find_method(const std::string& managed_full_name, const std::string& method_name, int arg_count) {
    if (!attached_) return nullptr;
    std::string key = normalize_il2cpp_type_name(managed_full_name) + "::" + method_name + "/" + std::to_string(arg_count);
    if (auto it = method_cache_.find(key); it != method_cache_.end()) return it->second;
    void* klass = find_class(managed_full_name);
    if (!klass) return nullptr;
    void* m = class_get_method_from_name_(klass, method_name.c_str(), arg_count);
    if (m) method_cache_[key] = m;
    return m;
}

void* Il2CppBridge::get_method_pointer(void* method_info) const {
    if (!method_info) return nullptr;
    // In Unity IL2CPP (v21-v31), `Il2CppMethodPointer methodPointer` is the first field of MethodInfo.
    return *reinterpret_cast<void**>(method_info);
}

void* Il2CppBridge::find_field_info(const std::string& managed_full_name, const std::string& field_name) {
    if (!attached_ || !class_get_field_from_name_) return nullptr;
    std::string key = normalize_il2cpp_type_name(managed_full_name) + "::" + field_name;
    if (auto it = field_cache_.find(key); it != field_cache_.end()) return it->second;
    void* klass = find_class(managed_full_name);
    if (!klass) return nullptr;
    void* f = class_get_field_from_name_(klass, field_name.c_str());
    if (f) field_cache_[key] = f;
    return f;
}

int32_t Il2CppBridge::find_field_offset(const std::string& managed_full_name, const std::string& field_name) {
    if (!field_get_offset_) return -1;
    void* f = find_field_info(managed_full_name, field_name);
    return f ? static_cast<int32_t>(field_get_offset_(f)) : -1;
}

void* Il2CppBridge::create_string_utf8(const std::string& s) const {
    return string_new_ ? string_new_(s.c_str()) : nullptr;
}

std::string Il2CppBridge::read_string_utf8(void* il2cpp_str) const {
    if (!il2cpp_str || !string_chars_ || !string_length_) return "";
    int32_t len = string_length_(il2cpp_str);
    uint16_t* chars = string_chars_(il2cpp_str);
    if (!chars || len <= 0) return "";
    std::string out;
    out.reserve(static_cast<size_t>(len));
    for (int32_t i = 0; i < len; ++i) {
        uint16_t c = chars[i];
        if (c < 0x80) out.push_back(static_cast<char>(c));
        else if (c < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

void* Il2CppBridge::invoke_runtime(void* method_info, void* instance, void** params, void** exc) const {
    if (!runtime_invoke_ || !method_info) return nullptr;
    return runtime_invoke_(method_info, instance, params, exc);
}

void* Il2CppBridge::resolve_icall(const std::string& name) const {
    return resolve_icall_ ? resolve_icall_(name.c_str()) : nullptr;
}

void* Il2CppBridge::alloc_object(void* klass) const {
    return (object_new_ && klass) ? object_new_(klass) : nullptr;
}

void Il2CppBridge::runtime_object_init(void* obj) const {
    if (runtime_object_init_ && obj) runtime_object_init_(obj);
}

void* Il2CppBridge::new_array(void* element_class, uintptr_t length) const {
    return (array_new_ && element_class) ? array_new_(element_class, length) : nullptr;
}

uintptr_t Il2CppBridge::array_length(void* arr) const {
    return (array_length_ && arr) ? array_length_(arr) : 0;
}

bool Il2CppBridge::get_static_field_value(void* field_info, void* out_buf) const {
    if (!field_static_get_value_ || !field_info || !out_buf) return false;
    field_static_get_value_(field_info, out_buf);
    return true;
}

bool Il2CppBridge::set_static_field_value(void* field_info, const void* in_buf) const {
    if (!field_static_set_value_ || !field_info || !in_buf) return false;
    field_static_set_value_(field_info, const_cast<void*>(in_buf));
    return true;
}

} // namespace dartloader
