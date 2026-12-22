// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A733 (E902) ports. The platform, timer, interrupt, UART and RPMsg code is the E906's.
#include "abstractx/hal/platform.hpp"
#include "hal/ccu.hpp"
#include "hal/dma.hpp"
#include "hal/gpio_irq.hpp"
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

// @impl [SPEC-E902-HAL-04] targets/allwinner_e902/SPECIFICATION.md
class NoI2c final : public II2c {
public:
    bool init(const I2cConfig&) override { return false; }
    bool write_read_sync(uint8_t, std::span<const uint8_t>, std::span<uint8_t>) override { return false; }
    bool write_sync(uint8_t, std::span<const uint8_t>) override { return false; }
    bool read_sync(uint8_t, std::span<uint8_t>) override { return false; }

protected:
    void start_hardware_transfer_from_isr(const I2cRequest& req) noexcept override {
        I2cResult r{};
        r.status = I2cStatus::NotSupported;
        const I2cRequest refused = req;
        push_completion_from_isr(refused, r);
        set_hardware_idle_from_isr();
    }
};

E902Gpio g_gpio;
NoI2c    g_no_i2c;

} // namespace

IUart& get_uart_driver() noexcept { return get_e906_uart3(); }   // UART4 here
IUart* get_uart_port(uint8_t index) noexcept { return (index == 0 || index == 4) ? &get_e906_uart3() : nullptr; }
IGpio& get_gpio_driver() noexcept { return g_gpio; }
II2c& get_i2c_driver() noexcept { return g_no_i2c; }
II2c* get_i2c_port(uint8_t) noexcept { return nullptr; }
uint32_t platform_default_imu_drdy_pin() noexcept { return ::hal::kImuDrdyPin; }

} // namespace abstractx::hal
