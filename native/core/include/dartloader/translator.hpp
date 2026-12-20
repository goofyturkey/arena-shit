#pragma once

#include <string>
#include "dartloader/codegen.hpp"

namespace dartloader {

CompiledModule translate_assembly(const ClrAssembly& asm_info, const TranslateOptions& opts);
std::string assembly_to_json(const ClrAssembly& asm_info);
std::string module_to_json(const CompiledModule& mod, bool include_disasm, const std::string& filter_method = "");

} // namespace dartloader
