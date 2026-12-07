#pragma once

// Order reference number -> order state, for every live order in the market.
//
// A full NASDAQ day has hundreds of millions of adds and millions of live
// orders at once, and every execute/cancel/delete/replace needs a lookup by
// reference number. std::unordered_map is a poor fit: one heap allocation per
// insert and a pointer chase per lookup.
//
// This is an open-addressing hash table with linear probing:
//   - One flat preallocated array; no allocation after construction.
//   - A lookup is usually one cache line: hash, then scan adjacent slots.
//   - Fibonacci hashing spreads sequential reference numbers evenly.
//   - Deletion uses backward-shift (no tombstones), so probe chains never
//     degrade over a long trading day.
//
// Reference number 0 marks an empty slot. ITCH never assigns 0 to a live
// order (non-displayed trades 'P' use 0, and those are never stored).

#include <cstddef>
#include <cstdint>
#include <vector>

namespace feed {

struct OrderRecord {
    std::uint64_t ref;
    std::uint32_t price;
    std::uint32_t shares;
    std::uint16_t locate;
    char          side;
};
static_assert(sizeof(OrderRecord) == 24, "keep OrderRecord compact: 2.67 per cache line");

class OrderStore {
public:
    enum class InsertResult : std::uint8_t { Inserted, Duplicate, Full };

    // capacity is rounded up to a power of two. Inserts are refused beyond
    // a 75% load factor to keep probe chains short.
    explicit OrderStore(std::size_t capacity) {
        std::size_t cap = 16;
        unsigned bits = 4;
        while (cap < capacity) { cap <<= 1; ++bits; }
        slots_.assign(cap, OrderRecord{0, 0, 0, 0, 0});
        mask_     = cap - 1;
        shift_    = 64 - bits;
        maxSize_  = cap / 4 * 3;
    }

    // On success, *out points to the slot (ref already set) for the caller
    // to fill in. Pointers are invalidated by the next erase().
    InsertResult insert(std::uint64_t ref, OrderRecord** out) {
        if (size_ >= maxSize_) return InsertResult::Full;
        std::size_t i = home(ref);
        while (slots_[i].ref != 0) {
            if (slots_[i].ref == ref) return InsertResult::Duplicate;
            i = (i + 1) & mask_;
        }
        slots_[i].ref = ref;
        ++size_;
        *out = &slots_[i];
        return InsertResult::Inserted;
    }

    OrderRecord* find(std::uint64_t ref) {
        std::size_t i = home(ref);
        while (slots_[i].ref != 0) {
            if (slots_[i].ref == ref) return &slots_[i];
            i = (i + 1) & mask_;
        }
        return nullptr;
    }

    // Backward-shift deletion: after emptying slot i, walk forward and pull
    // back any entry whose home slot means it would no longer be reachable
    // across the new hole.
    void erase(OrderRecord* rec) {
        std::size_t i = static_cast<std::size_t>(rec - slots_.data());
        std::size_t j = i;
        for (;;) {
            j = (j + 1) & mask_;
            if (slots_[j].ref == 0) break;
            const std::size_t k = home(slots_[j].ref);
            // Entry at j may stay only if its home k lies cyclically in (i, j].
            const bool stays = (i <= j) ? (i < k && k <= j) : (i < k || k <= j);
            if (!stays) {
                slots_[i] = slots_[j];
                i = j;
            }
        }
        slots_[i].ref = 0;
        --size_;
    }

    std::size_t size() const { return size_; }
    std::size_t capacity() const { return slots_.size(); }

private:
    std::size_t home(std::uint64_t ref) const {
        return static_cast<std::size_t>((ref * 0x9E3779B97F4A7C15ull) >> shift_);
    }

    std::vector<OrderRecord> slots_;
    std::size_t mask_    = 0;
    unsigned    shift_   = 0;
    std::size_t size_    = 0;
    std::size_t maxSize_ = 0;
};

}  // namespace feed
