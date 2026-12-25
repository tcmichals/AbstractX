// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <etl/delegate.h>
#include "abstractx/hal/spi.hpp"

// @impl [SPEC-E902-HAL-01] targets/allwinner_e902/SPECIFICATION.md
namespace hal {

// One Allwinner SPI controller, interrupt driven: start(), then `done` from the SPI interrupt.
// start(), select() and on_irq() run with interrupts masked.
class SpiBus {
public:
    using Status = abstractx::hal::SpiStatus;
    using Done = etl::delegate<void(Status)>;
    static constexpr size_t   kFifo = 64;
    static constexpr uint32_t kTimeoutUs = 5'000;
    static constexpr uint32_t kResetUs = 20;      // a reset takes a few clocks of the 10 MHz module clock

    struct Phase {
        const uint8_t* tx{nullptr};
        uint8_t*       rx{nullptr};
        size_t         len{0};
        bool           dual{false};    // half duplex: tx or rx, not both
        uint8_t        fill{0xFF};     // sent by a single-lane read
        uint8_t        mode{0};        // CPOL << 1 | CPHA
        // A single-lane command byte in the same burst, before dual data: no pause, one start, one end.
        bool           has_cmd{false};
        uint8_t        cmd{0};
    };

    // gic != 0: routed to its CLIC group line; else `line` arrives directly.
    constexpr SpiBus(uintptr_t base, bool gpio_cs, uint32_t gic, uint32_t line, const char* name) noexcept
        : base_(base), gpio_cs_(gpio_cs), gic_(gic), line_(line), name_(name) {}

    bool init() noexcept;                 // once; false: its interrupt could not be attached
    bool busy() const noexcept { return busy_; }
    // Runs one phase, CS asserted before it and released after it when `last`. False: bus busy.
    bool start(const Phase& p, bool last, Done done) noexcept;
    void on_irq() noexcept;
    void check_deadline() noexcept;       // main loop: times out a transfer whose interrupt never came
    void set_idle_hook(etl::delegate<void()> hook) noexcept { idle_ = hook; }   // bus free again
    void select(bool active) noexcept;

private:
    bool setup() noexcept;                // soft reset, then the registers; false: the reset did not end
    void burst() noexcept;
    void command_burst() noexcept;        // the whole phase, has_cmd
    void finish(Status st) noexcept;
    bool reset_fifos() noexcept;
    void drain() noexcept;                // RX FIFO to p_.rx
    void drain_words() noexcept;          // the same, four bytes at a time where p_.rx is aligned
    // A dual read runs as one burst of any length: between bursts the controller drives IO0 against the FPGA.
    bool whole() const noexcept { return p_.dual && p_.rx != nullptr; }
    bool wait_clear(uint32_t reg, uint32_t bits) noexcept;

    uintptr_t base_;
    bool      gpio_cs_;
    uint32_t  gic_;
    uint32_t  line_;
    const char* name_;
    // shared: all below, main loop with interrupts masked and the SPI interrupt
    bool      ready_{false};
    volatile bool busy_{false};
    bool      last_{true};
    Phase     p_{};
    size_t    pos_{0};
    size_t    n_{0};           // bytes in the burst on the wire
    uint64_t  deadline_{0};    // timer ticks
    volatile uint32_t errors_{0};
    Done      done_{};
    etl::delegate<void()> idle_{};
};

SpiBus& s_spi0() noexcept;   // IMU
SpiBus& spi2() noexcept;     // FPGA
void spi_deadlines() noexcept;

} // namespace hal
