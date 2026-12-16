// SPDX-License-Identifier: MIT
#include "zip/io.hpp"

#include <algorithm>
#include <cstring>

namespace zr::zip {

namespace {

std::FILE* open_file(const std::filesystem::path& path, bool write) {
#ifdef _WIN32
    std::FILE* f = nullptr;
    return _wfopen_s(&f, path.c_str(), write ? L"wb" : L"rb") == 0 ? f : nullptr;
#else
    return std::fopen(path.c_str(), write ? "wb" : "rb");
#endif
}

bool seek(std::FILE* f, uint64_t offset) {
#ifdef _WIN32
    return _fseeki64(f, static_cast<long long>(offset), SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

bool file_size(std::FILE* f, uint64_t& size) {
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return false;
    const long long end = _ftelli64(f);
#else
    if (fseeko(f, 0, SEEK_END) != 0) return false;
    const off_t end = ftello(f);
#endif
    if (end < 0) return false;
    size = static_cast<uint64_t>(end);
    return true;
}

}  // namespace

bool MemorySource::read_at(uint64_t offset, std::span<uint8_t> out) {
    if (offset > data_.size() || out.size() > data_.size() - offset) return false;
    if (!out.empty()) std::memcpy(out.data(), data_.data() + offset, out.size());
    return true;
}

bool MemorySink::write(std::span<const uint8_t> data) {
    data_.insert(data_.end(), data.begin(), data.end());
    return true;
}

FileSource::~FileSource() { close(); }

bool FileSource::open(const std::filesystem::path& path) {
    close();
    file_ = open_file(path, false);
    if (!file_) return false;
    if (!file_size(file_, size_)) {
        close();
        return false;
    }
    return true;
}

void FileSource::close() {
    if (file_) std::fclose(file_);
    file_ = nullptr;
    size_ = 0;
}

bool FileSource::read_at(uint64_t offset, std::span<uint8_t> out) {
    if (!file_ || offset > size_ || out.size() > size_ - offset) return false;
    if (out.empty()) return true;
    return seek(file_, offset) && std::fread(out.data(), 1, out.size(), file_) == out.size();
}

FileSink::~FileSink() {
    if (file_) std::fclose(file_);
}

bool FileSink::create(const std::filesystem::path& path) {
    if (file_) std::fclose(file_);
    file_ = open_file(path, true);
    position_ = 0;
    failed_ = file_ == nullptr;
    return file_ != nullptr;
}

bool FileSink::write(std::span<const uint8_t> data) {
    if (!file_ || failed_) return false;
    if (!data.empty() && std::fwrite(data.data(), 1, data.size(), file_) != data.size()) {
        failed_ = true;
        return false;
    }
    position_ += data.size();
    return true;
}

bool FileSink::close() {
    if (!file_) return !failed_;
    const bool ok = std::fclose(file_) == 0 && !failed_;
    file_ = nullptr;
    return ok;
}

}  // namespace zr::zip
