// SPDX-License-Identifier: MIT
// Exhaustive match finding for optimal parsing.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace zr {

struct Match {
    uint16_t length;
    uint16_t dist;
};

// For every position of a range, the matches worth considering, sorted by
// increasing length and increasing distance: for any length L the shortest
// known distance is that of the first match with length >= L. Lengths never
// exceed the end of the range.
class MatchTable {
public:
    [[nodiscard]] size_t begin() const { return begin_; }
    [[nodiscard]] size_t end() const { return begin_ + offsets_.size() - 1; }

    [[nodiscard]] std::span<const Match> at(size_t pos) const {
        const size_t i = pos - begin_;
        return {matches_.data() + offsets_[i], offsets_[i + 1] - offsets_[i]};
    }

    // Distance to use for a match of `length` at `pos` (first match long enough).
    [[nodiscard]] unsigned dist_for(size_t pos, unsigned length) const {
        for (const Match& m : at(pos)) {
            if (m.length >= length) return m.dist;
        }
        return 0;
    }

    [[nodiscard]] size_t num_matches() const { return matches_.size(); }

    // Filling, used by the match finder.
    void reset(size_t begin, size_t count) {
        begin_ = begin;
        offsets_.clear();
        offsets_.reserve(count + 1);
        offsets_.push_back(0);
        matches_.clear();
    }
    void add(Match m) { matches_.push_back(m); }
    void finish_position() { offsets_.push_back(static_cast<uint32_t>(matches_.size())); }

    // Joins tables of consecutive ranges into this one.
    void assign_concatenation(std::span<MatchTable> parts) {
        size_t positions = 0, matches = 0;
        for (const MatchTable& t : parts) {
            positions += t.offsets_.size() - 1;
            matches += t.matches_.size();
        }
        reset(parts.empty() ? 0 : parts[0].begin_, positions);
        matches_.reserve(matches);
        for (MatchTable& t : parts) {
            const auto base = static_cast<uint32_t>(matches_.size());
            for (size_t i = 1; i < t.offsets_.size(); ++i) offsets_.push_back(base + t.offsets_[i]);
            matches_.insert(matches_.end(), t.matches_.begin(), t.matches_.end());
            t = MatchTable();
        }
    }

private:
    size_t begin_ = 0;
    std::vector<uint32_t> offsets_{0};
    std::vector<Match> matches_;
};

struct MatchFinderParams {
    // Binary tree nodes visited per position; higher finds more distant
    // alternatives at the cost of time.
    unsigned max_depth = 512;
};

class ThreadPool;

// Finds the matches for all positions in [begin, end) of `input`. Data before
// `begin` (up to the 32 KiB window) is used as history. Long ranges are
// searched in segments, in parallel on `pool` if given.
void find_matches(std::span<const uint8_t> input, size_t begin, size_t end,
                  const MatchFinderParams& params, MatchTable& out, ThreadPool* pool = nullptr);

}  // namespace zr
