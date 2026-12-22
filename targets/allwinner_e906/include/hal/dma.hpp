/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Allwinner XuanTie E906 Sunxi DMA Controller Driver
 * -------------------------------------------------------------
 * Strict 100% ISR and DMA Invariant:
 * - Direct LLI descriptor hardware execution
 * - Completion signaled on CLIC line 88 (DMAC_IRQ1_NS), channels 8..15 ([SPEC-E906-HAL-01])
 * - ZERO POLLING / ZERO BUSY-WAIT LOOPS
 */

#pragma once

#include "hal/soc.hpp"

#include <stdint.h>
#include <stddef.h>
#include <etl/delegate.h>

namespace hal {

/* ========================================================================= */
/* Sunxi DMA Hardware Register Offsets (base: soc::kDmaBase)                 */
/* ========================================================================= */
#ifndef SUNXI_DMA_BASE
#define SUNXI_DMA_BASE              (::hal::soc::kDmaBase)
#endif

#define DMA_IRQ_EN_REG0             (*(volatile uint32_t *)(SUNXI_DMA_BASE + 0x0000))
#define DMA_IRQ_EN_REG1             (*(volatile uint32_t *)(SUNXI_DMA_BASE + 0x0004))
#define DMA_IRQ_STAT_REG0           (*(volatile uint32_t *)(SUNXI_DMA_BASE + 0x0010))
#define DMA_IRQ_STAT_REG1           (*(volatile uint32_t *)(SUNXI_DMA_BASE + 0x0014))
#define DMA_STAT_REG                (*(volatile uint32_t *)(SUNXI_DMA_BASE + 0x0030))
#define DMA_GATE_REG                (*(volatile uint32_t *)(SUNXI_DMA_BASE + 0x0028))
#define DMA_IRQ_CPU_EN_REG          (*(volatile uint32_t *)(SUNXI_DMA_BASE + 0x0034))  // channel IRQ -> Linux
#define DMA_IRQ_MCU_EN_REG          (*(volatile uint32_t *)(SUNXI_DMA_BASE + 0x0038))  // channel IRQ -> E906

#define DMA_CHAN_BASE(ch)           (SUNXI_DMA_BASE + 0x0100 + (static_cast<uintptr_t>(ch) * 0x0040U))
#define DMA_CHAN_ENABLE_REG(ch)     (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0000))
#define DMA_CHAN_PAUSE_REG(ch)      (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0004))
#define DMA_CHAN_LLI_ADDR_REG(ch)   (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0008))
#define DMA_CHAN_CUR_CFG_REG(ch)    (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x000C))
#define DMA_CHAN_CUR_SRC_REG(ch)    (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0010))
#define DMA_CHAN_CUR_DST_REG(ch)    (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0014))
#define DMA_CHAN_CUR_CNT_REG(ch)    (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0018))
#define DMA_CHAN_CUR_PARA_REG(ch)   (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x001C))
#define DMA_CHAN_PKG_NUM_REG(ch)    (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0030))
// A733 only (soc::kDmaIrqPerChan): bit 0 half, 1 package, 2 queue end, 3 timeout ([SPEC-E902-HAL-04])
#define DMA_CHAN_IRQ_EN_REG(ch)     (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0034))
#define DMA_CHAN_IRQ_PEND_REG(ch)   (*(volatile uint32_t *)(DMA_CHAN_BASE(ch) + 0x0038))

/* DRQ Endpoint Ports (T527 manual V0.94 Table 2-12) */
constexpr uint8_t DRQ_SRAM  = 0;
constexpr uint8_t DRQ_SDRAM = 1;  // "DRAM"; Linux sun6i-dma uses it for every memory side
constexpr uint8_t DRQ_UART3 = 17;
constexpr uint8_t DRQ_UART0 = 14;
constexpr uint8_t DRQ_UART2 = 16;
constexpr uint8_t DRQ_SPI0  = 22;
constexpr uint8_t DRQ_SPI1  = 23;
constexpr uint8_t DRQ_TWI0  = 43;
constexpr uint8_t DRQ_TWI1  = 44;

constexpr uint32_t LLI_LAST_ITEM = 0xFFFFF800U;

/* Burst lengths */
constexpr uint8_t DMA_BURST_1  = 0;
constexpr uint8_t DMA_BURST_4  = 1;
constexpr uint8_t DMA_BURST_8  = 2;
constexpr uint8_t DMA_BURST_16 = 3;

/* Bus widths */
constexpr uint8_t DMA_WIDTH_8  = 0;
constexpr uint8_t DMA_WIDTH_16 = 1;
constexpr uint8_t DMA_WIDTH_32 = 2;

/* Addressing modes */
constexpr uint8_t DMA_MODE_LINEAR = 0; // Incrementing memory address
constexpr uint8_t DMA_MODE_IO     = 1; // Fixed FIFO MMIO register address

/*
 * Hardware representation of Sunxi Linked-List Item (LLI)
 */
struct alignas(4) DmaLli {
    uint32_t cfg;        // Transfer configuration
    uint32_t src;        // Source physical address
    uint32_t dst;        // Destination physical address
    uint32_t len;        // Transfer byte count
    uint32_t para;       // Clock wait parameters (0x40 for 24 MHz APB1 DRQ deassert, [SPEC-E906-HAL-02])
    uint32_t p_lli_next; // Physical address of next LLI (or LLI_LAST_ITEM)
};

// Per-channel interrupt types (DMAC_IRQ_EN nibble)
constexpr uint8_t DMA_IRQ_HALF  = 0x1;
constexpr uint8_t DMA_IRQ_PKG   = 0x2;  // each descriptor done (cyclic rings)
constexpr uint8_t DMA_IRQ_QUEUE = 0x4;  // whole chain done

class DmaController {
public:
    // @impl [SPEC-E906-HAL-01] targets/allwinner_e906/SPECIFICATION.md
    // @impl [SPEC-E902-HAL-04] targets/allwinner_e902/SPECIFICATION.md
    static constexpr bool kAvailable = true;    // the driver has DMA; allocate_channel() says if a channel works
    static constexpr bool is_dma_sram(uintptr_t da) noexcept {
        return da >= soc::kDmaSramFirst && da < soc::kDmaSramEnd;
    }
    static bool is_dma_sram(const volatile void* p) noexcept {
        return is_dma_sram(reinterpret_cast<uintptr_t>(p));
    }

    // Core address -> DMAC (bus) address; peripheral addresses are the same on both sides.
    static constexpr uint32_t pa(uintptr_t da) noexcept {
        return is_dma_sram(da) ? static_cast<uint32_t>(da - soc::kDmaSramOffset)
                               : static_cast<uint32_t>(da);
    }
    static uint32_t pa(const volatile void* p) noexcept { return pa(reinterpret_cast<uintptr_t>(p)); }

    static constexpr size_t NUM_CHANNELS = 16;
    static constexpr size_t DMA_START_CHANNEL = 8; // Channels 8..15 dedicated to MCU/co-processor
    using CompletionCallback = etl::delegate<void(uint8_t channel, bool success)>;

    static void init() noexcept;

    // Allocate dedicated hardware channels (e.g. Ch 0 for SPI TX, Ch 1 for SPI RX)
    static int allocate_channel() noexcept;
    static void release_channel(uint8_t channel) noexcept;

    // Build configuration word matching Allwinner H6/A100/A523 DMA controller
    static constexpr uint32_t build_cfg(
        uint8_t src_drq, uint8_t src_burst, uint8_t src_width, uint8_t src_mode,
        uint8_t dst_drq, uint8_t dst_burst, uint8_t dst_width, uint8_t dst_mode
    ) noexcept {
        return (static_cast<uint32_t>(src_drq & 0x3F)) |
               (static_cast<uint32_t>(src_burst & 0x03) << 6) |
               (static_cast<uint32_t>(src_mode & 0x01) << 8) |
               (static_cast<uint32_t>(src_width & 0x03) << 9) |
               (static_cast<uint32_t>(dst_drq & 0x3F) << 16) |
               (static_cast<uint32_t>(dst_burst & 0x03) << 22) |
               (static_cast<uint32_t>(dst_mode & 0x01) << 24) |
               (static_cast<uint32_t>(dst_width & 0x03) << 25);
    }

    // Build a Memory -> Peripheral FIFO LLI descriptor with physical addresses ([SPEC-E906-HAL-01]).
    static DmaLli make_mem2periph(
        const void* src_buf,
        uintptr_t dst_reg,
        uint32_t len,
        uint8_t dst_drq,
        uint8_t burst = DMA_BURST_4,
        uint8_t width = DMA_WIDTH_8,
        uint32_t next_pa = LLI_LAST_ITEM
    ) noexcept {
        DmaLli lli{};
        lli.cfg = build_cfg(soc::kDmaMemPort, burst, width, DMA_MODE_LINEAR,
                            dst_drq, burst, width, DMA_MODE_IO);
        lli.src = pa(src_buf);
        lli.dst = static_cast<uint32_t>(dst_reg);
        lli.len = len;
        lli.para = 0x40U;
        lli.p_lli_next = next_pa;
        return lli;
    }

    // Build a Peripheral FIFO -> Memory LLI descriptor with physical addresses ([SPEC-E906-HAL-01]).
    static DmaLli make_periph2mem(
        uintptr_t src_reg,
        void* dst_buf,
        uint32_t len,
        uint8_t src_drq,
        uint8_t burst = DMA_BURST_1,
        uint8_t width = DMA_WIDTH_8,
        uint32_t next_pa = LLI_LAST_ITEM
    ) noexcept {
        DmaLli lli{};
        lli.cfg = build_cfg(src_drq, burst, width, DMA_MODE_IO,
                            soc::kDmaMemPort, burst, width, DMA_MODE_LINEAR);
        lli.src = static_cast<uint32_t>(src_reg);
        lli.dst = pa(dst_buf);
        lli.len = len;
        lli.para = 0x40U;
        lli.p_lli_next = next_pa;
        return lli;
    }

    // Start asynchronous non-blocking DMA transfer. The descriptor's fields must already hold
    // physical addresses (pa()); the descriptor address itself is converted here. irq_type:
    // DMA_IRQ_QUEUE (one callback at the end, channel stops) or DMA_IRQ_PKG with cyclic = true
    // (callback per descriptor, channel keeps running round its ring).
    static bool start_transfer(
        uint8_t channel,
        const DmaLli* lli_desc,
        CompletionCallback callback = {},
        uint8_t irq_type = DMA_IRQ_QUEUE,
        bool cyclic = false
    ) noexcept;

    static void stop_transfer(uint8_t channel) noexcept;
    static bool is_busy(uint8_t channel) noexcept;

    // @impl [SPEC-E906-HAL-01] [SPEC-E906-HAL-02] targets/allwinner_e906/SPECIFICATION.md
    static uint32_t current_dst_pa(uint8_t channel) noexcept;
    static uint32_t current_src_pa(uint8_t channel) noexcept;
    static uint32_t pkg_num(uint8_t channel) noexcept;

    // Top-half ISR on CLIC line soc::kLineDma (and kLineDmaAlt where there is one)
    static void handle_irq() noexcept;

    // Per-channel interrupt control, shared (T527) or per channel (A733) by soc::kDmaIrqPerChan.
    // @impl [SPEC-E902-HAL-04] targets/allwinner_e902/SPECIFICATION.md
    static void irq_clear(uint8_t channel) noexcept;
    static void irq_set(uint8_t channel, uint8_t irq_type) noexcept;   // 0 = off
    static uint32_t irq_pending(uint8_t channel) noexcept;             // raw, not masked by the enable
};

// Chips with soc::kDmaSelfTest (dma_selftest.cpp): copy 32 bytes on `channel` and check the data, the
// channel's queue-end bit and the interrupt line. line_proven: an earlier channel passed the line
// checks, so they may be left out while a running channel holds the line. Interrupts masked by the
// caller; at most 0.55 ms.
// @impl [SPEC-E902-HAL-04] targets/allwinner_e902/SPECIFICATION.md
bool dma_self_test(uint8_t channel, bool line_proven) noexcept;

} // namespace hal
