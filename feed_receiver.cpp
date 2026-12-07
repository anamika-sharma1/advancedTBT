// The live feed handler: receives MoldUDP64 packets over UDP, checks
// sequence numbers, decodes ITCH and maintains the books.
//
// On a gap, it logs the missing range and continues. A production handler
// would request the missing messages from the exchange's retransmission
// (re-request) server, or mark affected books stale and resync from a
// snapshot, before trusting those books again. See README.
//
// usage: feed_receiver <ip> <port> [--iface IP] [--busy-poll] [--symbol SYM]
// Start the receiver first, then the publisher.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "feed/feed_handler.hpp"
#include "feed/framing.hpp"
#include "net.hpp"

using namespace feed;
using Clock = std::chrono::steady_clock;

namespace {
std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

double pct(std::vector<std::uint32_t>& v, double p) {
    if (v.empty()) return 0;
    const auto k = static_cast<std::size_t>(p * static_cast<double>(v.size() - 1));
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return v[k];
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <ip> <port> [--iface ip] [--busy-poll] [--symbol SYM]\n",
                     argv[0]);
        return 1;
    }
    const std::string ip = argv[1];
    const auto port = static_cast<unsigned short>(std::atoi(argv[2]));
    std::string iface, symbol = "AAPL";
    bool busyPoll = false;
    for (int i = 3; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--busy-poll")) busyPoll = true;
        else if (!std::strcmp(argv[i], "--iface") && i + 1 < argc) iface = argv[++i];
        else if (!std::strcmp(argv[i], "--symbol") && i + 1 < argc) symbol = argv[++i];
    }
    std::signal(SIGINT, onSignal);

    const int fd = net::makeReceiver(ip, port, iface, busyPoll);
    std::printf("listening on %s:%u (%s, %s)\n", ip.c_str(), port,
                net::isMulticast(ip) ? "multicast" : "unicast",
                busyPoll ? "busy-poll" : "blocking");

    FeedHandler fh(1u << 22);
    mold::SequenceTracker tracker;
    std::vector<std::uint32_t> procNs;
    procNs.reserve(1 << 22);

    alignas(64) std::uint8_t buf[2048];
    std::uint64_t packets = 0, bytes = 0, messages = 0, badPackets = 0;
    Clock::time_point firstPacket{}, lastPacket{};
    bool started = false, ended = false;

    while (!g_stop && !ended) {
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n < 0) {
            // Nothing arrived (EAGAIN in busy-poll, or the 200 ms timeout).
            if (started && Clock::now() - lastPacket > std::chrono::seconds(3)) {
                std::printf("no data for 3 s, stopping (end-of-session never arrived)\n");
                break;
            }
            continue;
        }
        const auto t0 = Clock::now();
        if (!started) { started = true; firstPacket = t0; }
        lastPacket = t0;
        ++packets;
        bytes += static_cast<std::uint64_t>(n);

        mold::PacketHeader hdr{};
        if (!mold::readHeader(buf, static_cast<std::size_t>(n), hdr)) { ++badPackets; continue; }

        const auto d = tracker.onPacket(hdr.sequence, hdr.count);
        if (d.gapLen) {
            if (tracker.gapEvents() <= 10)
                std::printf("GAP: missed seq %llu..%llu (%llu messages)\n",
                            (unsigned long long)d.gapStart,
                            (unsigned long long)(d.gapStart + d.gapLen - 1),
                            (unsigned long long)d.gapLen);
            else if (tracker.gapEvents() == 11)
                std::printf("... further gaps counted silently\n");
        }
        if (hdr.count == mold::kEndOfSession) { ended = true; break; }
        if (!d.process) continue;

        std::uint16_t idx = 0;
        const bool ok = mold::forEachMessage(buf, static_cast<std::size_t>(n), hdr.count,
            [&](const std::uint8_t* m, std::uint16_t len) {
                if (idx++ < d.skip) return;
                itch::parseMessage(m, len, fh);
                ++messages;
            });
        if (!ok) ++badPackets;

        procNs.push_back(static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count()));
    }

    const double secs = std::chrono::duration<double>(lastPacket - firstPacket).count();
    const FeedStats& st = fh.stats();
    std::printf("\nReceived %llu packets, %llu messages, %.1f MB in %.2f s%s\n",
                (unsigned long long)packets, (unsigned long long)messages,
                static_cast<double>(bytes) / 1e6, secs, ended ? " (end of session)" : "");
    std::printf("Sequence: next expected %llu, gaps %llu, missed messages %llu, duplicates %llu, bad packets %llu\n",
                (unsigned long long)tracker.expected(), (unsigned long long)tracker.gapEvents(),
                (unsigned long long)tracker.missedMessages(), (unsigned long long)tracker.duplicates(),
                (unsigned long long)badPackets);
    std::printf("Per-packet processing (decode + book): p50 %.0f ns  p99 %.0f ns  p99.9 %.0f ns\n",
                pct(procNs, 0.5), pct(procNs, 0.99), pct(procNs, 0.999));
    std::printf("Integrity: unknownOrder %llu  bookMismatch %llu  duplicateRef %llu%s\n",
                (unsigned long long)st.unknownOrder, (unsigned long long)st.bookMismatch,
                (unsigned long long)st.duplicateRef,
                tracker.gapEvents() ? "  (non-zero is expected after gaps: books are stale)" : "");

    const int loc = fh.findLocate(symbol);
    if (loc > 0) {
        const Book& b = fh.book(static_cast<std::uint16_t>(loc));
        const Level* bid = b.bestBid();
        const Level* ask = b.bestAsk();
        std::printf("%s top of book: ", symbol.c_str());
        if (bid) std::printf("%llu @ %u.%04u", (unsigned long long)bid->shares, bid->price / 10000, bid->price % 10000);
        else std::printf("-");
        std::printf("  |  ");
        if (ask) std::printf("%u.%04u x %llu", ask->price / 10000, ask->price % 10000, (unsigned long long)ask->shares);
        else std::printf("-");
        std::printf("\n");
    }
    ::close(fd);
    return 0;
}
