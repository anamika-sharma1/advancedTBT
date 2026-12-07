#pragma once

// Two ways ITCH messages arrive:
//
// 1. NASDAQ historical files: a stream of [2-byte BE length][message].
//
// 2. Live: MoldUDP64 packets over UDP multicast:
//      session        10 bytes  ASCII
//      sequence       8 bytes   seq number of the FIRST message in this packet
//      message count  2 bytes   0 = heartbeat, 0xFFFF = end of session
//      then `count` x [2-byte BE length][message]
//
//    UDP can drop, duplicate or reorder packets, so the receiver tracks the
//    next expected sequence number and detects gaps.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "feed/endian.hpp"
#include "feed/itch.hpp"

namespace feed {

// ------------------------------------------------------- length-prefixed file

struct StreamStats {
    std::uint64_t messages  = 0;
    std::uint64_t handled   = 0;
    std::uint64_t skipped   = 0;
    std::uint64_t unknown   = 0;
    std::uint64_t malformed = 0;
    std::size_t   bytesConsumed = 0;
    bool          truncated = false;  // stream ended mid-message
};

template <typename Handler>
StreamStats parseLengthPrefixed(const std::uint8_t* data, std::size_t size, Handler& h) {
    StreamStats s;
    std::size_t pos = 0;
    while (pos + 2 <= size) {
        const std::uint16_t len = loadBE16(data + pos);
        if (pos + 2 + len > size) break;
        switch (itch::parseMessage(data + pos + 2, len, h)) {
            case itch::ParseResult::Handled:   ++s.handled; break;
            case itch::ParseResult::Skipped:   ++s.skipped; break;
            case itch::ParseResult::Unknown:   ++s.unknown; break;
            case itch::ParseResult::Malformed: ++s.malformed; break;
        }
        ++s.messages;
        pos += 2 + std::size_t{len};
    }
    s.bytesConsumed = pos;
    s.truncated = (pos != size);
    return s;
}

// ------------------------------------------------------------------ MoldUDP64

namespace mold {

constexpr std::size_t   kHeaderSize   = 20;
constexpr std::uint16_t kHeartbeat    = 0;
constexpr std::uint16_t kEndOfSession = 0xFFFF;
constexpr std::size_t   kMaxPacket    = 1472;  // fits a 1500-byte Ethernet MTU

struct PacketHeader {
    char          session[10];
    std::uint64_t sequence;
    std::uint16_t count;
};

inline bool readHeader(const std::uint8_t* p, std::size_t len, PacketHeader& out) {
    if (len < kHeaderSize) return false;
    std::memcpy(out.session, p, 10);
    out.sequence = loadBE64(p + 10);
    out.count    = loadBE16(p + 18);
    return true;
}

inline void writeHeader(std::uint8_t* p, const char session[10], std::uint64_t seq,
                        std::uint16_t count) {
    std::memcpy(p, session, 10);
    storeBE64(p + 10, seq);
    storeBE16(p + 18, count);
}

// Calls f(const uint8_t* msg, uint16_t len) for each message after the
// header. Returns false if the packet is shorter than its count claims.
template <typename F>
bool forEachMessage(const std::uint8_t* packet, std::size_t len, std::uint16_t count, F&& f) {
    std::size_t pos = kHeaderSize;
    for (std::uint16_t i = 0; i < count; ++i) {
        if (pos + 2 > len) return false;
        const std::uint16_t mlen = loadBE16(packet + pos);
        if (pos + 2 + mlen > len) return false;
        f(packet + pos + 2, mlen);
        pos += 2 + std::size_t{mlen};
    }
    return true;
}

// Decides what to do with each packet given the next expected sequence.
//
//   seq == expected          : in order, process everything
//   seq >  expected          : GAP - messages [expected, seq) were lost
//   seq + count <= expected  : duplicate / stale, drop
//   seq <  expected < end    : overlap, skip the first (expected - seq) msgs
//
// The first packet seen sets the starting sequence, so a late joiner works.
class SequenceTracker {
public:
    struct Decision {
        bool          process  = false;  // process messages in this packet?
        std::uint16_t skip     = 0;      // leading messages already seen
        std::uint64_t gapStart = 0;      // first missing sequence number
        std::uint64_t gapLen   = 0;      // number of missing messages (0 = no gap)
    };

    Decision onPacket(std::uint64_t seq, std::uint16_t count) {
        Decision d;
        if (!started_) {
            started_  = true;
            expected_ = seq;
        }

        // Heartbeats and end-of-session carry the NEXT expected sequence,
        // so they can reveal a gap even when no data packet arrives.
        if (count == kHeartbeat || count == kEndOfSession) {
            if (seq > expected_) recordGap(d, seq);
            return d;
        }

        const std::uint64_t end = seq + count;
        if (end <= expected_) {
            ++duplicates_;
            return d;
        }
        if (seq > expected_) {
            recordGap(d, seq);
        } else if (seq < expected_) {
            d.skip = static_cast<std::uint16_t>(expected_ - seq);
        }
        expected_  = end;
        d.process  = true;
        return d;
    }

    std::uint64_t expected() const { return expected_; }
    std::uint64_t gapEvents() const { return gapEvents_; }
    std::uint64_t missedMessages() const { return missed_; }
    std::uint64_t duplicates() const { return duplicates_; }

private:
    void recordGap(Decision& d, std::uint64_t seq) {
        d.gapStart = expected_;
        d.gapLen   = seq - expected_;
        ++gapEvents_;
        missed_   += d.gapLen;
        expected_  = seq;
    }

    bool          started_    = false;
    std::uint64_t expected_   = 0;
    std::uint64_t gapEvents_  = 0;
    std::uint64_t missed_     = 0;
    std::uint64_t duplicates_ = 0;
};

}  // namespace mold
}  // namespace feed
