// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// Timer ticks to time units with 32-bit divides: a software 64-bit divide costs 2,000 cycles on the E902.
#pragma once
#include <cstdint>

namespace hal::ticks {

struct QuotRem {
    uint64_t q;
    uint32_t r;
};

// Exact v / D and v % D, three 32-bit divides.
// @impl [SPEC-E906-IRQ-03] targets/allwinner_e906/SPECIFICATION.md
template <uint32_t D>
constexpr QuotRem divide(uint64_t v) noexcept {
    static_assert(D != 0U && D <= 0xFFFFU, "a remainder must fit 16 bits");
    const auto hi = static_cast<uint32_t>(v >> 32);
    const auto lo = static_cast<uint32_t>(v);
    const uint32_t q2 = hi / D;
    const uint32_t mid = ((hi - q2 * D) << 16) | (lo >> 16);
    const uint32_t q1 = mid / D;
    const uint32_t low = ((mid - q1 * D) << 16) | (lo & 0xFFFFU);
    const uint32_t q0 = low / D;
    // q1 and q0 are below 65,536: each remainder is below D.
    return {(static_cast<uint64_t>(q2) << 32) | ((q1 << 16) | q0), low - q0 * D};
}

// @impl [SPEC-E906-IRQ-03] targets/allwinner_e906/SPECIFICATION.md
template <uint32_t PerUs>
constexpr uint64_t to_ns(uint64_t t) noexcept {
    const QuotRem x = divide<PerUs>(t);   // whole microseconds, then the rest: no overflow in between
    return x.q * 1000U + x.r * 1000U / PerUs;
}

} // namespace hal::ticks
