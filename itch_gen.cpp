// Generates a valid, internally consistent ITCH 5.0 file in NASDAQ's
// binary file format ([2-byte length][message]...), so the feed handler
// can be tested and benchmarked without the real (multi-GB) exchange file.
//
// The generator tracks every live order, so executes / cancels / deletes /
// replaces always reference real orders with valid share counts. A correct
// feed handler must therefore finish with zero integrity errors.
//
// usage: itch_gen <out.itch> [messages=20000000] [symbols=500] [seed=42]

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "feed/itch_encode.hpp"

using namespace feed;
using namespace feed::itch;

namespace {

struct Symbol {
    char          name[8];
    std::uint32_t mid;  // price in 1/10000 dollars
};

struct LiveOrder {
    std::uint64_t ref;
    std::uint32_t shares;
    std::uint32_t price;
    std::uint16_t locate;
    char          side;
};

constexpr std::uint32_t kTick = 100;  // $0.01

class Writer {
public:
    explicit Writer(std::FILE* f) : f_(f) { buf_.reserve(kFlush + 64); }
    ~Writer() { flush(); }

    void add(const std::uint8_t* msg, std::size_t len) {
        appendLengthPrefixed(buf_, msg, len);
        ++count_;
        bytes_ += 2 + len;
        if (buf_.size() >= kFlush) flush();
    }

    void flush() {
        if (!buf_.empty()) std::fwrite(buf_.data(), 1, buf_.size(), f_);
        buf_.clear();
    }

    std::uint64_t count() const { return count_; }
    std::uint64_t bytes() const { return bytes_; }

private:
    static constexpr std::size_t kFlush = 1 << 20;
    std::FILE*                f_;
    std::vector<std::uint8_t> buf_;
    std::uint64_t             count_ = 0;
    std::uint64_t             bytes_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <out.itch> [messages] [symbols] [seed]\n", argv[0]);
        return 1;
    }
    const std::uint64_t target  = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 20'000'000;
    const std::size_t   nSyms   = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 500;
    const std::uint64_t seed    = argc > 4 ? std::strtoull(argv[4], nullptr, 10) : 42;

    if (nSyms == 0 || nSyms > 65000) { std::fprintf(stderr, "symbols must be 1..65000\n"); return 1; }

    std::FILE* f = std::fopen(argv[1], "wb");
    if (!f) { std::perror("fopen"); return 1; }

    std::mt19937_64 rng(seed);
    auto rnd = [&](std::uint64_t n) { return rng() % n; };

    Writer w(f);
    std::uint8_t msg[64];
    std::uint64_t ts = 4ull * 3600 * 1'000'000'000;  // 04:00:00 pre-market
    auto tick = [&] { ts += 1 + rnd(2000); return ts; };

    // ---------------------------------------------------- start of day
    w.add(msg, encodeSystemEvent(msg, tick(), 'O'));

    std::vector<Symbol> syms(nSyms);
    for (std::size_t i = 0; i < nSyms; ++i) {
        char name[24];
        std::snprintf(name, sizeof name, "S%05zu", i);
        if (i == 0) std::snprintf(name, sizeof name, "AAPL");
        if (i == 1) std::snprintf(name, sizeof name, "MSFT");
        if (i == 2) std::snprintf(name, sizeof name, "NVDA");
        padSymbol(syms[i].name, name);
        syms[i].mid = static_cast<std::uint32_t>((10 + rnd(490)) * 10000);  // $10..$500
        w.add(msg, encodeStockDirectory(msg, static_cast<std::uint16_t>(i + 1), tick(),
                                        syms[i].name));
    }
    w.add(msg, encodeSystemEvent(msg, tick(), 'S'));
    ts = 34200ull * 1'000'000'000;  // 09:30:00
    w.add(msg, encodeSystemEvent(msg, ts, 'Q'));

    // ---------------------------------------------------------- trading
    std::vector<LiveOrder> live;
    live.reserve(nSyms * 1000);
    std::uint64_t nextRef = 1, nextMatch = 1;
    const std::size_t warmup = nSyms * 300;  // build initial books first

    // Skew symbol choice: a few names get most of the flow, like real markets.
    auto pickLocate = [&]() -> std::uint16_t {
        std::uint64_t a = rnd(nSyms), b = rnd(nSyms);
        return static_cast<std::uint16_t>(std::min(a, b) + 1);
    };

    auto addOrder = [&]() {
        const std::uint16_t loc = pickLocate();
        Symbol& s = syms[loc - 1u];
        const char side = rnd(2) ? 'B' : 'S';
        const std::uint32_t k = static_cast<std::uint32_t>(std::min(rnd(20), rnd(20)));  // near top
        const std::uint32_t px = side == 'B' ? s.mid - k * kTick : s.mid + (k + 1) * kTick;
        const std::uint32_t sh = static_cast<std::uint32_t>(100 * (1 + rnd(10)));
        const std::uint64_t ref = nextRef++;
        const char* mpid = rnd(100) < 15 ? "GSCO" : nullptr;
        w.add(msg, encodeAddOrder(msg, loc, tick(), ref, side, sh, s.name, px, mpid));
        live.push_back({ref, sh, px, loc, side});
    };

    auto removeAt = [&](std::size_t i) {
        live[i] = live.back();
        live.pop_back();
    };

    while (w.count() < target) {
        // Mid prices stay fixed: bids always rest below the mid and asks
        // above it, so books never cross. (Old orders would cross a moving
        // mid, and a real exchange feed is never crossed.)
        //
        // Keep the live order count between `warmup` and 3x warmup so the
        // flow is balanced, like a real trading day.
        const std::uint64_t r = rnd(100);
        if (live.size() < warmup || (r < 40 && live.size() < 3 * warmup)) {
            addOrder();
            continue;
        }

        const std::size_t i = rnd(live.size());
        LiveOrder& o = live[i];

        if (r < 62) {                                   // delete
            w.add(msg, encodeOrderDelete(msg, o.locate, tick(), o.ref));
            removeAt(i);
        } else if (r < 70) {                            // partial cancel
            if (o.shares <= 100) {
                w.add(msg, encodeOrderDelete(msg, o.locate, tick(), o.ref));
                removeAt(i);
            } else {
                const std::uint32_t c = static_cast<std::uint32_t>(100 * (1 + rnd(o.shares / 100 - 1)));
                w.add(msg, encodeOrderCancel(msg, o.locate, tick(), o.ref, c));
                o.shares -= c;
            }
        } else if (r < 82) {                            // execution
            const std::uint32_t e = static_cast<std::uint32_t>(100 * (1 + rnd(o.shares / 100)));
            if (rnd(10) == 0) {
                w.add(msg, encodeOrderExecutedWithPrice(msg, o.locate, tick(), o.ref, e,
                                                        nextMatch++, 'Y', o.price));
            } else {
                w.add(msg, encodeOrderExecuted(msg, o.locate, tick(), o.ref, e, nextMatch++));
            }
            if (e >= o.shares) removeAt(i); else o.shares -= e;
        } else if (r < 96) {                            // cancel-replace
            const Symbol& s = syms[o.locate - 1u];
            const std::uint32_t k = static_cast<std::uint32_t>(rnd(10));
            const std::uint32_t px = o.side == 'B' ? s.mid - k * kTick : s.mid + (k + 1) * kTick;
            const std::uint32_t sh = static_cast<std::uint32_t>(100 * (1 + rnd(10)));
            const std::uint64_t newRef = nextRef++;
            w.add(msg, encodeOrderReplace(msg, o.locate, tick(), o.ref, newRef, sh, px));
            o.ref = newRef; o.price = px; o.shares = sh;
        } else {                                        // hidden trade
            const std::uint16_t loc = pickLocate();
            const Symbol& s = syms[loc - 1u];
            w.add(msg, encodeTrade(msg, loc, tick(), 0, rnd(2) ? 'B' : 'S',
                                   static_cast<std::uint32_t>(100 * (1 + rnd(5))), s.name,
                                   s.mid, nextMatch++));
        }
    }

    // ------------------------------------------------------- end of day
    w.add(msg, encodeSystemEvent(msg, tick(), 'M'));
    w.add(msg, encodeSystemEvent(msg, tick(), 'E'));
    w.add(msg, encodeSystemEvent(msg, tick(), 'C'));
    w.flush();
    std::fclose(f);

    std::printf("wrote %llu messages (%.1f MB), %zu symbols, %zu live orders at close -> %s\n",
                (unsigned long long)w.count(), static_cast<double>(w.bytes()) / 1e6, nSyms,
                live.size(), argv[1]);
    return 0;
}
