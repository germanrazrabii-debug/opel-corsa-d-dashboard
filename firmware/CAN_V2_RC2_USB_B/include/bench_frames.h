#pragma once
#include <array>
#include <cstdint>

namespace Bench {
constexpr unsigned kCount = 64;
struct Frame {
    std::uint32_t id = 0;
    std::uint8_t dlc = 0;
    bool extended = false;
    bool rtr = false;
    std::array<std::uint8_t, 8> data{};
};
inline Frame pattern(unsigned index) {
    Frame f;
    f.extended = (index & 1U) != 0;
    f.rtr = index % 8U >= 6U;
    f.id = f.extended ? 0x1ABC000U + index : 0x5A0U + index;
    f.dlc = static_cast<std::uint8_t>((index / 2U) % 9U);
    for (unsigned b = 0; b < 8; ++b)
        f.data[b] = static_cast<std::uint8_t>(index * 37U + b * 19U + 0x55U);
    return f;
}
inline bool valid(const Frame& f) {
    return f.dlc <= 8 && f.id <= (f.extended ? 0x1FFFFFFFU : 0x7FFU);
}
inline bool matches(const Frame& expected, const Frame& actual) {
    if (!valid(actual) || expected.id != actual.id || expected.dlc != actual.dlc ||
        expected.extended != actual.extended || expected.rtr != actual.rtr) return false;
    if (!expected.rtr)
        for (unsigned b = 0; b < expected.dlc; ++b)
            if (expected.data[b] != actual.data[b]) return false;
    return true;
}
}


