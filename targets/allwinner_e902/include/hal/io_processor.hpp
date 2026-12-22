// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include "hal/gpio_irq.hpp"

// @impl [SPEC-E902-IRQ-02] targets/allwinner_e902/SPECIFICATION.md
namespace hal {
inline constexpr uint32_t kImuDrdyPin = gpio_irq::pin('M', 3);   // header pin 33
void drdy_guard() noexcept;              // re-enable the edge if Linux masked it
uint32_t drdy_rearms() noexcept;         // how often that happened: 0 on a healthy board
uint32_t auto_busy_drops() noexcept;     // data-ready reads refused by a busy bus
} // namespace hal
