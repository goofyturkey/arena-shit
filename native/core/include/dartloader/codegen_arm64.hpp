#pragma once

#include "dartloader/codegen.hpp"

namespace dartloader {

// Translates a single decoded CIL method into AArch64 (ARM64) machine code.
CompiledMethod compile_method_arm64(const ClrAssembly& asm_info,
                                    uint32_t method_index,
                                    const DecodedMethod& decoded,
                                    ConstantPool& pool,
                                    const TranslateOptions& opts);

// Patches a direct `bl` instruction at `fixup_offset` inside `text_blob` to jump to `target_offset`.
bool patch_arm64_bl(std::vector<uint8_t>& text_blob, uint32_t fixup_offset, uint32_t target_offset);

// Generates a native AAPCS64 wrapper thunk that marshals IL2CPP/C register arguments into
// the canonical (DartVmContext* ctx, const uint64_t* args) body and returns in x0/s0/d0.
void emit_native_thunk_arm64(CompiledMethod& method);

} // namespace dartloader
