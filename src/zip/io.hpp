// SPDX-License-Identifier: MIT
// Random-access input and sequential output, backed by files or memory.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>
#include <vector>

namespace zr::zip {

// Random-access input. read_at may be called from several threads at once.
class ByteSource {
public:
    virtual ~ByteSource() = default;
    [[nodiscard]] virtual uint64_t size() const = 0;
    // Reads exactly out.size() bytes at `offset`; false if that is not possible.
    [[nodiscard]] virtual bool read_at(uint64_t offset, std::span<uint8_t> out) = 0;
};

// Sequential output. Not thread-safe.
class ByteSink {
public:
    virtual ~ByteSink() = default;
    [[nodiscard]] virtual bool write(std::span<const uint8_t> data) = 0;
    [[nodiscard]] virtual uint64_t position() const = 0;
};

class MemorySource final : public ByteSource {
public:
    explicit MemorySource(std::span<const uint8_t> data) : data_(data) {}
    [[nodiscard]] uint64_t size() const override { return data_.size(); }
    [[nodiscard]] bool read_at(uint64_t offset, std::span<uint8_t> out) override;

private:
    std::span<const uint8_t> data_;
};

class MemorySink final : public ByteSink {
public:
    [[nodiscard]] bool write(std::span<const uint8_t> data) override;
    [[nodiscard]] uint64_t position() const override { return data_.size(); }
    [[nodiscard]] const std::vector<uint8_t>& data() const { return data_; }

private:
    std::vector<uint8_t> data_;
};

// Counts bytes without storing them (dry runs).
class CountingSink final : public ByteSink {
public:
    [[nodiscard]] bool write(std::span<const uint8_t> data) override {
        count_ += data.size();
        return true;
    }
    [[nodiscard]] uint64_t position() const override { return count_; }

private:
    uint64_t count_ = 0;
};

class FileSource final : public ByteSource {
public:
    FileSource() = default;
    ~FileSource() override;
    FileSource(const FileSource&) = delete;
    FileSource& operator=(const FileSource&) = delete;

    [[nodiscard]] bool open(const std::filesystem::path& path);
    void close();
    [[nodiscard]] uint64_t size() const override { return size_; }
    [[nodiscard]] bool read_at(uint64_t offset, std::span<uint8_t> out) override;

private:
    // Positional reads (pread, or ReadFile with an offset) share no file
    // position, so concurrent reads need no lock.
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
    uint64_t size_ = 0;
};

class FileSink final : public ByteSink {
public:
    FileSink() = default;
    ~FileSink() override;
    FileSink(const FileSink&) = delete;
    FileSink& operator=(const FileSink&) = delete;

    // Creates or truncates the file.
    [[nodiscard]] bool create(const std::filesystem::path& path);
    // Flushes and closes; false if any write or the close failed.
    [[nodiscard]] bool close();
    [[nodiscard]] bool write(std::span<const uint8_t> data) override;
    [[nodiscard]] uint64_t position() const override { return position_; }

private:
    std::FILE* file_ = nullptr;
    uint64_t position_ = 0;
    bool failed_ = false;
};

}  // namespace zr::zip
