#pragma once

// Aggregated (L2, market-by-price) book for one symbol, maintained from
// order-level (L3, market-by-order) ITCH events.
//
// Each side is a sorted std::vector<Level> with the BEST price at the BACK:
//   bids: ascending  -> highest bid at back
//   asks: descending -> lowest ask at back
//
// Almost all activity happens near the top of book, so searching from the
// back usually touches one or two contiguous elements. Inserting or erasing
// a level near the top shifts only the few elements behind it. This beats a
// std::map (node per level, pointer chasing) for real market data, and unlike
// a flat price-indexed array it needs no fixed price range, which matters
// because a feed carries thousands of symbols priced from $0.01 to $500,000+.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace feed {

struct Level {
    std::uint32_t price;
    std::uint32_t orders;
    std::uint64_t shares;
};

class Book {
public:
    void reserve(std::size_t n) {
        bids_.reserve(n);
        asks_.reserve(n);
    }

    void add(char side, std::uint32_t price, std::uint32_t shares) {
        ++updates_;
        if (side == 'B') addTo<true>(bids_, price, shares);
        else             addTo<false>(asks_, price, shares);
    }

    // Removes `shares` from the level. orderGone = the order left the book
    // entirely (delete or fully executed). Returns false if no such level
    // exists, which means the book is out of sync with the feed.
    bool reduce(char side, std::uint32_t price, std::uint32_t shares, bool orderGone) {
        ++updates_;
        return side == 'B' ? reduceIn<true>(bids_, price, shares, orderGone)
                           : reduceIn<false>(asks_, price, shares, orderGone);
    }

    const Level* bestBid() const { return bids_.empty() ? nullptr : &bids_.back(); }
    const Level* bestAsk() const { return asks_.empty() ? nullptr : &asks_.back(); }

    std::size_t depth(char side) const { return side == 'B' ? bids_.size() : asks_.size(); }
    std::uint64_t updates() const { return updates_; }

    // f(const Level&) from best price outward.
    template <typename F>
    void forEachLevel(char side, std::size_t maxLevels, F&& f) const {
        const std::vector<Level>& v = (side == 'B') ? bids_ : asks_;
        std::size_t n = 0;
        for (auto it = v.rbegin(); it != v.rend() && n < maxLevels; ++it, ++n) f(*it);
    }

private:
    // Is price a strictly closer to the top of book than price b?
    template <bool IsBid>
    static bool better(std::uint32_t a, std::uint32_t b) {
        return IsBid ? a > b : a < b;
    }

    // Index one past the last level that is not better than `price`;
    // the matching level, if any, is at index - 1.
    template <bool IsBid>
    static std::size_t search(const std::vector<Level>& v, std::uint32_t price) {
        std::size_t i = v.size();
        while (i > 0 && better<IsBid>(v[i - 1].price, price)) --i;
        return i;
    }

    template <bool IsBid>
    static void addTo(std::vector<Level>& v, std::uint32_t price, std::uint32_t shares) {
        const std::size_t i = search<IsBid>(v, price);
        if (i > 0 && v[i - 1].price == price) {
            v[i - 1].shares += shares;
            ++v[i - 1].orders;
            return;
        }
        v.insert(v.begin() + static_cast<std::ptrdiff_t>(i), Level{price, 1, shares});
    }

    template <bool IsBid>
    static bool reduceIn(std::vector<Level>& v, std::uint32_t price, std::uint32_t shares,
                         bool orderGone) {
        const std::size_t i = search<IsBid>(v, price);
        if (i == 0 || v[i - 1].price != price) return false;
        Level& l = v[i - 1];
        l.shares -= shares;
        if (orderGone) --l.orders;
        if (l.orders == 0) v.erase(v.begin() + static_cast<std::ptrdiff_t>(i - 1));
        return true;
    }

    std::vector<Level> bids_;
    std::vector<Level> asks_;
    std::uint64_t      updates_ = 0;
};

}  // namespace feed
