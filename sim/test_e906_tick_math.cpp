// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @verifies [SPEC-E906-IRQ-03] targets/allwinner_e906/SPECIFICATION.md
#include "hal/tick_math.hpp"
#include <cstdio>

namespace {
template <uint32_t D>
bool same(uint64_t v) {
    const auto x = hal::ticks::divide<D>(v);
    if (x.q == v / D && x.r == v % D) return true;
    std::printf("divide<%u>(%llu)\n", D, static_cast<unsigned long long>(v));
    return false;
}
template <uint32_t PerUs>
bool same_ns(uint64_t v) {
    const auto want = static_cast<uint64_t>(static_cast<unsigned __int128>(v) * 1000U / PerUs);
    if (hal::ticks::to_ns<PerUs>(v) == want) return true;
    std::printf("to_ns<%u>(%llu)\n", PerUs, static_cast<unsigned long long>(v));
    return false;
}
bool check(uint64_t v) {
    // E906 24 MHz, E902 26 MHz: per us and per ms; and the largest divisor allowed
    return same<24>(v) && same<26>(v) && same<24'000>(v) && same<26'000>(v) && same<0xFFFF>(v) && same<1>(v) &&
           same_ns<24>(v >> 11) && same_ns<26>(v >> 11);   // ns fit 64 bits
}
} // namespace

int main() {
    bool ok = true;
    for (unsigned s = 0; s < 64; ++s) {   // around every power of two
        for (int d = -30; d <= 30; ++d) ok = check((uint64_t{1} << s) + static_cast<uint64_t>(static_cast<int64_t>(d))) && ok;
    }
    uint64_t x = 0x9E3779B97F4A7C15ULL;   // fixed seed
    for (int i = 0; i < 2'000'000 && ok; ++i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        ok = check(x) && check(x >> (static_cast<unsigned>(i) % 48U));
    }
    std::printf(ok ? "tick math: PASS\n" : "tick math: FAIL\n");
    return ok ? 0 : 1;
}
