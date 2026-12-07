#pragma once

// Network protocols (ITCH, MoldUDP64) are big-endian; x86 and ARM are
// little-endian. These helpers read/write unaligned big-endian integers.
//
// memcpy + bswap is the correct way to do this in C++: casting a char*
// to uint32_t* is undefined behaviour (strict aliasing, alignment).
// Compilers turn this pattern into a single `mov` + `bswap` (or `movbe`).

#include <cstdint>
#include <cstring>

namespace feed {

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
              "These helpers assume a little-endian host (x86-64 / ARM64).");

inline std::uint16_t loadBE16(const std::uint8_t* p) {
    std::uint16_t v;
    std::memcpy(&v, p, sizeof v);
    return __builtin_bswap16(v);
}

inline std::uint32_t loadBE32(const std::uint8_t* p) {
    std::uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return __builtin_bswap32(v);
}

inline std::uint64_t loadBE64(const std::uint8_t* p) {
    std::uint64_t v;
    std::memcpy(&v, p, sizeof v);
    return __builtin_bswap64(v);
}

// ITCH timestamps are 6 bytes: nanoseconds since midnight.
inline std::uint64_t loadBE48(const std::uint8_t* p) {
    return (static_cast<std::uint64_t>(loadBE16(p)) << 32) | loadBE32(p + 2);
}

inline void storeBE16(std::uint8_t* p, std::uint16_t v) {
    v = __builtin_bswap16(v);
    std::memcpy(p, &v, sizeof v);
}

inline void storeBE32(std::uint8_t* p, std::uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(p, &v, sizeof v);
}

inline void storeBE64(std::uint8_t* p, std::uint64_t v) {
    v = __builtin_bswap64(v);
    std::memcpy(p, &v, sizeof v);
}

inline void storeBE48(std::uint8_t* p, std::uint64_t v) {
    storeBE16(p, static_cast<std::uint16_t>(v >> 32));
    storeBE32(p + 2, static_cast<std::uint32_t>(v));
}

}  // namespace feed
