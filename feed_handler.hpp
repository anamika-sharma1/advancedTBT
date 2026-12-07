#pragma once

// Applies decoded ITCH events to per-symbol books.
//
// Symbols are addressed by "stock locate", a dense 16-bit index NASDAQ
// assigns each day in the Stock Directory ('R') messages. Every message
// carries it in the header, so finding the right book is a direct array
// index - no string hashing of symbols on the hot path.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "feed/book.hpp"
#include "feed/itch.hpp"
#include "feed/order_store.hpp"

namespace feed {

struct FeedStats {
    std::uint64_t systemEvents = 0, directory = 0;
    std::uint64_t adds = 0, executions = 0, cancels = 0, deletes = 0, replaces = 0, trades = 0;
    std::uint64_t executedShares = 0, hiddenTradeShares = 0;

    // Integrity counters. All zero on a clean, gap-free feed.
    std::uint64_t unknownOrder = 0;  // event for a ref we don't have (e.g. after a gap)
    std::uint64_t duplicateRef = 0;
    std::uint64_t storeFull    = 0;
    std::uint64_t bookMismatch = 0;  // order known but its price level missing
};

class FeedHandler : public itch::HandlerBase {
public:
    static constexpr std::size_t kMaxLocate = 65536;

    explicit FeedHandler(std::size_t orderCapacity)
        : orders_(orderCapacity), books_(kMaxLocate), symbols_(kMaxLocate) {
        for (auto& s : symbols_) s.fill(' ');
    }

    // ------------------------------------------------------- ITCH callbacks

    void onSystemEvent(const itch::SystemEvent& m) {
        ++stats_.systemEvents;
        lastSystemEvent_ = m.eventCode;
    }

    void onStockDirectory(const itch::StockDirectory& m) {
        ++stats_.directory;
        std::memcpy(symbols_[m.hdr.locate].data(), m.stock, 8);
        books_[m.hdr.locate].reserve(64);  // pre-size so the trading day doesn't reallocate
    }

    void onAddOrder(const itch::AddOrder& m) {
        ++stats_.adds;
        insertOrder(m.ref, m.hdr.locate, m.side, m.price, m.shares);
    }

    void onOrderExecuted(const itch::OrderExecuted& m) {
        ++stats_.executions;
        stats_.executedShares += m.shares;
        reduceOrder(m.ref, m.shares);
    }

    // Execution at a price other than the order's displayed price (e.g. in
    // a cross). The resting order's book price is unchanged.
    void onOrderExecutedWithPrice(const itch::OrderExecutedWithPrice& m) {
        ++stats_.executions;
        stats_.executedShares += m.shares;
        reduceOrder(m.ref, m.shares);
    }

    void onOrderCancel(const itch::OrderCancel& m) {
        ++stats_.cancels;
        reduceOrder(m.ref, m.shares);
    }

    void onOrderDelete(const itch::OrderDelete& m) {
        ++stats_.deletes;
        OrderRecord* o = orders_.find(m.ref);
        if (o == nullptr) { ++stats_.unknownOrder; return; }
        removeOrder(o);
    }

    // Cancel-replace: the original order leaves the book and a new one with
    // a new reference number takes its place, keeping side and symbol.
    void onOrderReplace(const itch::OrderReplace& m) {
        ++stats_.replaces;
        OrderRecord* o = orders_.find(m.origRef);
        if (o == nullptr) { ++stats_.unknownOrder; return; }
        const std::uint16_t locate = o->locate;
        const char side = o->side;
        removeOrder(o);
        insertOrder(m.newRef, locate, side, m.price, m.shares);
    }

    // Execution against a hidden order: never visible in the book.
    void onTrade(const itch::Trade& m) {
        ++stats_.trades;
        stats_.hiddenTradeShares += m.shares;
    }

    // ------------------------------------------------------------- queries

    const Book& book(std::uint16_t locate) const { return books_[locate]; }
    const FeedStats& stats() const { return stats_; }
    std::size_t liveOrders() const { return orders_.size(); }
    char lastSystemEvent() const { return lastSystemEvent_; }

    std::string symbol(std::uint16_t locate) const {
        const auto& s = symbols_[locate];
        std::size_t n = 8;
        while (n > 0 && s[n - 1] == ' ') --n;
        return std::string(s.data(), n);
    }

    // Linear scan; for tooling only.
    int findLocate(const std::string& sym) const {
        for (std::size_t i = 0; i < kMaxLocate; ++i)
            if (symbol(static_cast<std::uint16_t>(i)) == sym) return static_cast<int>(i);
        return -1;
    }

private:
    void insertOrder(std::uint64_t ref, std::uint16_t locate, char side, std::uint32_t price,
                     std::uint32_t shares) {
        OrderRecord* o = nullptr;
        switch (orders_.insert(ref, &o)) {
            case OrderStore::InsertResult::Duplicate: ++stats_.duplicateRef; return;
            case OrderStore::InsertResult::Full:      ++stats_.storeFull; return;
            case OrderStore::InsertResult::Inserted:  break;
        }
        o->price  = price;
        o->shares = shares;
        o->locate = locate;
        o->side   = side;
        books_[locate].add(side, price, shares);
    }

    void reduceOrder(std::uint64_t ref, std::uint32_t shares) {
        OrderRecord* o = orders_.find(ref);
        if (o == nullptr) { ++stats_.unknownOrder; return; }
        if (shares >= o->shares) { removeOrder(o); return; }
        o->shares -= shares;
        if (!books_[o->locate].reduce(o->side, o->price, shares, false)) ++stats_.bookMismatch;
    }

    void removeOrder(OrderRecord* o) {
        if (!books_[o->locate].reduce(o->side, o->price, o->shares, true)) ++stats_.bookMismatch;
        orders_.erase(o);
    }

    OrderStore                       orders_;
    std::vector<Book>                books_;
    std::vector<std::array<char, 8>> symbols_;
    FeedStats                        stats_;
    char                             lastSystemEvent_ = ' ';
};

}  // namespace feed
