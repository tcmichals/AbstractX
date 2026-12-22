/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Test: IMU supervision and counted telemetry loss [SPEC-APP-13]
 * Checks: samples arriving = no fault; a stop is a fault after 200 ms and asks for one set-up;
 * retries come once a second; the fault clears when samples return and a second stop counts again;
 * an IMU that never delivers is a fault too; a full telemetry ring counts every lost packet.
 */
// @verifies [SPEC-APP-13] apps/gps_imu_app/SPECIFICATION.md
#undef NDEBUG
#include "abstractx/abstractx.hpp"
#include "gps_imu_tasks.hpp"
#include <cassert>
#include <cstdio>

using namespace abstractx;

int main() {
    {
        ImuHealth h;
        uint64_t t = 1'000'000;
        uint32_t n = 0;
        for (int i = 0; i < 100; ++i, t += 50'000) assert(!h.check(++n, t));
        assert(!h.fault() && h.faults() == 0);

        const uint64_t last = t - 50'000;
        assert(!h.check(n, last + 199'999) && !h.fault());
        assert(h.check(n, last + 200'000));           // fault: set up again now
        assert(h.fault() && h.faults() == 1);
        int tries = 0;
        for (uint64_t d = 250'000; d <= 3'200'000; d += 50'000) tries += h.check(n, last + d) ? 1 : 0;
        assert(tries == 3);                           // once a second, not on every check
        assert(h.faults() == 1);

        assert(!h.check(n + 1, last + 3'300'000));    // samples are back
        assert(!h.fault());
        assert(h.check(n + 1, last + 3'600'000) && h.faults() == 2);
    }
    {
        ImuHealth dead;                               // never delivered a sample
        assert(!dead.check(0, 5'000));
        assert(dead.check(0, 205'000) && dead.fault());
    }
    {
        Tlp64 tlp{};
        uint32_t sent = 0;
        while (g_telemetry_dropped == 0) { telemetry_push(tlp); ++sent; assert(sent < 100'000); }
        const uint32_t held = sent - 1;
        telemetry_push(tlp);
        telemetry_push(tlp);
        assert(g_telemetry_dropped == 3);
        uint32_t got = 0;
        while (g_telemetry_ring.pop(tlp)) ++got;
        assert(got == held);
    }
    std::printf("test_imu_supervision: PASS\n");
    return 0;
}
