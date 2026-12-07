// Replays an ITCH 5.0 file (synthetic or a real NASDAQ file) through the
// decoder and the feed handler, and reports throughput and final books.
//
// Two timed passes separate the cost of decoding from the cost of
// maintaining the books:
//   1. decode only  - every message decoded, fields consumed into a checksum
//   2. full handler - decode + order store + book updates
//
// usage: itch_replay <file.itch> [--symbol SYM] [--orders N]
// Real NASDAQ files are gzipped: gunzip them first.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "feed/feed_handler.hpp"
#include "feed/framing.hpp"
#include "feed/mapped_file.hpp"

using namespace feed;
using Clock = std::chrono::steady_clock;

namespace {

// Consumes decoded fields so the compiler cannot optimise decoding away.
struct ChecksumHandler : itch::HandlerBase {
    std::uint64_t sum = 0;
    void onAddOrder(const itch::AddOrder& m) { sum += m.ref ^ m.price ^ m.shares ^ m.hdr.timestamp; }
    void onOrderExecuted(const itch::OrderExecuted& m) { sum += m.ref ^ m.shares; }
    void onOrderExecutedWithPrice(const itch::OrderExecutedWithPrice& m) { sum += m.ref ^ m.price; }
    void onOrderCancel(const itch::OrderCancel& m) { sum += m.ref ^ m.shares; }
    void onOrderDelete(const itch::OrderDelete& m) { sum += m.ref; }
    void onOrderReplace(const itch::OrderReplace& m) { sum += m.origRef ^ m.newRef ^ m.price; }
    void onTrade(const itch::Trade& m) { sum += m.price ^ m.shares; }
};

void printPrice(std::uint32_t p) {
    std::printf("%10u.%04u", p / 10000, p % 10000);
}

void printTop(const FeedHandler& fh, std::uint16_t loc) {
    const Book& b = fh.book(loc);
    std::printf("  %-8s  ", fh.symbol(loc).c_str());
    if (const Level* bid = b.bestBid()) {
        std::printf("%7llu @", (unsigned long long)bid->shares);
        printPrice(bid->price);
    } else {
        std::printf("%7s  %14s", "-", "-");
    }
    std::printf("   |  ");
    if (const Level* ask = b.bestAsk()) {
        printPrice(ask->price);
        std::printf(" x %-7llu", (unsigned long long)ask->shares);
    } else {
        std::printf("%14s   %-7s", "-", "-");
    }
    std::printf("  levels %zu/%zu  updates %llu\n", b.depth('B'), b.depth('S'),
                (unsigned long long)b.updates());
}

void printLadder(const FeedHandler& fh, std::uint16_t loc, std::size_t depth) {
    const Book& b = fh.book(loc);
    std::vector<Level> asks;
    b.forEachLevel('S', depth, [&](const Level& l) { asks.push_back(l); });
    std::printf("\n%s depth (top %zu)\n", fh.symbol(loc).c_str(), depth);
    std::printf("         price        shares  orders\n");
    for (auto it = asks.rbegin(); it != asks.rend(); ++it) {
        std::printf("  ask "); printPrice(it->price);
        std::printf("  %10llu  %6u\n", (unsigned long long)it->shares, it->orders);
    }
    std::printf("  ----------------------------------\n");
    b.forEachLevel('B', depth, [](const Level& l) {
        std::printf("  bid "); printPrice(l.price);
        std::printf("  %10llu  %6u\n", (unsigned long long)l.shares, l.orders);
    });
}

void printRate(const char* label, std::uint64_t msgs, std::size_t bytes, double secs) {
    std::printf("  %-14s %8.3f s   %7.2f M msgs/s   %6.1f ns/msg   %6.2f GB/s\n", label, secs,
                static_cast<double>(msgs) / secs / 1e6, secs * 1e9 / static_cast<double>(msgs),
                static_cast<double>(bytes) / secs / 1e9);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file.itch> [--symbol SYM] [--orders N]\n", argv[0]);
        return 1;
    }
    std::string symbol = "AAPL";
    std::size_t orderCapacity = 1u << 23;  // 8M slots, ~200 MB
    for (int i = 2; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--symbol")) symbol = argv[i + 1];
        else if (!std::strcmp(argv[i], "--orders")) orderCapacity = std::strtoull(argv[i + 1], nullptr, 10);
    }

    MappedFile file(argv[1]);
    std::printf("File: %s (%.1f MB)\n", argv[1], static_cast<double>(file.size()) / 1e6);
    file.prefault();

    // --------------------------------------------- message type breakdown
    std::uint64_t typeCount[256] = {};
    {
        std::size_t pos = 0;
        while (pos + 2 <= file.size()) {
            const std::uint16_t len = loadBE16(file.data() + pos);
            if (len > 0 && pos + 2 + len <= file.size()) ++typeCount[file.data()[pos + 2]];
            pos += 2 + std::size_t{len};
        }
    }

    // ------------------------------------------------------ pass 1: decode
    ChecksumHandler ck;
    auto t0 = Clock::now();
    const StreamStats s1 = parseLengthPrefixed(file.data(), file.size(), ck);
    auto t1 = Clock::now();
    const double decodeSecs = std::chrono::duration<double>(t1 - t0).count();

    // ------------------------------------------------ pass 2: full handler
    FeedHandler fh(orderCapacity);
    t0 = Clock::now();
    const StreamStats s2 = parseLengthPrefixed(file.data(), file.size(), fh);
    t1 = Clock::now();
    const double fullSecs = std::chrono::duration<double>(t1 - t0).count();

    // -------------------------------------------------------------- report
    std::printf("\nMessages: %llu  (handled %llu, skipped %llu, unknown %llu, malformed %llu)%s\n",
                (unsigned long long)s2.messages, (unsigned long long)s2.handled,
                (unsigned long long)s2.skipped, (unsigned long long)s2.unknown,
                (unsigned long long)s2.malformed, s2.truncated ? "  [TRUNCATED FILE]" : "");

    std::printf("\nBy type:");
    int col = 0;
    for (int t = 0; t < 256; ++t) {
        if (!typeCount[t]) continue;
        std::printf("%s  %c:%-11llu", col++ % 6 ? "" : "\n", t, (unsigned long long)typeCount[t]);
    }
    std::printf("\n\nThroughput\n");
    printRate("decode only", s1.messages, s1.bytesConsumed, decodeSecs);
    printRate("decode + book", s2.messages, s2.bytesConsumed, fullSecs);
    std::printf("  (checksum %llx)\n", (unsigned long long)ck.sum);

    const FeedStats& st = fh.stats();
    std::printf("\nFeed: adds %llu  execs %llu  cancels %llu  deletes %llu  replaces %llu  hidden trades %llu\n",
                (unsigned long long)st.adds, (unsigned long long)st.executions,
                (unsigned long long)st.cancels, (unsigned long long)st.deletes,
                (unsigned long long)st.replaces, (unsigned long long)st.trades);
    std::printf("Live orders at end: %zu   last system event: '%c'\n", fh.liveOrders(),
                fh.lastSystemEvent());
    std::printf("Integrity: unknownOrder %llu  duplicateRef %llu  storeFull %llu  bookMismatch %llu  %s\n",
                (unsigned long long)st.unknownOrder, (unsigned long long)st.duplicateRef,
                (unsigned long long)st.storeFull, (unsigned long long)st.bookMismatch,
                (st.unknownOrder | st.duplicateRef | st.storeFull | st.bookMismatch) ? "<-- CHECK" : "OK");

    // Most active symbols.
    std::vector<std::uint16_t> locs;
    for (std::size_t i = 1; i < FeedHandler::kMaxLocate; ++i)
        if (fh.book(static_cast<std::uint16_t>(i)).updates()) locs.push_back(static_cast<std::uint16_t>(i));
    std::sort(locs.begin(), locs.end(), [&](std::uint16_t a, std::uint16_t b) {
        return fh.book(a).updates() > fh.book(b).updates();
    });
    std::printf("\nMost active symbols (top of book at end of file):\n");
    for (std::size_t i = 0; i < std::min<std::size_t>(8, locs.size()); ++i) printTop(fh, locs[i]);

    const int loc = fh.findLocate(symbol);
    if (loc > 0) printLadder(fh, static_cast<std::uint16_t>(loc), 10);
    else std::printf("\nSymbol %s not found (use --symbol)\n", symbol.c_str());
    return 0;
}
