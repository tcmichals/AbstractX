// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-IMULAT-01] apps/imu_latency_app/SPECIFICATION.md
#pragma once
#include <cstddef>
#include <cstdint>
#include "abstractx/hal/io_processor.hpp"
#include "applib/drivers/imu/icm42688p.hpp"

namespace imulat {
constexpr uint32_t kTicksPerUs = 24;     // system counter
constexpr size_t   kEdgeAt = 16;         // payload offsets, after the 14 sensor bytes
constexpr size_t   kReadAt = 24;

inline abstractx::hal::AutoChannelConfig channel(uint32_t pin, uint8_t bus) noexcept {
    abstractx::hal::AutoChannelConfig c{};
    c.auto_mode = true;
    c.trigger_mode = abstractx::hal::TriggerMode::GpioEdge;
    c.trigger_pin = pin;
    c.trigger_rising = true;
    c.bus_type = abstractx::hal::BusType::Spi;
    c.bus_index = bus;
    c.bus_speed_hz = 10'000'000;
    c.tx_cmd[0] = applib::drivers::imu::IcmRegs::TEMP_DATA1 | 0x80;
    c.tx_len = 1;
    c.rx_len = 14;
    c.tlp_channel = static_cast<uint8_t>(abstractx::Channel::Telemetry);
    c.tlp_tag = applib::drivers::imu::TLP_TAG_IMU;
    return c;
}
} // namespace imulat
