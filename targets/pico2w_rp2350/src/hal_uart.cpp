/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX RP2350 / Pico 2 HAL UART Implementation
 * --------------------------------------------------
 * Strict 100% ISR and DMA Invariant:
 * - Non-blocking TX using TX FIFO interrupt & SPSC ring buffer
 * - Non-blocking RX: level + time-out interrupt into the receive ring ([SPEC-PICO-HAL-05])
 * - ZERO POLLING / ZERO BUSY-WAIT LOOPS
 */

#include "abstractx_pico.hpp"
#include "hal/ports.hpp"

#ifdef PICO_ON_DEVICE
#include "hardware/uart.h"
#include "hardware/irq.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "pico/time.h"
#endif

namespace abstractx::hal {

#ifdef PICO_ON_DEVICE
// shared: init() writes it with UART0_IRQ disabled, UART0_IRQ reads it; same core
static PicoUart* g_active_uart_instance = nullptr;

static void uart0_irq_handler() {
    if (g_active_uart_instance) g_active_uart_instance->on_irq_from_isr();
}

// [SPEC-PICO-HAL-05] The 32-byte FIFO interrupts at 1/4; the handler leaves a byte for the time-out.
constexpr size_t   kFifoBytes   = 32;
constexpr size_t   kRxTrigger   = 8;
constexpr uint32_t kIflsRx8Tx4  = 1u << UART_UARTIFLS_RXIFLSEL_LSB;   // RX >= 1/4 full, TX <= 1/8 full
constexpr uint32_t kImscReceive = UART_UARTIMSC_RXIM_BITS | UART_UARTIMSC_RTIM_BITS | UART_UARTIMSC_OEIM_BITS;
#endif

// @impl [SPEC-PICO-HAL-05] targets/pico2w_rp2350/SPECIFICATION.md
void PicoUart::init(uint32_t baudrate) {
#ifdef PICO_ON_DEVICE
    irq_set_enabled(UART0_IRQ, false);   // init again: no handler while the block is reset
    uart_init(uart0, baudrate);
    static_assert(::hal::ports::kUart0.instance == 0, "uart0 here is ports::kUart0");
    gpio_set_function(::hal::ports::kUart0.tx_pin, GPIO_FUNC_UART);   // [SPEC-PICO-HAL-04]
    gpio_set_function(::hal::ports::kUart0.rx_pin, GPIO_FUNC_UART);

    uart_set_hw_flow(uart0, false, false);
    uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(uart0, true);

    uint8_t discard[64];
    while (read(discard) != 0) {}        // unread polled bytes; nothing once a coroutine reads the ring
    tx_queue_.clear();

    g_active_uart_instance = this;

    uart_get_hw(uart0)->ifls = kIflsRx8Tx4;
    uart_get_hw(uart0)->imsc = kImscReceive;

    // Enabled on the calling core: the reader's core ([SPEC-PICO-CORE-01])
    irq_set_exclusive_handler(UART0_IRQ, uart0_irq_handler);
    irq_set_enabled(UART0_IRQ, true);
#else
    (void)baudrate;
#endif
}

// @impl [SPEC-PICO-HAL-05] targets/pico2w_rp2350/SPECIFICATION.md (baud change)
bool PicoUart::set_baud_rate(uint32_t baudrate) {
    if (baudrate == 0) return false;
#ifdef PICO_ON_DEVICE
    if (g_active_uart_instance != this) return false;   // init() has not run
    InterruptGuard lock;
    (void)uart_set_baudrate(uart0, baudrate);   // divisors and LCR_H only: masks, FIFOs and ring stay
    return true;
#else
    return true;
#endif
}

// @impl [SPEC-PICO-HAL-01] targets/pico2w_rp2350/SPECIFICATION.md (UART send queue)
bool PicoUart::queue_byte(uint8_t ch) noexcept {
#ifdef PICO_ON_DEVICE
    InterruptGuard lock;
    // Queue empty and hardware FIFO writable: write directly (keeps byte order with the TX interrupt)
    if (tx_queue_.empty() && uart_is_writable(uart0)) {
        uart_putc_raw(uart0, static_cast<char>(ch));
        return true;
    }
    if (!tx_queue_.push(ch)) {               // full: never report a byte that was not taken
        tx_dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    hw_set_bits(&uart_get_hw(uart0)->imsc, UART_UARTIMSC_TXIM_BITS); // the TX interrupt drains the queue
    return true;
#else
    (void)ch;
    return true;
#endif
}

void PicoUart::write_byte(uint8_t ch) {
    (void)queue_byte(ch);                    // a dropped byte is counted in tx_dropped()
}

void PicoUart::puts(const char* str) {
    if (!str) return;
    while (*str) {
        if (*str == '\n') write_byte('\r');
        write_byte(static_cast<uint8_t>(*str++));
    }
}

// Returns the bytes taken; stops at the first that does not fit.
size_t PicoUart::write(std::span<const uint8_t> buffer) {
    size_t n = 0;
    for (uint8_t b : buffer) {
        if (!queue_byte(b)) break;
        ++n;
    }
    return n;
}

bool PicoUart::read_byte(uint8_t& ch) {
    return read(std::span<uint8_t>(&ch, 1)) == 1;
}

// Polled: from the ring until a coroutine reads it, then nothing (one consumer).
// @impl [SPEC-PICO-HAL-05] targets/pico2w_rp2350/SPECIFICATION.md
size_t PicoUart::read(std::span<uint8_t> buffer) {
    size_t count = 0;
    while (count < buffer.size() && !ring_.claimed()) {
        const size_t left = buffer.size() - count;
        InterruptGuard lock;   // the interrupt cannot overwrite bytes while they are copied
        const size_t n = ring_.copy_out(buffer.data() + count, left < 64 ? left : 64);
        if (n == 0) break;
        count += n;
    }
    return count;
}

// Copy up to max_bytes from the FIFO into the ring. Per byte: framing, parity, break.
// @impl [SPEC-PICO-HAL-05] targets/pico2w_rp2350/SPECIFICATION.md
void PicoUart::receive_from_isr(size_t max_bytes, bool end_of_frame) noexcept {
#ifdef PICO_ON_DEVICE
    const std::span<uint8_t> mem = ring_.dma_region();
    size_t n = 0;
    while (n < max_bytes && uart_is_readable(uart0)) {
        const uint32_t dr = uart_get_hw(uart0)->dr;
        if (dr & UART_UARTDR_BE_BITS) {   // a break also reads as a framing error: count it once
            ring_.line_error_from_isr(UartLineError::Break);
        } else {
            uint8_t errs = 0;
            if (dr & UART_UARTDR_FE_BITS) errs |= UartLineError::Framing;
            if (dr & UART_UARTDR_PE_BITS) errs |= UartLineError::Parity;
            if (errs != 0) ring_.line_error_from_isr(errs);
        }
        mem[rx_wr_ % mem.size()] = static_cast<uint8_t>(dr & UART_UARTDR_DATA_BITS);
        ++rx_wr_;
        ++n;
    }
    ring_.produced_from_isr(n, end_of_frame);
#else
    (void)max_bytes;
    (void)end_of_frame;
#endif
}

// @impl [SPEC-PICO-HAL-05] targets/pico2w_rp2350/SPECIFICATION.md
void PicoUart::on_irq_from_isr() noexcept {
#ifdef PICO_ON_DEVICE
    uart_hw_t* hw = uart_get_hw(uart0);
    const uint32_t mis = hw->mis;
    if (mis & UART_UARTMIS_OEMIS_BITS) {
        hw->icr = UART_UARTICR_OEIC_BITS;
        ring_.line_error_from_isr(UartLineError::Overrun);
    }
    if (mis & UART_UARTMIS_RTMIS_BITS) {
        hw->icr = UART_UARTICR_RTIC_BITS;       // before the reads: a later time-out is not lost
        receive_from_isr(kFifoBytes, true);
    } else if (mis & UART_UARTMIS_RXMIS_BITS) {
        receive_from_isr(kRxTrigger - 1, false);  // leaves a byte, so the time-out can end the frame
    }
    if (deadline_due_.exchange(false, std::memory_order_acquire)) {
        ring_.deadline_from_isr(deadline_token_.load(std::memory_order_relaxed));  // stale token: ignored
    }
    if (uart_is_writable(uart0)) on_tx_ready_from_isr();
#endif
}

#ifdef PICO_ON_DEVICE
// Runs on the alarm pool's core: only wakes; poll_deadline() in step() does the work.
static int64_t on_uart_deadline_alarm(alarm_id_t, void*) {
    __sev();
    abstractx::wake_from_isr();
    return 0;   // one-shot
}
#endif

// Ring hook, called when a read with a timeout suspends (reader's thread context).
// @impl [SPEC-PICO-HAL-05] targets/pico2w_rp2350/SPECIFICATION.md (read deadline)
void PicoUart::arm_deadline(void* ctx, uint32_t timeout_us, uint32_t token) noexcept {
#ifdef PICO_ON_DEVICE
    auto* self = static_cast<PicoUart*>(ctx);
    self->deadline_due_.store(false, std::memory_order_relaxed);
    self->deadline_token_.store(token, std::memory_order_relaxed);
    self->deadline_us_ = time_us_64() + timeout_us;
    self->deadline_armed_ = true;
    if (self->deadline_alarm_ > 0) (void)cancel_alarm(self->deadline_alarm_);
    self->deadline_alarm_ = add_alarm_at(from_us_since_boot(self->deadline_us_), &on_uart_deadline_alarm, nullptr, true);
#else
    (void)ctx;
    (void)timeout_us;
    (void)token;
#endif
}

// @impl [SPEC-PICO-HAL-05] targets/pico2w_rp2350/SPECIFICATION.md (read deadline)
void PicoUart::poll_deadline() noexcept {
#ifdef PICO_ON_DEVICE
    if (!deadline_armed_ || time_us_64() < deadline_us_) return;
    deadline_armed_ = false;
    deadline_alarm_ = 0;
    deadline_due_.store(true, std::memory_order_release);
    irq_set_pending(UART0_IRQ);   // the handler ends the read, in interrupt context on this core
#endif
}

void PicoUart::on_tx_ready_from_isr() noexcept {
#ifdef PICO_ON_DEVICE
    uint8_t byte = 0;
    while (uart_is_writable(uart0) && tx_queue_.pop(byte)) {
        uart_putc_raw(uart0, static_cast<char>(byte));
    }

    if (tx_queue_.empty()) {
        // Disable TX interrupt when queue is empty to prevent interrupt storm
        hw_clear_bits(&uart_get_hw(uart0)->imsc, UART_UARTIMSC_TXIM_BITS);
    }
#endif
}

} // namespace abstractx::hal
