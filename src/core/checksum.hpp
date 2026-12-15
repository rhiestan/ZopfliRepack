// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <span>

namespace zr {

// CRC-32 as used by ZIP and PNG. Pass a previous result to continue a checksum.
uint32_t crc32(std::span<const uint8_t> data, uint32_t crc = 0);

// Adler-32 as used by zlib streams.
uint32_t adler32(std::span<const uint8_t> data, uint32_t adler = 1);

}  // namespace zr
