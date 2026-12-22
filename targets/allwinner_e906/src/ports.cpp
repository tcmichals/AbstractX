/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * T527 (E906) ports: which UART, I2C and GPIO the header has. The rest of the platform is shared
 * with the E902 (platform.cpp).
 */

#include "abstractx/hal/platform.hpp"
#include "hal/ccu.hpp"
#include "hal/i2c.hpp"
#include "hal/pio.hpp"
#include "hal/soc.hpp"
#include "hal/uart.hpp"

namespace abstractx::hal {

// GPIO HAL Adapter for E906: only the header pins the E906 owns ([SPEC-E906-HAL-04] GPIO).
// Pin 3 = SPI1 CS0 (PB11, write); pin 8 = IMU DRDY (PI8, read). Edge interrupts: gpio_irq.cpp.
// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md (GPIO)
class E906GpioDriver final : public IGpio {
public:
    E906GpioDriver() = default;

    void configure_pin(uint32_t pin, PinMode mode, PinPull pull = PinPull::None) override {
        (void)pin; (void)mode; (void)pull;   // both pins are fixed by their drivers
    }

    void write_pin(uint32_t pin, bool level) override {
        if (pin == 3) fc::hal::Pio::set_cs0(level);
    }

    void toggle_pin(uint32_t pin) override {
        write_pin(pin, !read_pin(pin));
    }

    bool read_pin(uint32_t pin) override {
        if (pin == 8) return fc::hal::Pio::get_imu_drdy();
        return false;
    }

    // Not through this adapter: refused, never reported as done.
    bool configure_interrupt(uint32_t pin, EdgeTrigger trigger, GpioInterruptHandler handler, void* context) override {
        (void)pin; (void)trigger; (void)handler; (void)context;
        return false;
    }

    void enable_interrupt(uint32_t pin, bool enable) override {
        (void)pin; (void)enable;
    }
};

static E906GpioDriver  g_e906_gpio;

IUart& get_uart_driver() noexcept {
    return get_e906_uart3();
}

IUart* get_uart_port(uint8_t index) noexcept {
    if (index == 0 || index == 3) {
        return &get_e906_uart3();  // UART2's PB0/PB1 are not connected on the Cubie A5E
    }
    return nullptr;
}

II2c* get_i2c_port(uint8_t bus) noexcept {
    if (bus == 0) {
        return &get_e906_i2c();
    }
    if (bus == 1) {
        return &get_e906_twi1();
    }
    return nullptr;
}

IGpio& get_gpio_driver() noexcept {
    return g_e906_gpio;
}

uint32_t platform_default_imu_drdy_pin() noexcept {
    return 264U; // PI8 (header pin 29, ICM-42688-P INT1)
}

} // namespace abstractx::hal

void hal::soc::init() noexcept { Ccu::init(); }

void hal::soc::service() noexcept {
    abstractx::hal::poll_i2c_timeouts();    // async I2C deadlines ([SPEC-E906-HAL-04] rule 8)
    abstractx::hal::poll_uart_deadlines();  // UART read deadlines ([SPEC-E906-HAL-02], EL-1027-24)
}
