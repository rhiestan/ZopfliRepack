// SPDX-License-Identifier: MIT
#include "zip/io.hpp"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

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

#ifdef _WIN32

bool FileSource::open(const std::filesystem::path& path) {
    close();
    // The same sharing as fopen: others may read and write meanwhile.
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0) {
        CloseHandle(h);
        return false;
    }
    handle_ = h;
    size_ = static_cast<uint64_t>(size.QuadPart);
    return true;
}

void FileSource::close() {
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
    size_ = 0;
}

bool FileSource::read_at(uint64_t offset, std::span<uint8_t> out) {
    if (!handle_ || offset > size_ || out.size() > size_ - offset) return false;
    size_t done = 0;
    while (done < out.size()) {
        const DWORD want =
            static_cast<DWORD>(std::min<size_t>(out.size() - done, DWORD{1} << 30));
        const uint64_t at = offset + done;
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(at);
        ov.OffsetHigh = static_cast<DWORD>(at >> 32);
        DWORD got = 0;
        if (!ReadFile(static_cast<HANDLE>(handle_), out.data() + done, want, &got, &ov) ||
            got == 0) {
            return false;
        }
        done += got;
    }
    return true;
}

#else

bool FileSource::open(const std::filesystem::path& path) {
    close();
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        ::close(fd);
        return false;
    }
    fd_ = fd;
    size_ = static_cast<uint64_t>(st.st_size);
    return true;
}

void FileSource::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    size_ = 0;
}

bool FileSource::read_at(uint64_t offset, std::span<uint8_t> out) {
    if (fd_ < 0 || offset > size_ || out.size() > size_ - offset) return false;
    size_t done = 0;
    while (done < out.size()) {
        const ssize_t got = ::pread(fd_, out.data() + done,
                                    std::min<size_t>(out.size() - done, size_t{1} << 30),
                                    static_cast<off_t>(offset + done));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        done += static_cast<size_t>(got);
    }
    return true;
}

#endif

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
