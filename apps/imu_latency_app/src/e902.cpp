// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-IMULAT-01] apps/imu_latency_app/SPECIFICATION.md
#include <cstring>
#include "abstractx/abstractx.hpp"
#include "hal/io_processor.hpp"
#include "hal/mmio.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "memory_map.h"
#include "sample.hpp"

namespace ax = abstractx;

namespace {

constexpr uintptr_t kCounter = E902_SYSCNT_BASE;

ax::MpscTlpRing<> g_ring;                     // shared: SPI interrupt pushes, collector pops
std::coroutine_handle<> g_waiter{};           // shared: collector sets, SPI interrupt takes it, both masked
uint32_t g_samples = 0;

uint64_t counter() noexcept {
    for (;;) {
        const uint32_t h = hal::mmio::rd32(kCounter + 4U);
        const uint32_t l = hal::mmio::rd32(kCounter);
        if (hal::mmio::rd32(kCounter + 4U) == h) return (static_cast<uint64_t>(h) << 32) | l;
    }
}

void pushed() noexcept {   // interrupt context
    std::coroutine_handle<> h{};
    {
        ax::InterruptGuard guard;
        h = g_waiter;
        g_waiter = {};
    }
    if (h) (void)ax::post_from_isr(h);
}

struct NextSample {
    bool await_ready() const noexcept { return !g_ring.empty(); }
    bool await_suspend(std::coroutine_handle<> h) noexcept {
        ax::InterruptGuard guard;
        if (!g_ring.empty()) return false;
        g_waiter = h;
        return true;
    }
    void await_resume() const noexcept {}
};

ax::coro::Task<void> collect() {
    auto& timer = ax::hal::get_timer_driver();
    static applib::drivers::imu::Icm42688p imu{*ax::hal::get_spi_port(0), {.spi_hz = 10'000'000, .odr = IMU_ODR}};
    while (!co_await imu.init_async()) {
        hal::Trace::printf("imu does not answer\n");
        (void)co_await timer.sleep_ms_async(1000);
    }
    static const ax::hal::AutoChannelConfig ch = imulat::channel(hal::kImuDrdyPin, 0);
    ax::hal::IoProcessorSetup setup{};
    setup.channels = std::span<const ax::hal::AutoChannelConfig>(&ch, 1);
    setup.ingress_rx_ring = &g_ring;
    setup.on_rx_pushed = etl::delegate<void()>::create<pushed>();
    auto& io = ax::hal::get_target_io_processor();
    if (!io.configure(setup) || !io.start()) hal::Trace::printf("auto channel refused\n");
    ax::Tlp64 t{};
    for (;;) {
        co_await NextSample{};
        while (g_ring.pop(t)) {
            uint64_t read = 0, now = 0;
            {
                ax::InterruptGuard guard;   // the two clocks at one moment
                now = hal::Timer::get_time_ns();
                read = counter();
            }
            const uint64_t edge = read - static_cast<uint32_t>(now - t.wire.timestamp_ns) * imulat::kTicksPerUs / 1000U;   // under 178 ms: fits
            std::memcpy(t.wire.payload + imulat::kEdgeAt, &edge, sizeof(edge));
            std::memcpy(t.wire.payload + imulat::kReadAt, &read, sizeof(read));
            ax::hal::platform_send_telemetry(reinterpret_cast<const uint8_t*>(&t), sizeof(t));
            ++g_samples;
        }
    }
}

ax::coro::Task<void> report() {
    for (;;) {
        (void)co_await ax::hal::get_timer_driver().sleep_ms_async(1000);
        hal::Trace::init();
        hal::Trace::printf("imu latency odr=%u samples=%u edges=%u busy=%u\n", static_cast<unsigned>(IMU_ODR), g_samples,
                           hal::gpio_irq::edges(hal::kImuDrdyPin), hal::auto_busy_drops());
    }
}

} // namespace

int main() {
    ax::init();
    (void)ax::spawn(report());
    ax::run(collect());
}
