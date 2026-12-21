#pragma once
#include <cstdint>
#include <cstring>

namespace ntp {
inline uint32_t word(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
// Resolve the 2036 rollover without trusting a possibly incorrect local clock.
inline uint64_t parse(const uint8_t* p, size_t len, const uint8_t* nonce) {
    if (len < 48 || (p[0] >> 6) == 3 || (p[0] & 7) != 4 ||
        ((p[0] >> 3) & 7) < 3 || ((p[0] >> 3) & 7) > 4 ||
        !p[1] || p[1] > 15 || std::memcmp(p + 24, nonce, 8)) return 0;
    uint64_t t = word(p + 40);
    if (!t) return 0;
    if (t < 2208988800ULL) t += 1ULL << 32;
    t -= 2208988800ULL;
    return t >= 1735689600ULL && t < 4102444800ULL ? t : 0;
}
inline bool agree(uint64_t a, uint64_t b) {
    return a && b && (a > b ? a - b : b - a) <= 3;
}
}
