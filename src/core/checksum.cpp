// SPDX-License-Identifier: MIT
#include "core/checksum.hpp"

#include <libdeflate.h>

namespace zr {

uint32_t crc32(std::span<const uint8_t> data, uint32_t crc) {
    return libdeflate_crc32(crc, data.data(), data.size());
}

uint32_t adler32(std::span<const uint8_t> data, uint32_t adler) {
    return libdeflate_adler32(adler, data.data(), data.size());
}

}  // namespace zr
