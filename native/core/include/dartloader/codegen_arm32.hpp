#pragma once

#include "dartloader/codegen.hpp"

namespace dartloader {

// Translates a single decoded CIL method into ARMv7-A (A32 + VFPv3-D16 softfp) machine code.
CompiledMethod compile_method_arm32(const ClrAssembly& asm_info,
                                    uint32_t method_index,
                                    const DecodedMethod& decoded,
                                    ConstantPool& pool,
                                    const TranslateOptions& opts);

// Patches a direct `bl` instruction at `fixup_offset` inside `text_blob` to jump to `target_offset`.
bool patch_arm32_bl(std::vector<uint8_t>& text_blob, uint32_t fixup_offset, uint32_t target_offset);

// Generates a native AAPCS32 (Android armeabi-v7a softfp) wrapper thunk that marshals
// arguments from r0..r3 (+ stack) into the canonical (DartVmContext*, const uint64_t*) body.
void emit_native_thunk_arm32(CompiledMethod& method);

} // namespace dartloader
