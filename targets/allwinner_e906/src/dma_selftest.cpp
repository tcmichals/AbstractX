/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * DMA channel self-test for chips whose DMAC nobody has run from this core (soc::kDmaSelfTest;
 * the A733's DMAC0 from the E902). Not built for the T527.
 * @impl [SPEC-E902-HAL-04] targets/allwinner_e902/SPECIFICATION.md
 */

#include "hal/dma.hpp"
#include "hal/clic.hpp"
#include "hal/timer.hpp"

namespace hal {

namespace {

constexpr uint32_t kBytes = 32;
constexpr uint64_t kCopyUs = 500;   // a 32-byte copy takes microseconds
constexpr uint64_t kLineUs = 50;    // pending bit cleared -> line low
constexpr uint32_t kMaxPolls = 2000;

// In .bss, which is SRAM A2 on the E902: the copy proves the DMAC reaches the memory the UART ring is in.
alignas(4) uint8_t s_src[kBytes];
alignas(4) uint8_t s_dst[kBytes];
alignas(4) DmaLli s_lli;
uint8_t s_round = 0;

bool line_pending() noexcept {
    return clic::pending(soc::kLineDma) || (soc::kLineDmaAlt != 0 && clic::pending(soc::kLineDmaAlt));
}

} // namespace

bool dma_self_test(uint8_t channel, bool line_proven) noexcept {
    // A running channel of this firmware may hold the line; then only the data and the channel's bit
    // count. Before any channel has passed, a line that is already up cannot be judged: fail.
    const bool line_free = !line_pending();
    if (!line_free && !line_proven) return false;

    ++s_round;
    for (uint32_t i = 0; i < kBytes; ++i) {
        s_src[i] = static_cast<uint8_t>(i * 7U + channel * 31U + s_round);
        s_dst[i] = static_cast<uint8_t>(~s_src[i]);
    }
    s_lli.cfg = DmaController::build_cfg(soc::kDmaMemPort, DMA_BURST_1, DMA_WIDTH_8, DMA_MODE_LINEAR,
                                         soc::kDmaMemPort, DMA_BURST_1, DMA_WIDTH_8, DMA_MODE_LINEAR);
    s_lli.src = DmaController::pa(s_src);
    s_lli.dst = DmaController::pa(s_dst);
    s_lli.len = kBytes;
    s_lli.para = 0;
    s_lli.p_lli_next = LLI_LAST_ITEM;

    DMA_CHAN_ENABLE_REG(channel) = 0;
    DMA_CHAN_PAUSE_REG(channel) = 0;
    DmaController::irq_clear(channel);
    DmaController::irq_set(channel, DMA_IRQ_QUEUE);
    DMA_CHAN_LLI_ADDR_REG(channel) = DmaController::pa(&s_lli);
    DMA_CHAN_ENABLE_REG(channel) = 1;

    // Bounded twice: by time, and by a poll count in case the timer's clock is off.
    uint64_t deadline = Timer::get_ticks() + kCopyUs * Timer::TICKS_PER_US;
    bool done = false;
    for (uint32_t polls = 0; !done && polls < kMaxPolls && Timer::get_ticks() < deadline; ++polls) {
        done = (DmaController::irq_pending(channel) & DMA_IRQ_QUEUE) != 0;
    }

    const bool raised = line_pending();
    DMA_CHAN_ENABLE_REG(channel) = 0;
    DmaController::irq_set(channel, 0);
    DmaController::irq_clear(channel);

    bool same = done;
    for (uint32_t i = 0; same && i < kBytes; ++i) {
        same = s_dst[i] == s_src[i];
    }
    if (!same) return false;
    if (!line_free) return true;
    if (!raised) return false;

    // A line that stays up after its cause is cleared would be taken again and again once enabled.
    deadline = Timer::get_ticks() + kLineUs * Timer::TICKS_PER_US;
    bool low = false;
    for (uint32_t polls = 0; !low && polls < kMaxPolls && Timer::get_ticks() < deadline; ++polls) {
        low = !line_pending();
    }
    return low;
}

} // namespace hal
