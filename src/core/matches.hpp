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

// Finds the matches for all positions in [begin, end) of `input`. Data before
// `begin` (up to the 32 KiB window) is used as history.
void find_matches(std::span<const uint8_t> input, size_t begin, size_t end,
                  const MatchFinderParams& params, MatchTable& out);

}  // namespace zr
