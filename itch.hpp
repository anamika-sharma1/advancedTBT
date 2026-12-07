#pragma once

// NASDAQ TotalView-ITCH 5.0 decoder.
//
// Every message starts with an 11-byte header:
//   offset 0  : message type        (1 byte, ASCII)
//   offset 1  : stock locate        (2 bytes) - dense per-day symbol index
//   offset 3  : tracking number     (2 bytes)
//   offset 5  : timestamp           (6 bytes) - ns since midnight
// All integers are big-endian. Prices are uint32 with 4 implied decimals
// (1234500 = $123.4500). Stock symbols are 8 bytes, space padded.
//
// The decoder reads fields at fixed offsets straight from the receive
// buffer into small native structs on the stack: no allocation, no copy
// of the whole message, no packed-struct casts (which are UB and can
// fault on unaligned access on some CPUs).
//
// Dispatch is compile-time: parseMessage<Handler> calls handler methods
// directly, so the compiler can inline the whole decode + book update.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "feed/endian.hpp"

namespace feed::itch {

constexpr std::size_t kHeaderSize = 11;

struct Header {
    std::uint16_t locate;
    std::uint16_t tracking;
    std::uint64_t timestamp;
};

struct SystemEvent {          // 'S'
    Header hdr;
    char   eventCode;         // O=start msgs, S=start system, Q=start market,
};                            // M=end market, E=end system, C=end msgs

struct StockDirectory {       // 'R'
    Header        hdr;
    char          stock[8];
    char          marketCategory;
    std::uint32_t roundLotSize;
};

struct AddOrder {             // 'A' (anonymous) and 'F' (with MPID attribution)
    Header        hdr;
    std::uint64_t ref;
    char          side;       // 'B' or 'S'
    std::uint32_t shares;
    char          stock[8];
    std::uint32_t price;
    bool          hasMpid;
    char          mpid[4];
};

struct OrderExecuted {        // 'E'
    Header        hdr;
    std::uint64_t ref;
    std::uint32_t shares;
    std::uint64_t matchNumber;
};

struct OrderExecutedWithPrice {  // 'C'
    Header        hdr;
    std::uint64_t ref;
    std::uint32_t shares;
    std::uint64_t matchNumber;
    char          printable;
    std::uint32_t price;
};

struct OrderCancel {          // 'X' partial cancel
    Header        hdr;
    std::uint64_t ref;
    std::uint32_t shares;     // shares removed
};

struct OrderDelete {          // 'D' full delete
    Header        hdr;
    std::uint64_t ref;
};

struct OrderReplace {         // 'U' cancel-replace: new ref, same side/symbol
    Header        hdr;
    std::uint64_t origRef;
    std::uint64_t newRef;
    std::uint32_t shares;
    std::uint32_t price;
};

struct Trade {                // 'P' execution against a hidden (non-displayed) order
    Header        hdr;
    std::uint64_t ref;        // always 0 in practice
    char          side;
    std::uint32_t shares;
    char          stock[8];
    std::uint32_t price;
    std::uint64_t matchNumber;
};

// Fixed length of every ITCH 5.0 message type, including the type byte.
// Returns 0 for a type this decoder does not know.
constexpr std::size_t messageLength(std::uint8_t type) {
    switch (type) {
        case 'S': return 12;
        case 'R': return 39;
        case 'H': return 25;
        case 'Y': return 20;
        case 'L': return 26;
        case 'V': return 35;
        case 'W': return 12;
        case 'K': return 28;
        case 'J': return 35;
        case 'h': return 21;
        case 'A': return 36;
        case 'F': return 40;
        case 'E': return 31;
        case 'C': return 36;
        case 'X': return 23;
        case 'D': return 19;
        case 'U': return 35;
        case 'P': return 44;
        case 'Q': return 40;
        case 'B': return 19;
        case 'I': return 50;
        case 'N': return 20;
        default:  return 0;
    }
}

// Inherit from this and hide the methods you care about. Calls are
// resolved at compile time (no virtual functions involved).
struct HandlerBase {
    void onSystemEvent(const SystemEvent&) {}
    void onStockDirectory(const StockDirectory&) {}
    void onAddOrder(const AddOrder&) {}
    void onOrderExecuted(const OrderExecuted&) {}
    void onOrderExecutedWithPrice(const OrderExecutedWithPrice&) {}
    void onOrderCancel(const OrderCancel&) {}
    void onOrderDelete(const OrderDelete&) {}
    void onOrderReplace(const OrderReplace&) {}
    void onTrade(const Trade&) {}
};

enum class ParseResult : std::uint8_t {
    Handled,    // decoded and passed to the handler
    Skipped,    // valid ITCH type we deliberately ignore (e.g. NOII 'I')
    Unknown,    // type byte not in the ITCH 5.0 spec
    Malformed   // shorter than the spec length for its type
};

inline Header readHeader(const std::uint8_t* p) {
    return Header{loadBE16(p + 1), loadBE16(p + 3), loadBE48(p + 5)};
}

template <typename Handler>
inline ParseResult parseMessage(const std::uint8_t* p, std::size_t len, Handler& h) {
    if (len == 0) return ParseResult::Malformed;
    const std::uint8_t type = p[0];
    const std::size_t need = messageLength(type);
    if (need == 0) return ParseResult::Unknown;
    if (len < need) return ParseResult::Malformed;

    switch (type) {
        case 'A':
        case 'F': {
            AddOrder m;
            m.hdr     = readHeader(p);
            m.ref     = loadBE64(p + 11);
            m.side    = static_cast<char>(p[19]);
            m.shares  = loadBE32(p + 20);
            std::memcpy(m.stock, p + 24, 8);
            m.price   = loadBE32(p + 32);
            m.hasMpid = (type == 'F');
            if (m.hasMpid) std::memcpy(m.mpid, p + 36, 4);
            h.onAddOrder(m);
            return ParseResult::Handled;
        }
        case 'D': {
            OrderDelete m;
            m.hdr = readHeader(p);
            m.ref = loadBE64(p + 11);
            h.onOrderDelete(m);
            return ParseResult::Handled;
        }
        case 'U': {
            OrderReplace m;
            m.hdr     = readHeader(p);
            m.origRef = loadBE64(p + 11);
            m.newRef  = loadBE64(p + 19);
            m.shares  = loadBE32(p + 27);
            m.price   = loadBE32(p + 31);
            h.onOrderReplace(m);
            return ParseResult::Handled;
        }
        case 'E': {
            OrderExecuted m;
            m.hdr         = readHeader(p);
            m.ref         = loadBE64(p + 11);
            m.shares      = loadBE32(p + 19);
            m.matchNumber = loadBE64(p + 23);
            h.onOrderExecuted(m);
            return ParseResult::Handled;
        }
        case 'X': {
            OrderCancel m;
            m.hdr    = readHeader(p);
            m.ref    = loadBE64(p + 11);
            m.shares = loadBE32(p + 19);
            h.onOrderCancel(m);
            return ParseResult::Handled;
        }
        case 'C': {
            OrderExecutedWithPrice m;
            m.hdr         = readHeader(p);
            m.ref         = loadBE64(p + 11);
            m.shares      = loadBE32(p + 19);
            m.matchNumber = loadBE64(p + 23);
            m.printable   = static_cast<char>(p[31]);
            m.price       = loadBE32(p + 32);
            h.onOrderExecutedWithPrice(m);
            return ParseResult::Handled;
        }
        case 'P': {
            Trade m;
            m.hdr         = readHeader(p);
            m.ref         = loadBE64(p + 11);
            m.side        = static_cast<char>(p[19]);
            m.shares      = loadBE32(p + 20);
            std::memcpy(m.stock, p + 24, 8);
            m.price       = loadBE32(p + 32);
            m.matchNumber = loadBE64(p + 36);
            h.onTrade(m);
            return ParseResult::Handled;
        }
        case 'S': {
            SystemEvent m;
            m.hdr       = readHeader(p);
            m.eventCode = static_cast<char>(p[11]);
            h.onSystemEvent(m);
            return ParseResult::Handled;
        }
        case 'R': {
            StockDirectory m;
            m.hdr = readHeader(p);
            std::memcpy(m.stock, p + 11, 8);
            m.marketCategory = static_cast<char>(p[19]);
            m.roundLotSize   = loadBE32(p + 21);
            h.onStockDirectory(m);
            return ParseResult::Handled;
        }
        default:
            return ParseResult::Skipped;
    }
}

}  // namespace feed::itch
