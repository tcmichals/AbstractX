// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-IMULAT-02] apps/imu_latency_app/SPECIFICATION.md
// One writer (E902), one reader (Linux), 4 KB of SRAM A2. Aligned 32-bit accesses only.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace imulat {

constexpr uint32_t kSlots = 64;
constexpr size_t   kDataWords = 14;

struct Slot {
    volatile uint32_t data[kDataWords];
    volatile uint32_t check;   // xor of data and seq
    volatile uint32_t seq;     // sample number from 1, written last; 0 = empty or being written
};
static_assert(sizeof(Slot) * kSlots == 4096);

inline void fence() noexcept { std::atomic_thread_fence(std::memory_order_seq_cst); }

// @impl [SPEC-IMULAT-02] apps/imu_latency_app/SPECIFICATION.md
inline void ring_put(Slot* ring, uint32_t seq, const uint32_t (&w)[kDataWords]) noexcept {
    Slot& s = ring[seq % kSlots];
    s.seq = 0;
    fence();
    uint32_t x = seq;
    for (size_t i = 0; i < kDataWords; ++i) {
        s.data[i] = w[i];
        x ^= w[i];
    }
    s.check = x;
    fence();
    s.seq = seq;
}

enum class RingRead : uint8_t { Ok, Empty, Overrun, Torn };

// @impl [SPEC-IMULAT-02] apps/imu_latency_app/SPECIFICATION.md
inline RingRead ring_get(const Slot* ring, uint32_t seq, uint32_t (&w)[kDataWords]) noexcept {
    const Slot& s = ring[seq % kSlots];
    const uint32_t before = s.seq;
    if (before != seq) return before != 0U && static_cast<int32_t>(before - seq) > 0 ? RingRead::Overrun : RingRead::Empty;
    fence();
    uint32_t x = seq;
    for (size_t i = 0; i < kDataWords; ++i) {
        w[i] = s.data[i];
        x ^= w[i];
    }
    const uint32_t check = s.check;
    fence();
    if (s.seq != seq) return RingRead::Overrun;
    return check == x ? RingRead::Ok : RingRead::Torn;
}

} // namespace imulat
