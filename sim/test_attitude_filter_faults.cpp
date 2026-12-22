/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Test: gps_imu_app attitude filter with a failed compass and bursts of samples [SPEC-APP-04]
 * Checks: a compass that stops does not keep turning the yaw; it is used again when it returns;
 * the time step comes from the sample timestamps (a burst drained in one pass keeps 125 us steps);
 * fallbacks for a missing or backward timestamp; the AHRS TLP carries a positive yaw and four motors.
 */
// @verifies [SPEC-APP-04] apps/gps_imu_app/SPECIFICATION.md
#undef NDEBUG
#include "abstractx/abstractx.hpp"
#include "gps_imu_tasks.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace abstractx;
using abstractx::fusion::AttitudeFilter;

namespace {
ImuSample level() {
    ImuSample s{};
    s.accel_g[2] = 1.0f;
    s.valid = true;
    return s;
}
void run(AttitudeFilter& f, float seconds) {
    const int n = static_cast<int>(seconds / 0.001f);
    for (int i = 0; i < n; ++i) f.update_imu(level(), 0.001f);
}
bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }
} // namespace

int main() {
    // 1. Compass says the nose points 90 degrees away from the estimate, then goes silent.
    {
        AttitudeFilter f;
        MagSample m{};
        m.mag_mgauss[0] = 0.0f;
        m.mag_mgauss[1] = 300.0f;
        m.mag_mgauss[2] = 400.0f;
        m.valid = true;
        f.update_mag(m);
        run(f, 1.0f);                       // the correction is applied for 0.5 s, then dropped
        assert(f.state().mag_timeouts == 1);
        const float yaw_1s = f.state().yaw_deg;
        run(f, 4.0f);
        float turned = std::fabs(f.state().yaw_deg - yaw_1s);
        if (turned > 180.0f) turned = 360.0f - turned;
        std::printf("yaw turned %.3f deg in 4 s without a compass\n", static_cast<double>(turned));
        assert(turned < 2.0f);              // only the small learned bias is left; it was > 100 deg before

        // 2. The compass returns: it is used again (the yaw moves towards it).
        const float before = f.state().yaw_deg;
        for (int i = 0; i < 100; ++i) {     // 50 Hz for 2 s
            f.update_mag(m);
            run(f, 0.02f);
        }
        assert(f.state().mag_timeouts == 1);
        assert(std::fabs(f.state().yaw_deg - before) > 5.0f);
    }

    // 3. Time step from the sample timestamps.
    {
        uint64_t last_s = 0, last_n = 1000;
        assert(near(imu_sample_dt(0, 2000, last_s, last_n), 0.001f, 1e-7f));        // no timestamp: processing time
        assert(near(imu_sample_dt(10'000, 2100, last_s, last_n), 0.0001f, 1e-7f));  // first timestamp: processing time
        // a burst of four samples taken 125 us apart, all processed within 3 us
        assert(near(imu_sample_dt(10'125, 2101, last_s, last_n), 0.000125f, 1e-8f));
        assert(near(imu_sample_dt(10'250, 2102, last_s, last_n), 0.000125f, 1e-8f));
        assert(near(imu_sample_dt(10'375, 2103, last_s, last_n), 0.000125f, 1e-8f));
        // timestamp goes back (sensor restart) and processing time did not move: 1 ms, never 0 or negative
        assert(near(imu_sample_dt(500, 2103, last_s, last_n), 0.001f, 1e-7f));
        // a 2 s gap in the samples: not integrated as one step
        assert(near(imu_sample_dt(2'000'500, 2'002'103, last_s, last_n), 0.001f, 1e-7f));
    }

    // 4. AHRS telemetry: a negative yaw is sent as 0..360, and motors 3 and 4 are in the packet.
    {
        fusion::FlightAttitude a{};
        a.yaw_deg = -90.0f;
        a.motors.m1 = 101; a.motors.m2 = 102; a.motors.m3 = 103; a.motors.m4 = 104;
        const Tlp64 t = AttitudeFilter::to_tlp(a);
        uint16_t yaw = 0, m3 = 0, m4 = 0;
        std::memcpy(&yaw, &t.wire.payload[4], 2);
        std::memcpy(&m3, &t.wire.payload[16], 2);
        std::memcpy(&m4, &t.wire.payload[18], 2);
        assert(yaw == 27000 && m3 == 103 && m4 == 104);
        a.yaw_deg = std::nanf("");
        const Tlp64 n = AttitudeFilter::to_tlp(a);
        std::memcpy(&yaw, &n.wire.payload[4], 2);
        assert(yaw == 0);
    }
    std::printf("test_attitude_filter_faults: PASS\n");
    return 0;
}
