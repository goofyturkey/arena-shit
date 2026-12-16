#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace dartloader {

std::array<uint8_t, 32> sha256_bytes(const uint8_t* data, size_t len);
std::string sha256_hex(const uint8_t* data, size_t len);

} // namespace dartloader
