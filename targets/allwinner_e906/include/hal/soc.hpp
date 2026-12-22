/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What differs between the two chips the shared XuanTie drivers run on: the T527 (E906) and the
 * A733 (E902). Everything else in these drivers is the same source.
 * @impl [SPEC-E906-IRQ-02] targets/allwinner_e906/SPECIFICATION.md
 * @impl [SPEC-E902-IRQ-01] targets/allwinner_e902/SPECIFICATION.md
 */
#pragma once

#include <stdint.h>

namespace hal::soc {

struct GpioBank {
    char      name;
    uint8_t   first;    // name of bank 0 of this controller ('A' or 'L')
    uintptr_t base;     // pin controller
    uint32_t  gic;      // routed to its CLIC group line; 0 = `line` arrives directly
    uint32_t  line;
};

#if defined(TARGET_ALLWINNER_E902)
// A733 user manual table 12-2 and INTC_CONFIG_REG0. The timer runs from the 26 MHz crystal (DCXO).
inline constexpr const char* kCoreName   = "E902";
inline constexpr uint32_t  kTimerMHz     = 26;   // mtime, RISCV_24M_CLK_REG source 0
inline constexpr uintptr_t kGintConfig   = 0x02056010U;
inline constexpr uint32_t  kNumLines     = 80;
inline constexpr uint32_t  kLineMsgbox   = 39;   // CPUS_MBOX_READ
inline constexpr uint32_t  kLineDma      = 50;   // DMAC0_CPUS_NS, not used
inline constexpr uint32_t  kLineGroup0   = 54;   // GIC 32..39
inline constexpr uintptr_t kPioBank0     = 0x02000080U;   // main PIO, port A; data register at +0x10
inline constexpr uintptr_t kPioBankStep  = 0x80;
inline constexpr bool      kCounterCsrs  = false; // mcountinhibit/mcounteren: not known to exist
inline constexpr GpioBank  kGpioBanks[]  = {{'M', 'L', 0x07025000U, 0, 28}};   // GPIOM_NS
#else
// T527: lines measured on the board ([SPEC-E906-IRQ-01] table).
inline constexpr const char* kCoreName   = "E906";
inline constexpr uint32_t  kTimerMHz     = 24;   // mtime, measured
inline constexpr uintptr_t kGintConfig   = 0x070210C0U;   // S_INTC GINTC_CONFIG_REG0
inline constexpr uint32_t  kNumLines     = 144;
inline constexpr uint32_t  kLineMsgbox   = 17;
inline constexpr uint32_t  kLineDma      = 88;
inline constexpr uint32_t  kLineGroup0   = 90;
inline constexpr uintptr_t kPioBank0     = 0x02000000U;
inline constexpr uintptr_t kPioBankStep  = 0x30;
inline constexpr bool      kCounterCsrs  = true;
inline constexpr GpioBank  kGpioBanks[]  = {{'I', 'A', 0x02000000U, 115, 0}};
#endif

// Provided by the target's ports.cpp: bring-up before the timer, and the driver deadlines checked
// once per step().
void init() noexcept;
void service() noexcept;

} // namespace hal::soc
