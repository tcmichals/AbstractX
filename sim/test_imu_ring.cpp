// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @verifies [SPEC-IMULAT-02] apps/imu_latency_app/SPECIFICATION.md
#include "ring.hpp"
#include <cstdio>

using namespace imulat;

#define CHECK(c) do { if (!(c)) { std::printf("line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main() {
    static Slot ring[kSlots]{};
    uint32_t in[kDataWords]{}, out[kDataWords]{};
    CHECK(ring_get(ring, 1, out) == RingRead::Empty);
    for (uint32_t n = 1; n <= 5000; ++n) {   // in step, many times round
        for (uint32_t i = 0; i < kDataWords; ++i) in[i] = n * 31U + i;
        ring_put(ring, n, in);
        CHECK(ring_get(ring, n, out) == RingRead::Ok);
        for (uint32_t i = 0; i < kDataWords; ++i) CHECK(out[i] == in[i]);
        CHECK(ring_get(ring, n + 1, out) == RingRead::Empty);   // the old sample of that slot is not new
    }
    CHECK(ring_get(ring, 5000 - kSlots, out) == RingRead::Overrun);       // written over
    CHECK(ring_get(ring, 5001 - kSlots, out) == RingRead::Ok);            // the oldest one left
    ring[5000 % kSlots].data[3] = ring[5000 % kSlots].data[3] ^ 1U;       // a word of another sample
    CHECK(ring_get(ring, 5000, out) == RingRead::Torn);
    ring[5000 % kSlots].seq = 0;                                          // being written
    CHECK(ring_get(ring, 5000, out) == RingRead::Empty);
    ring_put(ring, 0xFFFFFFFFU, in);                                      // the count wraps
    CHECK(ring_get(ring, 0xFFFFFFFFU, out) == RingRead::Ok);
    ring_put(ring, 0xFFFFFFFFU + 64U, in);
    CHECK(ring_get(ring, 0xFFFFFFFFU, out) == RingRead::Overrun);
    std::printf("IMU ring: PASS\n");
    return 0;
}
