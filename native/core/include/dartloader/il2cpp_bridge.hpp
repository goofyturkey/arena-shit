#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace dartloader {

struct GlobalMetadataInfo {
    bool valid = false;
    uint32_t sanity = 0;
    int32_t version = 0;
    uint32_t string_literal_count = 0;
    uint32_t images_offset = 0;
    uint32_t images_size = 0;
    uint32_t type_defs_count = 0;
    std::string error;
};

GlobalMetadataInfo inspect_global_metadata(const uint8_t* data, size_t size);
GlobalMetadataInfo inspect_global_metadata_file(const std::string& path);

// Strips MelonLoader 0.6+ Il2CppInterop prefix so e.g. `Il2CppAssets.Scripts.Simulation.Simulation`
// resolves against `Assets.Scripts.Simulation.Simulation` inside libil2cpp.so.
std::string normalize_il2cpp_type_name(const std::string& managed_type);
void split_namespace_and_name(const std::string& full_name, std::string& out_ns, std::string& out_name);

class Il2CppBridge {
public:
    bool attach(void* dlopen_handle_or_null, std::string* error = nullptr);
    bool is_attached() const { return attached_; }
    std::string status_summary() const;

    void* ensure_thread_attached() const;
    void* find_class(const std::string& managed_full_name);
    void* find_method(const std::string& managed_full_name, const std::string& method_name, int arg_count);
    void* get_method_pointer(void* method_info) const;
    int32_t find_field_offset(const std::string& managed_full_name, const std::string& field_name);
    void* find_field_info(const std::string& managed_full_name, const std::string& field_name);
    void* create_string_utf8(const std::string& s) const;
    std::string read_string_utf8(void* il2cpp_str) const;
    void* invoke_runtime(void* method_info, void* instance, void** params, void** exc) const;
    void* resolve_icall(const std::string& name) const;
    void* alloc_object(void* klass) const;
    void runtime_object_init(void* obj) const;
    void* new_array(void* element_class, uintptr_t length) const;
    uintptr_t array_length(void* arr) const;
    bool get_static_field_value(void* field_info, void* out_buf) const;
    bool set_static_field_value(void* field_info, const void* in_buf) const;

    uint32_t resolved_export_count() const { return resolved_exports_; }
    uint32_t total_export_count() const { return total_exports_; }

private:
    bool attached_ = false;
    void* handle_ = nullptr;
    uint32_t resolved_exports_ = 0;
    uint32_t total_exports_ = 0;

    // Function pointers resolved via dlsym from libil2cpp.so
    void* (*domain_get_)() = nullptr;
    void** (*domain_get_assemblies_)(void* domain, size_t* size) = nullptr;
    void* (*assembly_get_image_)(void* assembly) = nullptr;
    const char* (*image_get_name_)(void* image) = nullptr;
    void* (*class_from_name_)(void* image, const char* ns, const char* name) = nullptr;
    void* (*class_get_method_from_name_)(void* klass, const char* name, int args_count) = nullptr;
    void* (*class_get_field_from_name_)(void* klass, const char* name) = nullptr;
    size_t (*field_get_offset_)(void* field) = nullptr;
    void (*field_static_get_value_)(void* field, void* value) = nullptr;
    void (*field_static_set_value_)(void* field, void* value) = nullptr;
    void* (*object_new_)(void* klass) = nullptr;
    void (*runtime_object_init_)(void* obj) = nullptr;
    void* (*runtime_invoke_)(void* method, void* obj, void** params, void** exc) = nullptr;
    void* (*string_new_)(const char* str) = nullptr;
    uint16_t* (*string_chars_)(void* str) = nullptr;
    int32_t (*string_length_)(void* str) = nullptr;
    void* (*array_new_)(void* element_type_info, uintptr_t length) = nullptr;
    uint32_t (*array_length_)(void* array) = nullptr;
    void* (*resolve_icall_)(const char* name) = nullptr;
    void* (*thread_attach_)(void* domain) = nullptr;

    std::unordered_map<std::string, void*> class_cache_;
    std::unordered_map<std::string, void*> method_cache_;
    std::unordered_map<std::string, void*> field_cache_;
};

} // namespace dartloader
