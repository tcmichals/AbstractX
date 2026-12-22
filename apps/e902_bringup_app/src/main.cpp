// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-E902-APP-01] apps/e902_bringup_app/SPECIFICATION.md
#include "abstractx/abstractx.hpp"
#include "abstractx/hal/platform.hpp"
#include "abstractx/hal/i2c.hpp"
#include "hal/clic.hpp"
#include "hal/io_processor.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"

namespace ax = abstractx;
using ax::hal::SpiDevice;
using ax::hal::SpiLanes;

namespace {

constexpr SpiDevice kImu{.max_hz = 10'000'000};
constexpr SpiDevice kFpga{.max_hz = 10'000'000};
constexpr uint16_t kCompass[] = {0x1E, 0x0D};   // HMC5883L, QMC5883L
uint32_t g_gps_bytes = 0;

uint32_t mcycle() {
    uint32_t v = 0;
    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
}

ax::coro::Task<void> gps() {
    auto& uart = ax::hal::get_uart_driver();
    uart.init(9600);
    for (;;) {
        const auto v = co_await uart.read_async(1);
        g_gps_bytes += static_cast<uint32_t>(v.size());
        (void)uart.release_rx(v.size());
    }
}

ax::coro::Task<void> report() {
    auto& timer = ax::hal::get_timer_driver();
    auto& imu = *ax::hal::get_spi_port(0);
    auto& fpga = *ax::hal::get_spi_port(2);
    auto& i2c = *ax::hal::get_i2c_port(1);
    (void)i2c.init({});
    const bool armed = hal::gpio_irq::arm(hal::kImuDrdyPin, true, nullptr, nullptr);
    uint32_t cycles = mcycle();
    for (uint32_t s = 0;; ++s) {
        if (s > 0) hal::Trace::init();   // trace0 is 1 KB and wraps: start each report at the top
        hal::Trace::printf("E902 bring-up, data-ready armed=%u\n", armed ? 1U : 0U);
        uint8_t id = 0;
        const auto i = co_await imu.read_reg_async(kImu, 0x75, id);
        const uint8_t cmd[1] = {0x00};
        uint8_t rx[4] = {};
        const auto f = co_await fpga.write_then_read_async(kFpga, cmd, rx, SpiLanes::Dual);
        hal::Trace::printf("%u s ", s);
        if (i.status == ax::hal::SpiStatus::Ok) hal::Trace::printf("imu=%02x ", id);
        else hal::Trace::printf("imu error %u ", static_cast<uint32_t>(i.status));
        if (f.status == ax::hal::SpiStatus::Ok) hal::Trace::printf("fpga=%02x%02x%02x%02x ", rx[0], rx[1], rx[2], rx[3]);
        else hal::Trace::printf("fpga error %u ", static_cast<uint32_t>(f.status));
        auto c = ax::hal::I2cStatus::NackAddress;
        uint16_t at = 0;
        for (const uint16_t a : kCompass) {
            at = a;
            c = (co_await i2c.probe_async(ax::hal::I2cDevice{a, 0})).status;
            if (c != ax::hal::I2cStatus::NackAddress) break;
        }
        if (c == ax::hal::I2cStatus::Ok) hal::Trace::printf("compass=%02x ", at);
        else hal::Trace::printf("compass error %u ", static_cast<uint32_t>(c));
        const uint32_t now = mcycle();
        hal::Trace::printf("gps=%u drdy=%u kcycles=%u\n", g_gps_bytes, hal::gpio_irq::edges(hal::kImuDrdyPin), (now - cycles) / 1000U);
        cycles = now;
        hal::Trace::printf("irq timer=%u drdy=%u imu=%u mbox=%u uart=%u i2c=%u fpga=%u spurious=%u\n", hal::irq::count(7),
                           hal::irq::count(28), hal::irq::count(38), hal::irq::count(39), hal::irq::count(54), hal::irq::count(56),
                           hal::irq::count(57), hal::irq::spurious());
        // [SPEC-E902-HAL-04]: 1 = the GPS is received by DMA, 0 = by interrupt (no clocks, or the test copy failed)
        hal::Trace::printf("gps dma=%u irq dma-ns=%u dma-s=%u\n", ax::hal::get_uart_driver().capabilities().rx_dma ? 1U : 0U,
                           hal::irq::count(50), hal::irq::count(51));
        co_await timer.sleep_ms_async(1000);
    }
}



} // namespace

int main() {
    ax::init();
    (void)ax::spawn(gps());
    ax::run(report());
}
