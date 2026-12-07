// Simulates the exchange side: reads an ITCH file, packs messages into
// MoldUDP64 packets and sends them over UDP (multicast or unicast).
//
// --drop P   deliberately skips P% of packets (sequence numbers still
//            advance) so you can watch the receiver detect gaps.
// --rate N   packets per second (0 = as fast as possible).
//
// usage: mold_publisher <file.itch> <ip> <port> [--rate N] [--drop P] [--iface IP]

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>

#include "feed/framing.hpp"
#include "feed/mapped_file.hpp"
#include "net.hpp"

using namespace feed;
using Clock = std::chrono::steady_clock;

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr,
                     "usage: %s <file.itch> <ip> <port> [--rate pkts/s] [--drop pct] [--iface ip]\n",
                     argv[0]);
        return 1;
    }
    const std::string ip = argv[2];
    const auto port = static_cast<unsigned short>(std::atoi(argv[3]));
    double rate = 200'000, dropPct = 0;
    std::string iface;
    for (int i = 4; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--rate")) rate = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--drop")) dropPct = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--iface")) iface = argv[i + 1];
    }

    MappedFile file(argv[1]);
    const int fd = net::makeSender(ip, iface);
    const sockaddr_in dst = net::makeAddr(ip, port);
    const char session[10] = {'S','E','S','S','I','O','N','0','0','1'};

    std::mt19937_64 rng(7);
    std::uniform_real_distribution<double> uni(0, 100);

    std::uint8_t pkt[mold::kMaxPacket];
    std::uint64_t seq = 1, packets = 0, dropped = 0, messages = 0;
    const auto start = Clock::now();
    const auto interval = rate > 0 ? std::chrono::duration<double>(1.0 / rate) : Clock::duration::zero();

    auto send = [&](std::size_t len) {
        ::sendto(fd, pkt, len, 0, reinterpret_cast<const sockaddr*>(&dst), sizeof dst);
    };

    std::size_t pos = 0;
    while (pos + 2 <= file.size()) {
        // Fill one packet with as many whole messages as fit.
        std::size_t len = mold::kHeaderSize;
        std::uint16_t count = 0;
        while (pos + 2 <= file.size()) {
            const std::uint16_t mlen = loadBE16(file.data() + pos);
            if (len + 2 + mlen > sizeof pkt || pos + 2 + mlen > file.size()) break;
            std::memcpy(pkt + len, file.data() + pos, 2 + std::size_t{mlen});
            len += 2 + std::size_t{mlen};
            pos += 2 + std::size_t{mlen};
            ++count;
        }
        if (count == 0) break;
        mold::writeHeader(pkt, session, seq, count);

        if (dropPct > 0 && uni(rng) < dropPct) ++dropped;
        else send(len);

        seq += count;
        messages += count;
        ++packets;

        if (rate > 0) {  // simple pacing: busy-wait until this packet's slot
            const auto due = start + std::chrono::duration_cast<Clock::duration>(interval * packets);
            while (Clock::now() < due) {}
        }
    }

    // End of session, sent a few times since UDP is unreliable.
    mold::writeHeader(pkt, session, seq, mold::kEndOfSession);
    for (int i = 0; i < 5; ++i) {
        send(mold::kHeaderSize);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    const double secs = std::chrono::duration<double>(Clock::now() - start).count();
    std::printf("sent %llu packets (%llu messages) in %.2f s, deliberately dropped %llu packets\n",
                (unsigned long long)(packets - dropped), (unsigned long long)messages, secs,
                (unsigned long long)dropped);
    ::close(fd);
    return 0;
}
