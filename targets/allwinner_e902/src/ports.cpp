// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A733 (E902) ports. The platform, timer, interrupt, UART and RPMsg code is the E906's.
#include "abstractx/hal/platform.hpp"
#include "hal/ccu.hpp"
#include "hal/dma.hpp"
#include "hal/gpio_irq.hpp"
#include "hal/i2c.hpp"
#include "hal/io_processor.hpp"
#include "hal/soc.hpp"
#include "hal/spi.hpp"
#include "hal/uart.hpp"

// Linux remoteproc holds clocks and resets for the whole run.
void hal::Ccu::enable_module(BusModule) noexcept {}

// No DMA on this target yet: no channel is handed out, so the UART receives by interrupt.
// @impl [SPEC-E902-HAL-02] targets/allwinner_e902/SPECIFICATION.md
void hal::DmaController::init() noexcept {}
int  hal::DmaController::allocate_channel() noexcept { return -1; }
bool hal::DmaController::start_transfer(uint8_t, const DmaLli*, CompletionCallback, uint8_t, bool) noexcept { return false; }
void hal::DmaController::stop_transfer(uint8_t) noexcept {}
uint32_t hal::DmaController::current_dst_pa(uint8_t) noexcept { return 0; }
uint32_t hal::DmaController::pkg_num(uint8_t) noexcept { return 0; }

void hal::soc::init() noexcept {}

void hal::soc::service() noexcept {
    abstractx::hal::poll_i2c_timeouts();
    abstractx::hal::poll_uart_deadlines();
    spi_deadlines();
    drdy_guard();
}

namespace abstractx::hal {
namespace {

class E902Gpio final : public IGpio {   // the two pins belong to their drivers
public:
    void configure_pin(uint32_t, PinMode, PinPull) override {}
    void write_pin(uint32_t, bool) override {}
    void toggle_pin(uint32_t) override {}
    bool read_pin(uint32_t) override { return false; }
    bool configure_interrupt(uint32_t, EdgeTrigger, GpioInterruptHandler, void*) override { return false; }
    void enable_interrupt(uint32_t, bool) override {}
};

E902Gpio g_gpio;

} // namespace

IUart& get_uart_driver() noexcept { return get_e906_uart3(); }   // UART4 here
IUart* get_uart_port(uint8_t index) noexcept { return (index == 0 || index == 4) ? &get_e906_uart3() : nullptr; }
IGpio& get_gpio_driver() noexcept { return g_gpio; }
// Bus 1 is the header bus on the A5E too, so an application needs no change.
II2c* get_i2c_port(uint8_t bus) noexcept { return (bus == 1 || bus == 7) ? &get_header_i2c() : nullptr; }
uint32_t platform_default_imu_drdy_pin() noexcept { return ::hal::kImuDrdyPin; }

} // namespace abstractx::hal
