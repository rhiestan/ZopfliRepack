// SPDX-License-Identifier: MIT
//
// Binary-tree match finder. Compiled once per SIMD target by Highway.
//
// For every 3-byte hash bucket the positions seen so far form a binary search
// tree ordered by the 258 bytes that follow each position, with the newest
// position at the root. Inserting a position walks down from the root once:
// the walk visits candidates in order of increasing distance, every candidate
// that shares a longer prefix than all before it is a match worth reporting,
// and the tree is split around the new position on the way, so it becomes the
// new root. Lower bounds on the common prefix with the nodes on either side of
// the walk mean most bytes are compared only once.
//
// Nodes are only ever ordered by their first 258 bytes, so positions closer
// than 258 bytes to the end of the input are searched but not inserted; the
// few candidates among them are compared directly instead.

#include "core/matches.hpp"

#include <algorithm>
#include <cassert>
#include <memory>

#include "core/deflate_tables.hpp"
#include "core/thread_pool.hpp"

#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "core/matches.cpp"
#include "hwy/foreach_target.h"  // IWYU pragma: keep
#include "hwy/highway.h"

#include "core/match_length-inl.h"

HWY_BEFORE_NAMESPACE();
namespace zr {
namespace HWY_NAMESPACE {

class BinaryTreeMatchFinder {
    static constexpr unsigned kHashBits = 16;
    // Two window sizes, so a node's slot is never reused while it is in reach.
    static constexpr uint32_t kSlotMask = 2 * deflate::kWindowSize - 1;

public:
    static constexpr uint32_t kNil = 0xFFFFFFFFu;
    static constexpr size_t kHeadSize = size_t{1} << kHashBits;

    // The tables, kept per thread: allocating and clearing them for every
    // call costs more than the whole search on small inputs. Between calls
    // every head entry is kNil. Child slots need no clearing: a node's two
    // slots are written when it is inserted, before any walk can reach it.
    struct Tables {
        std::vector<uint32_t> head;
        std::unique_ptr<uint32_t[]> child;
        bool clean = false;  // false: head must be cleared before use
    };
    static Tables& tables() {
        thread_local Tables t;
        if (!t.child) t.child.reset(new uint32_t[2 * (size_t{kSlotMask} + 1)]);
        return t;
    }

    // `base` points at the start of the history; all positions are relative to
    // it. `tables` must have every head entry at kNil.
    BinaryTreeMatchFinder(const uint8_t* base, unsigned max_depth, Tables& tables)
        : base_(base), max_depth_(max_depth), head_(tables.head.data()), child_(tables.child.get()) {}

    // Empties the buckets of positions [0, inserted_end), restoring an all-kNil head.
    void clear_buckets(size_t inserted_end) {
        for (size_t p = 0; p < inserted_end; ++p) head_[hash(base_ + p)] = kNil;
    }

    static uint32_t hash(const uint8_t* p) {
        const uint32_t v = uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16);
        return (v * 0x9E3779B1u) >> (32 - kHashBits);
    }

    // Walks the tree for position p, appending matches of increasing length to
    // `found`. With `insert`, p also becomes the new root of its bucket; this
    // requires all kMaxMatch bytes after p to exist.
    void search(uint32_t p, uint32_t cap, bool insert, std::vector<Match>& found) {
        assert(!insert || cap == deflate::kMaxMatch);
        const uint32_t h = hash(base_ + p);
        uint32_t cur = head_[h];
        uint32_t* less_slot = nullptr;
        uint32_t* greater_slot = nullptr;
        if (insert) {
            head_[h] = p;
            less_slot = &left(p);
            greater_slot = &right(p);
        }
        size_t len_less = 0, len_greater = 0, best = deflate::kMinMatch - 1;
        for (unsigned depth = max_depth_;; --depth) {
            if (cur == kNil || p - cur > deflate::kWindowSize || depth == 0) {
                if (insert) *less_slot = *greater_slot = kNil;
                return;
            }
            size_t len = std::min(len_less, len_greater);
            len += MatchLengthSimd(base_ + cur + len, base_ + p + len, cap - len);
            if (len > best) {
                best = len;
                found.push_back({static_cast<uint16_t>(len), static_cast<uint16_t>(p - cur)});
            }
            if (len >= cap) {
                // Identical for all compared bytes: cur takes p's place in the tree.
                if (insert) {
                    *less_slot = left(cur);
                    *greater_slot = right(cur);
                }
                return;
            }
            if (base_[cur + len] < base_[p + len]) {
                if (insert) {
                    *less_slot = cur;
                    less_slot = &right(cur);
                }
                len_less = len;
                cur = right(cur);
            } else {
                if (insert) {
                    *greater_slot = cur;
                    greater_slot = &left(cur);
                }
                len_greater = len;
                cur = left(cur);
            }
        }
    }

private:
    uint32_t& left(uint32_t p) { return child_[2 * (p & kSlotMask)]; }
    uint32_t& right(uint32_t p) { return child_[2 * (p & kSlotMask) + 1]; }

    const uint8_t* base_;
    unsigned max_depth_;
    uint32_t* head_;
    uint32_t* child_;
};

// Reduces matches (sorted by length) to those that are not dominated by a
// longer match with a shorter or equal distance. Result: increasing length and
// increasing distance.
void KeepUseful(std::vector<Match>& found, std::vector<Match>& scratch) {
    scratch.clear();
    for (size_t i = found.size(); i-- > 0;) {
        const Match m = found[i];
        if (!scratch.empty() && m.dist >= scratch.back().dist) continue;
        if (!scratch.empty() && m.length == scratch.back().length) {
            scratch.back() = m;  // same length, shorter distance
        } else {
            scratch.push_back(m);
        }
    }
    found.assign(scratch.rbegin(), scratch.rend());
}

// Matches for positions [begin, end), with lengths clipped at `limit`.
void FindMatches(const uint8_t* input, size_t input_size, size_t begin, size_t end, size_t limit,
                 const MatchFinderParams& params, MatchTable& out) {
    using deflate::kMaxMatch;
    using deflate::kMinMatch;
    const size_t history = begin > deflate::kWindowSize ? begin - deflate::kWindowSize : 0;
    const uint8_t* base = input + history;
    const size_t size = input_size - history;
    // Positions from here on have fewer than kMaxMatch bytes left: not inserted.
    const size_t tail = size >= kMaxMatch ? size - kMaxMatch + 1 : 0;

    BinaryTreeMatchFinder::Tables& tables = BinaryTreeMatchFinder::tables();
    if (!tables.clean) tables.head.assign(BinaryTreeMatchFinder::kHeadSize, BinaryTreeMatchFinder::kNil);
    tables.clean = false;  // stays false if anything below throws
    BinaryTreeMatchFinder finder(base, params.max_depth, tables);
    std::vector<Match> found, scratch;

    for (size_t p = 0; p < begin - history; ++p) {
        if (p >= tail) break;
        found.clear();
        finder.search(static_cast<uint32_t>(p), kMaxMatch, true, found);
    }

    out.reset(begin, end - begin);
    const size_t rel_end = end - history;
    const size_t rel_limit = limit - history;
    for (size_t p = begin - history; p < rel_end; ++p) {
        found.clear();
        const size_t remaining = size - p;
        if (remaining >= kMinMatch) {
            const uint32_t cap = static_cast<uint32_t>(std::min<size_t>(remaining, kMaxMatch));
            finder.search(static_cast<uint32_t>(p), cap, p < tail, found);
            bool sorted = true;
            if (p >= tail) {
                // Near the end: candidates that were never inserted.
                const size_t first = std::max(tail, p > deflate::kWindowSize ? p - deflate::kWindowSize : 0);
                for (size_t q = first; q < p; ++q) {
                    const size_t len = MatchLengthSimd(base + q, base + p, cap);
                    if (len >= kMinMatch) {
                        found.push_back({static_cast<uint16_t>(len), static_cast<uint16_t>(p - q)});
                        sorted = false;
                    }
                }
            }
            // Matches may not run past the limit.
            const size_t room = rel_limit - p;
            for (Match& m : found) {
                if (m.length > room) {
                    m.length = static_cast<uint16_t>(room);
                }
            }
            if (room < kMinMatch) found.clear();
            if (!sorted) {
                std::stable_sort(found.begin(), found.end(),
                                 [](Match a, Match b) { return a.length < b.length; });
            }
            KeepUseful(found, scratch);
        }
        for (const Match& m : found) out.add(m);
        out.finish_position();
    }

    // Positions below min(tail, rel_end) were inserted. Resetting their buckets
    // is cheaper than clearing the whole head, unless there are many.
    const size_t inserted_end = std::min(tail, rel_end);
    if (inserted_end < BinaryTreeMatchFinder::kHeadSize / 4) {
        finder.clear_buckets(inserted_end);
        tables.clean = true;
    }
}

}  // namespace HWY_NAMESPACE
}  // namespace zr
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace zr {

HWY_EXPORT(FindMatches);

void find_matches(std::span<const uint8_t> input, size_t begin, size_t end,
                  const MatchFinderParams& params, MatchTable& out, ThreadPool* pool) {
    assert(begin <= end && end <= input.size());
    // Independent segments, each with its own history: the same result for
    // any number of threads.
    constexpr size_t kSegment = size_t{256} << 10;
    const size_t segments = std::max<size_t>(1, (end - begin + kSegment - 1) / kSegment);
    if (segments == 1) {
        HWY_DYNAMIC_DISPATCH(FindMatches)(input.data(), input.size(), begin, end, end, params, out);
        return;
    }
    std::vector<MatchTable> parts(segments);
    parallel_for(pool, segments, [&](size_t i) {
        const size_t b = begin + i * kSegment;
        const size_t e = std::min(end, b + kSegment);
        HWY_DYNAMIC_DISPATCH(FindMatches)(input.data(), input.size(), b, e, end, params, parts[i]);
    });
    out.assign_concatenation(parts);
}

}  // namespace zr
#endif  // HWY_ONCE
