/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Test: gps_imu_app sensor ring routing [SPEC-APP-12]
 * Checks: an automatic read (DmaStream, tag 1, 14 bytes) becomes one IMU sample and one telemetry
 * TLP; a completion with tag 1 is not a sample and reaches the host unchanged; a completion with
 * another tag reaches the host; a stream with another tag or too few bytes is not a sample.
 */
// @verifies [SPEC-APP-12] apps/gps_imu_app/SPECIFICATION.md
#undef NDEBUG
#include "abstractx/abstractx.hpp"
#include "gps_imu_tasks.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace abstractx;

namespace {
size_t imu_count() {
    size_t n = 0;
    ImuSample s;
    while (g_imu_channel.try_pop(s)) ++n;
    return n;
}
} // namespace

int main() {
    uint32_t seq = 0;
    uint8_t raw[14] = {0, 0, 0x08, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};   // accel x = 1 g

    // 1. Automatic read: a sample, and a telemetry TLP for it.
    Tlp64 autoread = Tlp64::make_stream_tx(Channel::Telemetry, 7, raw, 1);
    assert(route_sensor_tlp(autoread, seq));
    assert(seq == 1 && imu_count() == 1);
    Tlp64 out{};
    assert(g_telemetry_ring.pop(out) && !g_telemetry_ring.pop(out));

    // 2. Completion with data that carries tag 1 (answer to a host SPI read): not a sample.
    Tlp64 cpl{};
    cpl.wire.type = ASP_TLP_TYPE_CPL_D;
    cpl.wire.tag = 1;
    cpl.wire.length_dw = 4;
    std::memset(cpl.wire.payload, 0x7F, 16);
    assert(!route_sensor_tlp(cpl, seq));
    assert(seq == 1 && imu_count() == 0);
    assert(g_telemetry_ring.pop(out));
    assert(std::memcmp(&out.wire, &cpl.wire, sizeof(cpl.wire)) == 0);

    // 3. Completion with another tag: reaches the host.
    cpl.wire.type = ASP_TLP_TYPE_CPL;
    cpl.wire.tag = 9;
    assert(!route_sensor_tlp(cpl, seq));
    assert(imu_count() == 0 && g_telemetry_ring.pop(out) && out.wire.tag == 9);

    // 4. A stream with another tag, and a short one with tag 1: not samples.
    Tlp64 other = Tlp64::make_stream_tx(Channel::Telemetry, 1, raw, 3);
    assert(!route_sensor_tlp(other, seq));
    Tlp64 shortread = Tlp64::make_stream_tx(Channel::Telemetry, 1, std::span<const uint8_t>(raw, 6), 1);
    assert(!route_sensor_tlp(shortread, seq));
    assert(seq == 1 && imu_count() == 0);

    std::printf("test_gps_imu_ingress: PASS\n");
    return 0;
}
