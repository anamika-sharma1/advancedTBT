// Dependency-free unit tests. CHECK (not assert) so tests also run in Release.

#include <cstdio>
#include <random>
#include <unordered_map>
#include <vector>

#include "feed/feed_handler.hpp"
#include "feed/framing.hpp"
#include "feed/itch_encode.hpp"

using namespace feed;
using namespace feed::itch;

static int g_checks = 0, g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

#define TEST(name) static void name()
#define RUN(name)                                                                     \
    do {                                                                              \
        int before = g_failures;                                                      \
        name();                                                                       \
        std::printf("%s %s\n", g_failures == before ? "[PASS]" : "[FAIL]", #name);    \
    } while (0)

static char SYM[8];

// Records the last decoded message of each type.
struct Capture : HandlerBase {
    int calls = 0;
    SystemEvent se{}; StockDirectory sd{}; AddOrder add{}; OrderExecuted ex{};
    OrderExecutedWithPrice exp{}; OrderCancel cx{}; OrderDelete del{}; OrderReplace rep{}; Trade tr{};
    void onSystemEvent(const SystemEvent& m) { se = m; ++calls; }
    void onStockDirectory(const StockDirectory& m) { sd = m; ++calls; }
    void onAddOrder(const AddOrder& m) { add = m; ++calls; }
    void onOrderExecuted(const OrderExecuted& m) { ex = m; ++calls; }
    void onOrderExecutedWithPrice(const OrderExecutedWithPrice& m) { exp = m; ++calls; }
    void onOrderCancel(const OrderCancel& m) { cx = m; ++calls; }
    void onOrderDelete(const OrderDelete& m) { del = m; ++calls; }
    void onOrderReplace(const OrderReplace& m) { rep = m; ++calls; }
    void onTrade(const Trade& m) { tr = m; ++calls; }
};

// ---------------------------------------------------------------- endian

TEST(endian_roundtrip) {
    std::uint8_t b[8];
    storeBE16(b, 0x1234);            CHECK(b[0] == 0x12 && b[1] == 0x34);  CHECK(loadBE16(b) == 0x1234);
    storeBE32(b, 0xDEADBEEF);        CHECK(b[0] == 0xDE);                  CHECK(loadBE32(b) == 0xDEADBEEF);
    storeBE48(b, 0x0102030405060ull);CHECK(loadBE48(b) == 0x0102030405060ull);
    storeBE64(b, 0x1122334455667788ull); CHECK(b[0] == 0x11 && b[7] == 0x88);
    CHECK(loadBE64(b) == 0x1122334455667788ull);
}

// --------------------------------------------------------------- decoder

TEST(decode_every_handled_type) {
    std::uint8_t m[64];
    Capture c;
    const std::uint64_t ts = 34200123456789ull;

    CHECK(parseMessage(m, encodeSystemEvent(m, ts, 'Q'), c) == ParseResult::Handled);
    CHECK(c.se.eventCode == 'Q' && c.se.hdr.timestamp == ts);

    CHECK(parseMessage(m, encodeStockDirectory(m, 7, ts, SYM, 100), c) == ParseResult::Handled);
    CHECK(c.sd.hdr.locate == 7 && c.sd.roundLotSize == 100 && c.sd.stock[0] == 'A');

    CHECK(parseMessage(m, encodeAddOrder(m, 7, ts, 99, 'B', 300, SYM, 1234500), c) == ParseResult::Handled);
    CHECK(c.add.ref == 99 && c.add.side == 'B' && c.add.shares == 300 && c.add.price == 1234500);
    CHECK(!c.add.hasMpid && c.add.hdr.locate == 7 && c.add.hdr.timestamp == ts);

    CHECK(parseMessage(m, encodeAddOrder(m, 7, ts, 100, 'S', 200, SYM, 1234600, "GSCO"), c) == ParseResult::Handled);
    CHECK(c.add.hasMpid && c.add.mpid[0] == 'G' && c.add.mpid[3] == 'O' && c.add.side == 'S');

    CHECK(parseMessage(m, encodeOrderExecuted(m, 7, ts, 99, 100, 555), c) == ParseResult::Handled);
    CHECK(c.ex.ref == 99 && c.ex.shares == 100 && c.ex.matchNumber == 555);

    CHECK(parseMessage(m, encodeOrderExecutedWithPrice(m, 7, ts, 99, 50, 556, 'Y', 1234400), c) == ParseResult::Handled);
    CHECK(c.exp.shares == 50 && c.exp.price == 1234400 && c.exp.printable == 'Y');

    CHECK(parseMessage(m, encodeOrderCancel(m, 7, ts, 99, 25), c) == ParseResult::Handled);
    CHECK(c.cx.ref == 99 && c.cx.shares == 25);

    CHECK(parseMessage(m, encodeOrderDelete(m, 7, ts, 99), c) == ParseResult::Handled);
    CHECK(c.del.ref == 99);

    CHECK(parseMessage(m, encodeOrderReplace(m, 7, ts, 99, 1000, 400, 1235000), c) == ParseResult::Handled);
    CHECK(c.rep.origRef == 99 && c.rep.newRef == 1000 && c.rep.shares == 400 && c.rep.price == 1235000);

    CHECK(parseMessage(m, encodeTrade(m, 7, ts, 0, 'B', 100, SYM, 1234500, 777), c) == ParseResult::Handled);
    CHECK(c.tr.shares == 100 && c.tr.price == 1234500 && c.tr.matchNumber == 777);

    CHECK(c.calls == 10);
}

TEST(decode_rejects_bad_input) {
    std::uint8_t m[64] = {};
    Capture c;
    const std::size_t len = encodeAddOrder(m, 1, 0, 1, 'B', 1, SYM, 1);
    CHECK(parseMessage(m, len - 1, c) == ParseResult::Malformed);  // truncated
    CHECK(parseMessage(m, 0, c) == ParseResult::Malformed);
    m[0] = 'Z';
    CHECK(parseMessage(m, 36, c) == ParseResult::Unknown);
    m[0] = 'I';  // NOII: valid ITCH, deliberately ignored
    CHECK(parseMessage(m, 50, c) == ParseResult::Skipped);
    CHECK(c.calls == 0);
}

TEST(length_prefixed_stream) {
    std::vector<std::uint8_t> s;
    std::uint8_t m[64];
    appendLengthPrefixed(s, m, encodeSystemEvent(m, 1, 'O'));
    appendLengthPrefixed(s, m, encodeOrderDelete(m, 1, 2, 5));
    Capture c;
    StreamStats st = parseLengthPrefixed(s.data(), s.size(), c);
    CHECK(st.messages == 2 && st.handled == 2 && !st.truncated);

    st = parseLengthPrefixed(s.data(), s.size() - 3, c);  // cut mid-message
    CHECK(st.messages == 1 && st.truncated);
}

// ----------------------------------------------------------- order store

TEST(order_store_basic) {
    OrderStore os(64);
    OrderRecord* r = nullptr;
    CHECK(os.insert(42, &r) == OrderStore::InsertResult::Inserted);
    r->shares = 100;
    CHECK(os.insert(42, &r) == OrderStore::InsertResult::Duplicate);
    CHECK(os.find(42) && os.find(42)->shares == 100);
    CHECK(os.find(43) == nullptr);
    os.erase(os.find(42));
    CHECK(os.find(42) == nullptr && os.size() == 0);
}

TEST(order_store_full) {
    OrderStore os(16);  // 75% load limit -> 12 entries
    OrderRecord* r = nullptr;
    int inserted = 0;
    for (std::uint64_t k = 1; k <= 20; ++k)
        if (os.insert(k, &r) == OrderStore::InsertResult::Inserted) ++inserted;
    CHECK(inserted == 12);
    CHECK(os.insert(100, &r) == OrderStore::InsertResult::Full);
}

// Randomised comparison against std::unordered_map. A small table forces
// long probe chains and wrap-around, which exercises backward-shift deletion.
TEST(order_store_matches_reference_model) {
    OrderStore os(256);
    std::unordered_map<std::uint64_t, std::uint32_t> ref;
    std::mt19937_64 rng(1);
    bool ok = true;
    for (int i = 0; i < 200000 && ok; ++i) {
        const std::uint64_t key = 1 + rng() % 400;
        if (rng() % 2) {
            OrderRecord* r = nullptr;
            auto res = os.insert(key, &r);
            if (res == OrderStore::InsertResult::Inserted) { r->shares = static_cast<std::uint32_t>(i); ref[key] = r->shares; }
            if (res == OrderStore::InsertResult::Duplicate && !ref.count(key)) ok = false;
            if (res == OrderStore::InsertResult::Inserted && ref.size() != os.size()) ok = false;
        } else if (OrderRecord* r = os.find(key)) {
            if (!ref.count(key) || ref[key] != r->shares) ok = false;
            os.erase(r);
            ref.erase(key);
        } else if (ref.count(key)) {
            ok = false;
        }
    }
    CHECK(ok);
    for (auto& [k, v] : ref) CHECK(os.find(k) && os.find(k)->shares == v);
    CHECK(os.size() == ref.size());
}

// ------------------------------------------------------------------ book

TEST(book_levels_sorted_and_aggregated) {
    Book b;
    b.add('B', 100, 10); b.add('B', 102, 5); b.add('B', 101, 7); b.add('B', 102, 3);
    b.add('S', 105, 4);  b.add('S', 103, 6); b.add('S', 104, 1);
    CHECK(b.bestBid()->price == 102 && b.bestBid()->shares == 8 && b.bestBid()->orders == 2);
    CHECK(b.bestAsk()->price == 103 && b.bestAsk()->shares == 6);
    CHECK(b.depth('B') == 3 && b.depth('S') == 3);

    std::vector<std::uint32_t> bids;
    b.forEachLevel('B', 10, [&](const Level& l) { bids.push_back(l.price); });
    CHECK(bids == (std::vector<std::uint32_t>{102, 101, 100}));
    std::vector<std::uint32_t> asks;
    b.forEachLevel('S', 10, [&](const Level& l) { asks.push_back(l.price); });
    CHECK(asks == (std::vector<std::uint32_t>{103, 104, 105}));
}

TEST(book_reduce_and_remove_level) {
    Book b;
    b.add('B', 100, 10); b.add('B', 100, 5);
    CHECK(b.reduce('B', 100, 4, false));
    CHECK(b.bestBid()->shares == 11 && b.bestBid()->orders == 2);
    CHECK(b.reduce('B', 100, 6, true));
    CHECK(b.bestBid()->orders == 1);
    CHECK(b.reduce('B', 100, 5, true));
    CHECK(b.bestBid() == nullptr);
    CHECK(!b.reduce('B', 100, 1, true));  // level gone: mismatch reported
}

// ---------------------------------------------------------- feed handler

struct FeedFixture {
    FeedHandler fh{1024};
    std::uint8_t m[64];
    void feed(std::size_t len) { parseMessage(m, len, fh); }
    FeedFixture() { feed(encodeStockDirectory(m, 1, 0, SYM)); }
    const Book& book() { return fh.book(1); }
};

TEST(feed_add_execute_cancel_delete) {
    FeedFixture f;
    f.feed(encodeAddOrder(f.m, 1, 1, 10, 'B', 500, SYM, 1000000));
    f.feed(encodeAddOrder(f.m, 1, 2, 11, 'B', 300, SYM, 1000000));
    f.feed(encodeAddOrder(f.m, 1, 3, 12, 'S', 200, SYM, 1000100));
    CHECK(f.book().bestBid()->shares == 800 && f.book().bestBid()->orders == 2);
    CHECK(f.book().bestAsk()->price == 1000100);

    f.feed(encodeOrderExecuted(f.m, 1, 4, 10, 200, 1));   // partial
    CHECK(f.book().bestBid()->shares == 600 && f.book().bestBid()->orders == 2);

    f.feed(encodeOrderCancel(f.m, 1, 5, 10, 300));        // cancels the rest of 10
    CHECK(f.book().bestBid()->shares == 300 && f.book().bestBid()->orders == 1);
    CHECK(f.fh.liveOrders() == 2);

    f.feed(encodeOrderDelete(f.m, 1, 6, 11));
    CHECK(f.book().bestBid() == nullptr);

    f.feed(encodeOrderExecutedWithPrice(f.m, 1, 7, 12, 200, 2, 'Y', 1000050));
    CHECK(f.book().bestAsk() == nullptr);
    CHECK(f.fh.liveOrders() == 0);
    CHECK(f.fh.stats().unknownOrder == 0 && f.fh.stats().bookMismatch == 0);
}

TEST(feed_replace_moves_order) {
    FeedFixture f;
    f.feed(encodeAddOrder(f.m, 1, 1, 10, 'S', 500, SYM, 1000200));
    f.feed(encodeOrderReplace(f.m, 1, 2, 10, 20, 100, 1000100));
    CHECK(f.book().depth('S') == 1);
    CHECK(f.book().bestAsk()->price == 1000100 && f.book().bestAsk()->shares == 100);
    f.feed(encodeOrderDelete(f.m, 1, 3, 10));  // old ref is gone
    CHECK(f.fh.stats().unknownOrder == 1);
    f.feed(encodeOrderDelete(f.m, 1, 4, 20));  // new ref works
    CHECK(f.book().bestAsk() == nullptr);
}

TEST(feed_hidden_trade_does_not_touch_book) {
    FeedFixture f;
    f.feed(encodeAddOrder(f.m, 1, 1, 10, 'B', 500, SYM, 1000000));
    f.feed(encodeTrade(f.m, 1, 2, 0, 'B', 100, SYM, 1000050, 9));
    CHECK(f.book().bestBid()->shares == 500);
    CHECK(f.fh.stats().trades == 1 && f.fh.stats().hiddenTradeShares == 100);
}

TEST(feed_symbols_isolated_by_locate) {
    FeedFixture f;
    char other[8]; padSymbol(other, "MSFT");
    f.feed(encodeStockDirectory(f.m, 2, 0, other));
    f.feed(encodeAddOrder(f.m, 1, 1, 10, 'B', 100, SYM, 1000000));
    f.feed(encodeAddOrder(f.m, 2, 2, 11, 'B', 200, other, 3000000));
    CHECK(f.fh.book(1).bestBid()->shares == 100);
    CHECK(f.fh.book(2).bestBid()->shares == 200);
    CHECK(f.fh.symbol(2) == "MSFT" && f.fh.findLocate("AAPL") == 1);
}

// ------------------------------------------------------------- MoldUDP64

TEST(mold_packet_roundtrip) {
    std::vector<std::uint8_t> pkt(mold::kHeaderSize);
    std::uint8_t m[64];
    appendLengthPrefixed(pkt, m, encodeOrderDelete(m, 1, 1, 5));
    appendLengthPrefixed(pkt, m, encodeOrderDelete(m, 1, 2, 6));
    const char session[10] = {'S','E','S','S','I','O','N','0','0','1'};
    mold::writeHeader(pkt.data(), session, 1000, 2);

    mold::PacketHeader h{};
    CHECK(mold::readHeader(pkt.data(), pkt.size(), h));
    CHECK(h.sequence == 1000 && h.count == 2 && h.session[9] == '1');

    Capture c;
    CHECK(mold::forEachMessage(pkt.data(), pkt.size(), h.count,
                               [&](const std::uint8_t* p, std::uint16_t l) { parseMessage(p, l, c); }));
    CHECK(c.calls == 2 && c.del.ref == 6);
    CHECK(!mold::forEachMessage(pkt.data(), pkt.size() - 1, h.count, [](const std::uint8_t*, std::uint16_t) {}));
}

TEST(sequence_tracker_in_order_gap_duplicate_overlap) {
    mold::SequenceTracker t;
    auto d = t.onPacket(1, 5);          // seq 1..5
    CHECK(d.process && d.skip == 0 && d.gapLen == 0 && t.expected() == 6);

    d = t.onPacket(6, 3);               // 6..8 in order
    CHECK(d.process && t.expected() == 9);

    d = t.onPacket(12, 2);              // 9..11 lost
    CHECK(d.process && d.gapStart == 9 && d.gapLen == 3 && t.expected() == 14);

    d = t.onPacket(6, 3);               // old duplicate
    CHECK(!d.process && t.duplicates() == 1);

    d = t.onPacket(13, 4);              // 13 seen already, 14..16 new
    CHECK(d.process && d.skip == 1 && t.expected() == 17);

    d = t.onPacket(20, 0);              // heartbeat reveals 17..19 lost
    CHECK(!d.process && d.gapStart == 17 && d.gapLen == 3 && t.expected() == 20);

    CHECK(t.gapEvents() == 2 && t.missedMessages() == 6);
}

TEST(sequence_tracker_late_join) {
    mold::SequenceTracker t;
    auto d = t.onPacket(5000, 2);
    CHECK(d.process && d.gapLen == 0 && t.expected() == 5002);
}

int main() {
    padSymbol(SYM, "AAPL");
    RUN(endian_roundtrip);
    RUN(decode_every_handled_type);
    RUN(decode_rejects_bad_input);
    RUN(length_prefixed_stream);
    RUN(order_store_basic);
    RUN(order_store_full);
    RUN(order_store_matches_reference_model);
    RUN(book_levels_sorted_and_aggregated);
    RUN(book_reduce_and_remove_level);
    RUN(feed_add_execute_cancel_delete);
    RUN(feed_replace_moves_order);
    RUN(feed_hidden_trade_does_not_touch_book);
    RUN(feed_symbols_isolated_by_locate);
    RUN(mold_packet_roundtrip);
    RUN(sequence_tracker_in_order_gap_duplicate_overlap);
    RUN(sequence_tracker_late_join);
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
