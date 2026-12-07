#pragma once

// ITCH 5.0 encoders. Used by the synthetic data generator and the tests;
// a feed handler never needs these in production. Each function writes one
// message to `p` (caller provides at least 64 bytes) and returns its length.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "feed/endian.hpp"

namespace feed::itch {

// Copy a C string into an 8-byte space-padded ITCH symbol field.
inline void padSymbol(char out[8], const char* s) {
    std::memset(out, ' ', 8);
    for (int i = 0; i < 8 && s[i]; ++i) out[i] = s[i];
}

inline std::size_t writeHeader(std::uint8_t* p, char type, std::uint16_t locate,
                               std::uint16_t tracking, std::uint64_t ts) {
    p[0] = static_cast<std::uint8_t>(type);
    storeBE16(p + 1, locate);
    storeBE16(p + 3, tracking);
    storeBE48(p + 5, ts);
    return 11;
}

inline std::size_t encodeSystemEvent(std::uint8_t* p, std::uint64_t ts, char code) {
    writeHeader(p, 'S', 0, 0, ts);
    p[11] = static_cast<std::uint8_t>(code);
    return 12;
}

inline std::size_t encodeStockDirectory(std::uint8_t* p, std::uint16_t locate, std::uint64_t ts,
                                        const char stock[8], std::uint32_t roundLot = 100) {
    writeHeader(p, 'R', locate, 0, ts);
    std::memcpy(p + 11, stock, 8);
    p[19] = 'Q';                  // market category
    p[20] = 'N';                  // financial status
    storeBE32(p + 21, roundLot);
    p[25] = 'N';                  // round lots only
    p[26] = 'C';                  // issue classification
    p[27] = 'Z'; p[28] = ' ';     // issue sub-type
    p[29] = 'P';                  // authenticity
    p[30] = ' ';                  // short sale threshold
    p[31] = 'N';                  // IPO flag
    p[32] = '1';                  // LULD reference price tier
    p[33] = 'N';                  // ETP flag
    storeBE32(p + 34, 0);         // ETP leverage factor
    p[38] = 'N';                  // inverse indicator
    return 39;
}

inline std::size_t encodeAddOrder(std::uint8_t* p, std::uint16_t locate, std::uint64_t ts,
                                  std::uint64_t ref, char side, std::uint32_t shares,
                                  const char stock[8], std::uint32_t price,
                                  const char* mpid = nullptr) {
    writeHeader(p, mpid ? 'F' : 'A', locate, 0, ts);
    storeBE64(p + 11, ref);
    p[19] = static_cast<std::uint8_t>(side);
    storeBE32(p + 20, shares);
    std::memcpy(p + 24, stock, 8);
    storeBE32(p + 32, price);
    if (mpid) {
        std::memcpy(p + 36, mpid, 4);
        return 40;
    }
    return 36;
}

inline std::size_t encodeOrderExecuted(std::uint8_t* p, std::uint16_t locate, std::uint64_t ts,
                                       std::uint64_t ref, std::uint32_t shares,
                                       std::uint64_t match) {
    writeHeader(p, 'E', locate, 0, ts);
    storeBE64(p + 11, ref);
    storeBE32(p + 19, shares);
    storeBE64(p + 23, match);
    return 31;
}

inline std::size_t encodeOrderExecutedWithPrice(std::uint8_t* p, std::uint16_t locate,
                                                std::uint64_t ts, std::uint64_t ref,
                                                std::uint32_t shares, std::uint64_t match,
                                                char printable, std::uint32_t price) {
    writeHeader(p, 'C', locate, 0, ts);
    storeBE64(p + 11, ref);
    storeBE32(p + 19, shares);
    storeBE64(p + 23, match);
    p[31] = static_cast<std::uint8_t>(printable);
    storeBE32(p + 32, price);
    return 36;
}

inline std::size_t encodeOrderCancel(std::uint8_t* p, std::uint16_t locate, std::uint64_t ts,
                                     std::uint64_t ref, std::uint32_t shares) {
    writeHeader(p, 'X', locate, 0, ts);
    storeBE64(p + 11, ref);
    storeBE32(p + 19, shares);
    return 23;
}

inline std::size_t encodeOrderDelete(std::uint8_t* p, std::uint16_t locate, std::uint64_t ts,
                                     std::uint64_t ref) {
    writeHeader(p, 'D', locate, 0, ts);
    storeBE64(p + 11, ref);
    return 19;
}

inline std::size_t encodeOrderReplace(std::uint8_t* p, std::uint16_t locate, std::uint64_t ts,
                                      std::uint64_t origRef, std::uint64_t newRef,
                                      std::uint32_t shares, std::uint32_t price) {
    writeHeader(p, 'U', locate, 0, ts);
    storeBE64(p + 11, origRef);
    storeBE64(p + 19, newRef);
    storeBE32(p + 27, shares);
    storeBE32(p + 31, price);
    return 35;
}

inline std::size_t encodeTrade(std::uint8_t* p, std::uint16_t locate, std::uint64_t ts,
                               std::uint64_t ref, char side, std::uint32_t shares,
                               const char stock[8], std::uint32_t price, std::uint64_t match) {
    writeHeader(p, 'P', locate, 0, ts);
    storeBE64(p + 11, ref);
    p[19] = static_cast<std::uint8_t>(side);
    storeBE32(p + 20, shares);
    std::memcpy(p + 24, stock, 8);
    storeBE32(p + 32, price);
    storeBE64(p + 36, match);
    return 44;
}

// Append one message with the 2-byte big-endian length prefix used by
// NASDAQ's binary ITCH files (and inside MoldUDP64 packets).
inline void appendLengthPrefixed(std::vector<std::uint8_t>& out, const std::uint8_t* msg,
                                 std::size_t len) {
    const std::size_t pos = out.size();
    out.resize(pos + 2 + len);
    storeBE16(out.data() + pos, static_cast<std::uint16_t>(len));
    std::memcpy(out.data() + pos + 2, msg, len);
}

}  // namespace feed::itch
