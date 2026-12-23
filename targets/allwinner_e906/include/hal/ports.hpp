/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Allwinner T527 / E906 port table: one entry per controller instance.
 */

#pragma once

#include "hal/ccu.hpp"
#include "hal/clic.hpp"
#include "hal/dma.hpp"
#include "hal/soc.hpp"
#include "memory_map.h"
#include <cstdint>

// @impl [SPEC-HAL-15] docs/DESIGN_SPECIFICATION.md
// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md
namespace hal::ports {

struct PinMux {
    uintptr_t cfg{};   // PIO config register, 0 = pins not routed
    uint32_t  mask{};
    uint32_t  func{};
};

// @impl [SPEC-HAL-15] docs/DESIGN_SPECIFICATION.md
struct TwiPort {
    uintptr_t        base{};
    uint32_t         gic{};    // routed to its CLIC group line ([SPEC-E906-IRQ-02])
    Ccu::BusModule   clock{};
    PinMux           pins{};
    const char*      name{};
};

// Where a pin pair (SCL, SDA = the next pin) is in its port's data register, for the bus recovery.
struct PinData {
    uintptr_t dat{};
    uint32_t  scl{};
};
constexpr PinData pin_data(const PinMux& p) noexcept {
    const bool main_pio = p.cfg >= soc::kPioBank0 && p.cfg < soc::kPioBank0 + 11U * soc::kPioBankStep;
    const uintptr_t bank = main_pio ? p.cfg - (p.cfg - soc::kPioBank0) % soc::kPioBankStep : p.cfg;
    return {bank + 0x10U, static_cast<uint32_t>(p.cfg - bank) / 4U * 8U + static_cast<uint32_t>(__builtin_ctz(p.mask)) / 4U};
}

#if defined(TARGET_ALLWINNER_E902)
// A733 TWI7: PJ22 SCK / PJ23 SDA (header pins 5, 3), function 6.
inline constexpr TwiPort kTwi7{TWI7_BASE, 50, Ccu::BusModule::Twi7,
                               {0x02000508U, 0xFFU << 24, 0x66U << 24}, "twi7"};
static_assert(pin_data(kTwi7.pins).dat == 0x02000510U && pin_data(kTwi7.pins).scl == 22);
#else
inline constexpr TwiPort kTwi0{TWI0_BASE, clic::kGicTwi0, Ccu::BusModule::Twi0,
                               {0, 0, 0}, "twi0"};
inline constexpr TwiPort kTwi1{TWI1_BASE, clic::kGicTwi1, Ccu::BusModule::Twi1,
                               {PIO_BASE + 0x0030U, 0xFFU << 16, 0x22U << 16}, "twi1"};  // PB4/PB5, function 2
static_assert(pin_data(kTwi1.pins).dat == PIO_BASE + 0x40U && pin_data(kTwi1.pins).scl == 4);
#endif

struct UartPort {
    uintptr_t        base{};
    uint32_t         gic{};    // routed to its CLIC group line ([SPEC-E906-IRQ-02])
    Ccu::BusModule   clock{};
    uint8_t          drq{};    // DMA request port
    PinMux           pins{};
    PinMux           pull{};   // pull-up on RX
    uint16_t         fifo_bytes{};
    const char*      name{};
    bool             rx_dma{true};   // receive by circular DMA unless set_dma() says otherwise
};

#if defined(TARGET_ALLWINNER_E902)
// A733 UART4: PJ24 TX / PJ25 RX (header pins 16, 18). Pins and clock are held by Linux remoteproc.
// GIC 38 as in the vendor device tree; not measured. DMA request port 18 (A733 user manual table 13-2).
// FIFO: the manual says 256 B for UART1-6; 64 is safe either way ([SPEC-E902-HAL-02]).
inline constexpr UartPort kHeaderUart{UART4_BASE, 38, Ccu::BusModule::Uart4, 18, {0, 0, 0}, {0, 0, 0}, 64, "uart4",
                                      false};   // the DMAC holds back a frame's last bytes ([SPEC-E902-HAL-02])
#else
// UART3: PI11 TX / PI12 RX (header pins 16, 31), function 2; UART2's PB0/PB1 are not connected.
inline constexpr UartPort kUart3{UART3_BASE, clic::kGicUart3, Ccu::BusModule::Uart3, DRQ_UART3,
                                 {PIO_BASE + 0x0184U, 0xFFU << 12, 0x22U << 12},
                                 {PIO_BASE + 0x01A4U, 0x03U << 24, 0x01U << 24}, 128, "uart3"};
inline constexpr const UartPort& kHeaderUart = kUart3;
#endif

} // namespace hal::ports
