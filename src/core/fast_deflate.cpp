// SPDX-License-Identifier: MIT
#include "core/fast_deflate.hpp"

#include <libdeflate.h>

#include <new>

namespace zr {

FastDeflate::FastDeflate(int level) : compressor_(libdeflate_alloc_compressor(level)) {
    if (!compressor_) throw std::bad_alloc();
}

FastDeflate::~FastDeflate() { libdeflate_free_compressor(compressor_); }

size_t FastDeflate::size(std::span<const uint8_t> data) {
    const size_t bound = libdeflate_deflate_compress_bound(compressor_, data.size());
    if (buffer_.size() < bound) buffer_.resize(bound);
    return libdeflate_deflate_compress(compressor_, data.data(), data.size(), buffer_.data(),
                                       buffer_.size());
}

size_t fast_deflate_size(std::span<const uint8_t> data, int level) {
    return FastDeflate(level).size(data);
}

}  // namespace zr
