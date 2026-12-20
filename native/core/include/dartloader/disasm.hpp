#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "dartloader/types.hpp"

namespace dartloader {

std::string disassemble_arm64_insn(uint32_t insn, uint64_t pc);
std::string disassemble_arm32_insn(uint32_t insn, uint32_t pc);
std::vector<std::string> disassemble_buffer(Arch arch, const uint8_t* data, size_t size, uint64_t base_pc = 0);

} // namespace dartloader
