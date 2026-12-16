// SPDX-License-Identifier: MIT
#include "zip/recompress.hpp"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <vector>

#include "core/checksum.hpp"
#include "core/inflate.hpp"
#include "core/thread_pool.hpp"

namespace zr::zip {

namespace {

constexpr uint16_t kFlagLevelBits = (1u << 1) | (1u << 2);  // DEFLATE option bits
constexpr uint16_t kFlagMaximum = 1u << 1;
constexpr uint16_t kVersionDeflate = 20;
constexpr size_t kCopyChunk = size_t{1} << 20;

// The new form of one member, ready to be written.
struct Plan {
    EntryAction action = EntryAction::Kept;
    EntryLayout layout{};
    bool descriptor = false;  // write a data descriptor after the data
    std::vector<uint8_t> payload;
};

uint64_t entry_cost(const Entry& e) { return e.compressed_size + e.uncompressed_size; }

bool fits_size_t(uint64_t n) { return n <= std::numeric_limits<size_t>::max(); }

// EPUB and OpenDocument require a first member "mimetype", stored. Keep it so.
bool must_stay_stored(const Archive& archive, size_t index) {
    const Entry& e = archive.entries[index];
    return index == 0 && e.name == "mimetype" && e.method == kMethodStored;
}

class Recompressor {
public:
    Recompressor(ByteSource& in, const Archive& archive, ByteSink& out,
                 const RecompressOptions& options)
        : in_(in), archive_(archive), out_(out), options_(options),
          plans_(archive.entries.size()) {}

    RecompressResult run() {
        RecompressResult result;
        result.input_size = in_.size();
        if (archive_.offset_base > archive_.prefix_size) {
            result.error = "unsupported archive layout (offsets point before the data)";
            return result;
        }
        if (!copy_prefix()) {
            result.error = error_.empty() ? "write error" : error_;
            return result;
        }

        // One pool for everything: a worker loop per thread takes members, and
        // threads left idle (few or finished members) help compress the large
        // ones. The calling thread writes.
        unsigned threads = options_.threads;
        if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
        ThreadPool pool(threads);
        pool_ = threads > 1 ? &pool : nullptr;
        const size_t loops = std::min<size_t>(threads, std::max<size_t>(1, archive_.entries.size()));
        ThreadPool::Group workers;
        for (size_t t = 0; t < loops; ++t) pool.submit(workers, [this] { work(); });

        write_all();

        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        cv_work_.notify_all();
        pool.wait(workers);
        pool_ = nullptr;

        result.error = error_;
        result.output_size = out_.position();
        return result;
    }

private:
    void fail(std::string message) {
        std::lock_guard lock(mutex_);
        if (error_.empty()) error_ = std::move(message);
        stop_ = true;
        cv_work_.notify_all();
        cv_done_.notify_all();
    }

    bool read_input(uint64_t offset, std::span<uint8_t> out) {
        std::lock_guard lock(input_mutex_);
        return in_.read_at(offset, out);
    }

    bool copy_prefix() {
        std::vector<uint8_t> buf;
        for (uint64_t pos = 0; pos < archive_.prefix_size;) {
            const size_t n =
                static_cast<size_t>(std::min<uint64_t>(kCopyChunk, archive_.prefix_size - pos));
            buf.resize(n);
            if (!in_.read_at(pos, buf)) {
                error_ = "cannot read archive";
                return false;
            }
            if (!out_.write(buf)) return false;
            pos += n;
        }
        return true;
    }

    // Worker: takes members in archive order while the memory budget allows.
    void work() {
        for (;;) {
            size_t index;
            {
                std::unique_lock lock(mutex_);
                cv_work_.wait(lock, [&] {
                    if (stop_ || next_ == plans_.size()) return true;
                    const uint64_t cost = entry_cost(archive_.entries[next_]);
                    return in_flight_ == 0 || in_flight_ + cost <= options_.memory_budget;
                });
                if (stop_ || next_ == plans_.size()) return;
                index = next_++;
                in_flight_ += entry_cost(archive_.entries[index]);
            }
            std::string err;
            std::optional<Plan> plan;
            try {
                plan = make_plan(index, err);
            } catch (const std::bad_alloc&) {
                err = "out of memory processing " + archive_.entries[index].name;
            } catch (const std::exception& ex) {
                err = std::string(ex.what()) + " processing " + archive_.entries[index].name;
            }
            if (!plan) {
                fail(std::move(err));
                return;
            }
            {
                std::lock_guard lock(mutex_);
                plans_[index] = std::move(plan);
            }
            cv_done_.notify_all();
        }
    }

    std::optional<Plan> make_plan(size_t index, std::string& err) {
        const Entry& e = archive_.entries[index];
        if (!fits_size_t(e.compressed_size) || !fits_size_t(e.uncompressed_size)) {
            err = "member too large for this platform: " + e.name;
            return std::nullopt;
        }
        std::vector<uint8_t> raw(static_cast<size_t>(e.compressed_size));
        if (!read_input(e.data_offset, raw)) {
            err = "cannot read data of " + e.name;
            return std::nullopt;
        }

        Plan plan;
        plan.layout = {e.version_needed, e.flags,           e.method, e.crc32,
                       e.compressed_size, e.uncompressed_size, 0};

        if (e.encrypted() || (e.method != kMethodStored && e.method != kMethodDeflate)) {
            plan.action = EntryAction::Copied;
            plan.descriptor = (e.flags & kFlagDataDescriptor) != 0;
            plan.payload = std::move(raw);
            return plan;
        }

        // Decode and check the member.
        std::vector<uint8_t> data;
        if (e.method == kMethodStored) {
            if (raw.size() != e.uncompressed_size) {
                err = "size mismatch in stored member " + e.name;
                return std::nullopt;
            }
            data = raw;
        } else {
            auto inflated = inflate_raw(raw, static_cast<size_t>(e.uncompressed_size));
            if (!inflated) {
                err = "cannot decompress " + e.name;
                return std::nullopt;
            }
            data = std::move(*inflated);
        }
        if (crc32(data) != e.crc32) {
            err = "CRC mismatch in " + e.name;
            return std::nullopt;
        }

        // Unencrypted members never need a data descriptor: sizes are known now.
        plan.layout.flags = static_cast<uint16_t>(e.flags & ~kFlagDataDescriptor);
        plan.action = EntryAction::Kept;
        plan.payload = std::move(raw);

        if (must_stay_stored(archive_, index)) return plan;

        // Stored, if that beats the original.
        if (data.size() < plan.payload.size()) {
            plan.action = EntryAction::Stored;
            plan.layout.method = kMethodStored;
            plan.layout.flags = static_cast<uint16_t>(plan.layout.flags & ~kFlagLevelBits);
            plan.layout.compressed_size = data.size();
            plan.payload = data;
        }
        // New DEFLATE data, if that beats both.
        if (!data.empty()) {
            DeflateOptions deflate = options_.deflate;
            deflate.threads = 1;
            deflate.pool = pool_;
            std::vector<uint8_t> compressed = deflate_compress(data, deflate);
            if (compressed.size() < plan.payload.size()) {
                if (options_.verify && !verify_deflate(compressed, data)) {
                    err = "internal error: verification of new data failed for " + e.name;
                    return std::nullopt;
                }
                plan.action = EntryAction::Recompressed;
                plan.layout.method = kMethodDeflate;
                plan.layout.flags = static_cast<uint16_t>(
                    (plan.layout.flags & ~kFlagLevelBits) | kFlagMaximum);
                plan.layout.version_needed = std::max(e.version_needed, kVersionDeflate);
                plan.layout.compressed_size = compressed.size();
                plan.payload = std::move(compressed);
            }
        }
        return plan;
    }

    // Writer: writes members in archive order as their plans become ready.
    void write_all() {
        const uint64_t base = archive_.offset_base;
        std::vector<EntryLayout> layouts;
        layouts.reserve(plans_.size());
        for (size_t i = 0; i < plans_.size(); ++i) {
            Plan plan;
            {
                std::unique_lock lock(mutex_);
                cv_done_.wait(lock, [&] { return stop_ || plans_[i].has_value(); });
                if (!plans_[i]) return;  // failed
                plan = std::move(*plans_[i]);
                plans_[i].reset();
            }
            const Entry& e = archive_.entries[i];
            plan.layout.local_header_offset = out_.position() - base;
            const std::vector<uint8_t> header = local_header(e, plan.layout);
            bool ok = out_.write(header) && out_.write(plan.payload);
            if (ok && plan.descriptor) {
                ok = out_.write(data_descriptor(plan.layout, local_needs_zip64(plan.layout)));
            }
            if (!ok) {
                fail("write error");
                return;
            }
            if (options_.on_entry) {
                options_.on_entry({&e, plan.action, plan.layout.method, e.compressed_size,
                                   plan.layout.compressed_size});
            }
            layouts.push_back(plan.layout);
            {
                std::lock_guard lock(mutex_);
                in_flight_ -= entry_cost(e);
            }
            cv_work_.notify_all();
        }

        const uint64_t cd_start = out_.position();
        for (size_t i = 0; i < layouts.size(); ++i) {
            if (!out_.write(central_header(archive_.entries[i], layouts[i]))) {
                fail("write error");
                return;
            }
        }
        const uint64_t cd_end = out_.position();
        if (!out_.write(end_records(layouts.size(), cd_start - base, cd_end - cd_start,
                                    cd_end - base, archive_.comment))) {
            fail("write error");
        }
    }

    ByteSource& in_;
    const Archive& archive_;
    ByteSink& out_;
    const RecompressOptions& options_;

    ThreadPool* pool_ = nullptr;
    std::mutex input_mutex_;
    std::mutex mutex_;  // guards everything below
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    std::vector<std::optional<Plan>> plans_;
    size_t next_ = 0;
    uint64_t in_flight_ = 0;
    bool stop_ = false;
    std::string error_;
};

bool read_payload(ByteSource& in, const Entry& e, std::vector<uint8_t>& out) {
    if (!fits_size_t(e.compressed_size)) return false;
    out.resize(static_cast<size_t>(e.compressed_size));
    return in.read_at(e.data_offset, out);
}

}  // namespace

RecompressResult recompress_archive(ByteSource& in, const Archive& archive, ByteSink& out,
                                    const RecompressOptions& options) {
    return Recompressor(in, archive, out, options).run();
}

std::string verify_rewritten(ByteSource& original_in, const Archive& original,
                             ByteSource& rewritten) {
    Archive archive;
    if (std::string err = read_archive(rewritten, archive); !err.empty()) return err;
    if (archive.entries.size() != original.entries.size()) return "member count differs";
    if (archive.comment != original.comment) return "archive comment differs";

    std::vector<uint8_t> a, b;
    for (size_t i = 0; i < archive.entries.size(); ++i) {
        const Entry& n = archive.entries[i];
        const Entry& o = original.entries[i];
        if (n.name != o.name) return "member name differs: " + o.name;
        if (n.crc32 != o.crc32 || n.uncompressed_size != o.uncompressed_size) {
            return "member size or CRC differs: " + o.name;
        }
        if (!read_payload(rewritten, n, a)) return "cannot read member " + o.name;
        if (n.encrypted() || (n.method != kMethodStored && n.method != kMethodDeflate)) {
            if (n.method != o.method || n.flags != o.flags) return "member changed: " + o.name;
            if (!read_payload(original_in, o, b) || a != b) return "member data differs: " + o.name;
            continue;
        }
        if (!fits_size_t(n.uncompressed_size)) return "member too large: " + o.name;
        uint32_t crc;
        if (n.method == kMethodStored) {
            if (a.size() != n.uncompressed_size) return "member size differs: " + o.name;
            crc = crc32(a);
        } else {
            auto data = inflate_raw(a, static_cast<size_t>(n.uncompressed_size));
            if (!data) return "member does not decompress: " + o.name;
            crc = crc32(*data);
        }
        if (crc != o.crc32) return "member CRC differs: " + o.name;
    }
    return {};
}

}  // namespace zr::zip
