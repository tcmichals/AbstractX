/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Allwinner XuanTie E906 Sunxi DMA Controller Implementation
 * ---------------------------------------------------------------------
 * 100% ISR and DMA-driven peripheral engine. ZERO POLLING / ZERO BUSY-WAIT.
 */

#include "hal/dma.hpp"
#include "hal/clic.hpp"
#include "abstractx/interrupt_lock.hpp"

#include <array>

namespace hal {

namespace {

struct DmaChannelState {
    bool allocated{false};
    bool cyclic{false};
    DmaController::CompletionCallback callback{};
};

static std::array<DmaChannelState, DmaController::NUM_CHANNELS> g_channels{};

// Chips with soc::kDmaSelfTest ([SPEC-E902-HAL-04]); unused where every channel is known to work.
// shared: main context only (init, allocate_channel), under InterruptGuard
bool s_ready = false;       // clocks seen on and channels routed
bool s_lines_on = false;    // interrupt lines enabled after the first channel passed
uint16_t s_failed = 0;      // channels that failed their test: never tried again

constexpr uint32_t nibble(uint8_t channel) noexcept { return static_cast<uint32_t>(channel - 8U) * 4U; }

void isr_thunk(void*) noexcept { DmaController::handle_irq(); }

} // namespace

// @impl [SPEC-E906-HAL-01] targets/allwinner_e906/SPECIFICATION.md
// @impl [SPEC-E902-HAL-04] targets/allwinner_e902/SPECIFICATION.md
void DmaController::irq_clear(uint8_t channel) noexcept {
    if (soc::kDmaIrqPerChan) {
        DMA_CHAN_IRQ_PEND_REG(channel) = 0x0FU;
    } else {
        DMA_IRQ_STAT_REG1 = (0x0FU << nibble(channel));
    }
}

void DmaController::irq_set(uint8_t channel, uint8_t irq_type) noexcept {
    if (soc::kDmaIrqPerChan) {
        DMA_CHAN_IRQ_EN_REG(channel) = irq_type & 0x07U;
    } else if (irq_type == 0) {
        DMA_IRQ_EN_REG1 &= ~(0x0FU << nibble(channel));
    } else {
        DMA_IRQ_EN_REG1 = (DMA_IRQ_EN_REG1 & ~(0x0FU << nibble(channel))) |
                          (static_cast<uint32_t>(irq_type & 0x07U) << nibble(channel));
    }
}

uint32_t DmaController::irq_pending(uint8_t channel) noexcept {
    return soc::kDmaIrqPerChan ? (DMA_CHAN_IRQ_PEND_REG(channel) & 0x0FU)
                               : ((DMA_IRQ_STAT_REG1 >> nibble(channel)) & 0x0FU);
}

// @impl [SPEC-E906-HAL-01] targets/allwinner_e906/SPECIFICATION.md
void DmaController::init() noexcept {
    static bool s_inited = false;
    abstractx::InterruptGuard guard;
    if constexpr (soc::kDmaSelfTest) {
        // An unclocked DMAC is not touched; asked again at the next init() ([SPEC-E902-HAL-04]).
        if (!s_ready && !soc::dma_clocked()) {
            return;
        }
    }
    // The main DMAC's clock and reset belong to Linux (it keeps the controller clocked); the
    // E906 never touches them ([SPEC-E906-HAL-01]). Channels 0..7 are Linux's (overlay
    // dma-channels = <8>); only register 1 (channels 8..15) is written here.
    // Route 8..15 to the E906 and away from Linux before any of them can interrupt: Linux's one
    // DMA interrupt covers all 16 channels and its handler only clears register 0.
    // Write byte 1 (channels 8..15) without reading/writing Linux's byte 0 (channels 0..7)
    *(reinterpret_cast<volatile uint8_t*>(&DMA_IRQ_CPU_EN_REG) + 1) = 0;
    DMA_IRQ_MCU_EN_REG = 0xFF00U;
    if constexpr (soc::kDmaSelfTest) {
        if (s_lines_on) clic::enable(clic::kLineDma);   // not before a channel has passed its test
    } else {
        clic::enable(clic::kLineDma);
    }
    if (s_inited) {
        return;
    }
    s_inited = true;
    if constexpr (soc::kDmaSelfTest) {
        s_ready = true;
    }

    if (soc::kDmaIrqPerChan) {
        for (uint8_t ch = DMA_START_CHANNEL; ch < NUM_CHANNELS; ++ch) {
            DMA_CHAN_ENABLE_REG(ch) = 0;
            irq_set(ch, 0);
            irq_clear(ch);
        }
    } else {
        DMA_IRQ_EN_REG1 = 0;
        DMA_IRQ_STAT_REG1 = 0xFFFFFFFFU;
    }

    // Reset channel states once at first init so subsequent driver init() calls never clobber
    // already-allocated channels (e.g. UART3 circular RX DMA on channel 8).
    for (auto& ch : g_channels) {
        ch.allocated = false;
        ch.cyclic = false;
        ch.callback = {};
    }
}

int DmaController::allocate_channel() noexcept {
    abstractx::InterruptGuard guard;
    if constexpr (soc::kDmaSelfTest) {
        if (!s_ready) return -1;   // clocks off: no channel, the caller uses interrupts
    }
    for (size_t i = DMA_START_CHANNEL; i < NUM_CHANNELS; ++i) {
        // T527 / A523: channels 8, 9 and 10 are reserved (OP-TEE / TrustZone / DSP firewall; hardware
        // ignores descriptor fetches and leaves CFG=0), 11..15 are available. A733: none known.
        if ((soc::kDmaSkipMask >> i) & 1U) continue;
        if (g_channels[i].allocated) continue;
        if constexpr (soc::kDmaSelfTest) {
            // @impl [SPEC-E902-HAL-04] targets/allwinner_e902/SPECIFICATION.md
            if ((s_failed >> i) & 1U) continue;
            if (!dma_self_test(static_cast<uint8_t>(i), s_lines_on)) {
                s_failed = static_cast<uint16_t>(s_failed | (1U << i));
                continue;
            }
            if (!s_lines_on) {
                // Either line may be the one that fires: without a handler on both, hand out nothing.
                if (!irq::attach(soc::kLineDmaAlt, &isr_thunk, nullptr)) {
                    s_failed = 0xFFFFU;
                    return -1;
                }
                clic::enable(clic::kLineDma);
                s_lines_on = true;
            }
        }
        g_channels[i].allocated = true;
        g_channels[i].callback = {};
        return static_cast<int>(i);
    }
    return -1;
}

void DmaController::release_channel(uint8_t channel) noexcept {
    if (channel >= NUM_CHANNELS) return;
    stop_transfer(channel);

    abstractx::InterruptGuard guard;
    g_channels[channel].allocated = false;
    g_channels[channel].cyclic = false;
    g_channels[channel].callback = {};
}

// @impl [SPEC-E906-HAL-01] targets/allwinner_e906/SPECIFICATION.md
bool DmaController::start_transfer(
    uint8_t channel,
    const DmaLli* lli_desc,
    CompletionCallback callback,
    uint8_t irq_type,
    bool cyclic
) noexcept {
    if (channel < DMA_START_CHANNEL || channel >= NUM_CHANNELS || !lli_desc) return false;

    abstractx::InterruptGuard guard;
    if constexpr (soc::kDmaSelfTest) {
        if (!g_channels[channel].allocated) return false;   // only a channel that passed its test
    }
    g_channels[channel].callback = callback;
    g_channels[channel].cyclic = cyclic;

    // Per channel: bit0 half package, bit1 package end, bit2 queue end.
    clic::enable(clic::kLineDma);
    irq_clear(channel);
    irq_set(channel, irq_type);

    // The DMAC fetches the descriptor by physical address ([SPEC-E906-HAL-01]).
    // Hardware ignores writes to LLI_ADDR if channel is already enabled.
    DMA_CHAN_ENABLE_REG(channel) = 0;
    DMA_CHAN_PAUSE_REG(channel) = 0;
    DMA_CHAN_LLI_ADDR_REG(channel) = pa(lli_desc);
    DMA_CHAN_ENABLE_REG(channel) = 1;

    return true;
}

// @impl [SPEC-E906-HAL-01] targets/allwinner_e906/SPECIFICATION.md
void DmaController::stop_transfer(uint8_t channel) noexcept {
    if (channel >= NUM_CHANNELS) return;

    abstractx::InterruptGuard guard;
    if constexpr (soc::kDmaSelfTest) {
        if (!s_ready) return;   // never write an unclocked DMAC
    }
    DMA_CHAN_ENABLE_REG(channel) = 0;

    // Disable IRQ for channel (this core's channels only)
    if (channel >= DMA_START_CHANNEL) {
        irq_set(channel, 0);
    }
}

bool DmaController::is_busy(uint8_t channel) noexcept {
    if (channel >= NUM_CHANNELS) return false;
    if constexpr (soc::kDmaSelfTest) {
        if (!s_ready) return false;
    }
    return (DMA_CHAN_ENABLE_REG(channel) & 1) != 0;
}

// @impl [SPEC-E906-HAL-01] [SPEC-E906-HAL-02] targets/allwinner_e906/SPECIFICATION.md
uint32_t DmaController::current_dst_pa(uint8_t channel) noexcept {
    if (channel >= NUM_CHANNELS) return 0;
    if constexpr (soc::kDmaSelfTest) {
        if (!s_ready) return 0;
    }
    return DMA_CHAN_CUR_DST_REG(channel);
}

uint32_t DmaController::current_src_pa(uint8_t channel) noexcept {
    if (channel >= NUM_CHANNELS) return 0;
    if constexpr (soc::kDmaSelfTest) {
        if (!s_ready) return 0;
    }
    return DMA_CHAN_CUR_SRC_REG(channel);
}

uint32_t DmaController::pkg_num(uint8_t channel) noexcept {
    if (channel >= NUM_CHANNELS) return 0;
    if constexpr (soc::kDmaSelfTest) {
        if (!s_ready) return 0;
    }
    return DMA_CHAN_PKG_NUM_REG(channel);
}

// @impl [SPEC-E906-HAL-01] targets/allwinner_e906/SPECIFICATION.md
void DmaController::handle_irq() noexcept {
    if constexpr (soc::kDmaIrqPerChan) {
        // @impl [SPEC-E902-HAL-04] targets/allwinner_e902/SPECIFICATION.md
        // One enable/pending pair per channel. Only channels handed out are read: the others have
        // their enables at 0 (init, self-test), so they cannot hold the line.
        for (uint8_t ch = DMA_START_CHANNEL; ch < NUM_CHANNELS; ++ch) {
            if (!g_channels[ch].allocated) continue;
            const uint32_t stat = DMA_CHAN_IRQ_PEND_REG(ch) & 0x0FU;
            if (stat == 0) continue;
            DMA_CHAN_IRQ_PEND_REG(ch) = stat;
            // Half/package bits latch even when not enabled; act on enabled ones only.
            const uint32_t ch_stat = stat & DMA_CHAN_IRQ_EN_REG(ch);
            if (ch_stat == 0) continue;
            const bool success = (ch_stat & 0x06U) != 0;   // package / queue end
            auto cb = g_channels[ch].callback;
            if (!g_channels[ch].cyclic) {  // a ring keeps running and keeps its callback
                g_channels[ch].callback = {};
                DMA_CHAN_ENABLE_REG(ch) = 0;
            }
            if (cb.is_valid()) {
                cb(ch, success);
            }
        }
        return;
    }
    // Only channels 8..15 are the E906's; acknowledging register 0 would steal
    // Linux's completions ([SPEC-E906-HAL-01]).
    const uint32_t stat1 = DMA_IRQ_STAT_REG1;
    DMA_IRQ_STAT_REG1 = stat1;
    // The DMAC latches half/package bits of types that are not enabled; act on enabled ones only.
    // @impl [SPEC-E906-HAL-01] targets/allwinner_e906/SPECIFICATION.md
    const uint32_t pend1 = stat1 & DMA_IRQ_EN_REG1;

    for (uint8_t ch = DMA_START_CHANNEL; ch < NUM_CHANNELS; ++ch) {
        const uint32_t ch_stat = (pend1 >> ((ch - 8) * 4)) & 0x0F;
        if (ch_stat != 0) {
            const bool success = (ch_stat & 0x02) != 0 || (ch_stat & 0x04) != 0;  // package / queue end
            auto cb = g_channels[ch].callback;
            if (!g_channels[ch].cyclic) {  // a ring keeps running and keeps its callback
                g_channels[ch].callback = {};
                DMA_CHAN_ENABLE_REG(ch) = 0;
            }
            if (cb.is_valid()) {
                cb(ch, success);
            }
        }
    }
}

} // namespace hal

// Weak alias override from irq_dispatcher.cpp
extern "C" __attribute__((section(".fastcode")))
void fc_dma_isr() noexcept {
    hal::DmaController::handle_irq();
}
