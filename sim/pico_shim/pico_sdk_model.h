/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host stand-in for the pico-sdk calls used by targets/pico2w_rp2350/src/hal_uart.cpp: a behavioural
 * model of the RP2350 UART (PL011) with 32-entry FIFOs, one NVIC line and the SDK alarm list
 * ([SPEC-PICO-HAL-05]). The test plays the wire: rx(), rx_idle(), tx_shift(), then run_irqs().
 * Register facts: RP2350 datasheet and Arm PL011 TRM. No timing: "idle" is an explicit event.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>

using uint = unsigned int;

// ---- register bits used by the driver -----------------------------------------------------------
#define UART_UARTDR_DATA_BITS 0x0ffu
#define UART_UARTDR_FE_BITS 0x100u
#define UART_UARTDR_PE_BITS 0x200u
#define UART_UARTDR_BE_BITS 0x400u
#define UART_UARTDR_OE_BITS 0x800u
#define UART_UARTIFLS_RXIFLSEL_LSB 3u
#define UART_UARTIMSC_RXIM_BITS 0x010u
#define UART_UARTIMSC_TXIM_BITS 0x020u
#define UART_UARTIMSC_RTIM_BITS 0x040u
#define UART_UARTIMSC_OEIM_BITS 0x400u
#define UART_UARTMIS_RXMIS_BITS 0x010u
#define UART_UARTMIS_TXMIS_BITS 0x020u
#define UART_UARTMIS_RTMIS_BITS 0x040u
#define UART_UARTMIS_OEMIS_BITS 0x400u
#define UART_UARTICR_RTIC_BITS 0x040u
#define UART_UARTICR_OEIC_BITS 0x400u

namespace pico_model {

inline void fail(const char* what) {
    std::fprintf(stderr, "pico model: %s\n", what);
    std::exit(1);
}

struct Uart {
    static constexpr size_t kDepth = 32;
    std::deque<uint32_t> rx_fifo;
    std::deque<uint8_t>  tx_fifo;
    std::vector<uint8_t> wire;      // bytes that left the TX pin
    uint32_t ris{0}, imsc{0}, ifls{0x12};
    bool     overrun{false};        // copied into the next character's DR.OE
    uint32_t baud{0};

    static size_t level(uint32_t sel) {   // 1/8, 1/4, 1/2, 3/4, 7/8 of 32
        constexpr size_t k[] = {4, 8, 16, 24, 28};
        return sel < 5 ? k[sel] : 0;
    }
    size_t rx_level() const { return level((ifls >> 3) & 7U); }
    size_t tx_level() const { return level(ifls & 7U); }

    uint32_t read_dr() {
        if (rx_fifo.empty()) fail("UARTDR read with the receive FIFO empty");
        const uint32_t v = rx_fifo.front();
        rx_fifo.pop_front();
        if (rx_fifo.size() < rx_level()) ris &= ~UART_UARTMIS_RXMIS_BITS;
        if (rx_fifo.empty()) ris &= ~UART_UARTMIS_RTMIS_BITS;
        return v;
    }
    void write_dr(uint8_t b) {
        if (tx_fifo.size() >= kDepth) fail("UARTDR written with the transmit FIFO full");
        tx_fifo.push_back(b);
        if (tx_fifo.size() > tx_level()) ris &= ~UART_UARTMIS_TXMIS_BITS;
    }
};

struct Nvic {
    void (*handler)(){nullptr};
    bool     enabled{false};
    bool     pending{false};
    bool     active{false};
    uint32_t taken{0};
};

struct Alarm {
    int32_t  id;
    uint64_t at_us;
    int64_t (*cb)(int32_t, void*);
    void*    ctx;
};

inline Uart               uart;
inline Nvic               nvic;
inline std::vector<Alarm> alarms;
inline int32_t            next_alarm{1};
inline bool               alarms_free{true};
inline uint64_t           now_us{1000};
inline uint32_t           sev_count{0};

// Take the interrupt while the line is asserted, as the NVIC does for a level interrupt.
inline void run_irqs() {
    for (int i = 0; nvic.enabled && (nvic.pending || (uart.ris & uart.imsc) != 0U); ++i) {
        if (i == 1000) fail("interrupt storm");
        nvic.pending = false;
        nvic.active = true;
        ++nvic.taken;
        nvic.handler();
        nvic.active = false;
    }
}

// One character arrives; `errs` = UARTDR error bits. The interrupt is not served here.
inline void rx(uint8_t b, uint32_t errs = 0) {
    if (uart.rx_fifo.size() >= Uart::kDepth) {
        uart.overrun = true;
        uart.ris |= UART_UARTMIS_OEMIS_BITS;
        return;
    }
    uart.rx_fifo.push_back(b | errs | (uart.overrun ? UART_UARTDR_OE_BITS : 0U));
    uart.overrun = false;
    if (uart.rx_fifo.size() >= uart.rx_level()) uart.ris |= UART_UARTMIS_RXMIS_BITS;
}
// 32 bit periods without a character: the time-out needs a non-empty FIFO.
inline void rx_idle() {
    if (!uart.rx_fifo.empty()) uart.ris |= UART_UARTMIS_RTMIS_BITS;
}
// The shifter sends up to n bytes; the TX interrupt is raised on the way down through its level.
inline void tx_shift(size_t n) {
    for (; n != 0 && !uart.tx_fifo.empty(); --n) {
        uart.wire.push_back(uart.tx_fifo.front());
        uart.tx_fifo.pop_front();
        if (uart.tx_fifo.size() == uart.tx_level()) uart.ris |= UART_UARTMIS_TXMIS_BITS;
    }
}
inline void advance_us(uint64_t us) {
    now_us += us;
    for (size_t i = 0; i < alarms.size();) {
        if (alarms[i].at_us > now_us) { ++i; continue; }
        const Alarm a = alarms[i];
        alarms.erase(alarms.begin() + static_cast<std::ptrdiff_t>(i));
        (void)a.cb(a.id, a.ctx);
    }
}

// ---- registers with side effects ----------------------------------------------------------------
struct RegDr {
    operator uint32_t() const { return uart.read_dr(); }
    void operator=(uint32_t v) { uart.write_dr(static_cast<uint8_t>(v)); }
};
struct RegMis { operator uint32_t() const { return uart.ris & uart.imsc; } };
struct RegIcr { void operator=(uint32_t v) { uart.ris &= ~v; } };
struct RegImsc {
    operator uint32_t() const { return uart.imsc; }
    void operator=(uint32_t v) { uart.imsc = v; }
};
struct RegIfls {
    operator uint32_t() const { return uart.ifls; }
    void operator=(uint32_t v) { uart.ifls = v; }
};

} // namespace pico_model

struct uart_hw_t {
    pico_model::RegDr   dr;
    pico_model::RegMis  mis;
    pico_model::RegIcr  icr;
    pico_model::RegImsc imsc;
    pico_model::RegIfls ifls;
};
inline uart_hw_t pico_model_uart0_hw;

// ---- hardware/uart.h ----------------------------------------------------------------------------
using uart_inst_t = uart_hw_t;
#define uart0 (&pico_model_uart0_hw)
enum uart_parity_t { UART_PARITY_NONE, UART_PARITY_EVEN, UART_PARITY_ODD };

inline uart_hw_t* uart_get_hw(uart_inst_t* u) { return u; }
inline uint uart_init(uart_inst_t*, uint baud) {   // resets the block: FIFOs, masks and levels
    if (pico_model::nvic.enabled) pico_model::fail("uart_init() with the interrupt enabled");
    std::vector<uint8_t> wire = pico_model::uart.wire;
    pico_model::uart = pico_model::Uart{};
    pico_model::uart.wire = wire;
    pico_model::uart.baud = baud;
    return baud;
}
inline uint uart_set_baudrate(uart_inst_t*, uint baud) {   // divisors only
    pico_model::uart.baud = baud;
    return baud;
}
inline void uart_set_hw_flow(uart_inst_t*, bool, bool) {}
inline void uart_set_format(uart_inst_t*, uint, uint, uart_parity_t) {}
inline void uart_set_fifo_enabled(uart_inst_t*, bool) {}
inline bool uart_is_readable(uart_inst_t*) { return !pico_model::uart.rx_fifo.empty(); }
inline bool uart_is_writable(uart_inst_t*) { return pico_model::uart.tx_fifo.size() < pico_model::Uart::kDepth; }
inline void uart_putc_raw(uart_inst_t* u, char c) { u->dr = static_cast<uint8_t>(c); }
inline char uart_getc(uart_inst_t* u) { return static_cast<char>(static_cast<uint32_t>(u->dr)); }
// The SDK call rewrites the whole mask and both trigger levels.
inline void uart_set_irq_enables(uart_inst_t* u, bool rx, bool tx) {
    u->imsc = (rx ? 0x050U : 0U) | (tx ? 0x020U : 0U);
    if (rx) u->ifls = u->ifls & ~0x38U;
    if (tx) u->ifls = u->ifls & ~0x07U;
}
inline void hw_set_bits(pico_model::RegImsc* r, uint32_t m) { *r = *r | m; }
inline void hw_clear_bits(pico_model::RegImsc* r, uint32_t m) { *r = *r & ~m; }

// ---- hardware/irq.h, hardware/gpio.h, hardware/sync.h ---------------------------------------------
using irq_handler_t = void (*)();
constexpr uint UART0_IRQ = 33;
inline void irq_set_exclusive_handler(uint, irq_handler_t h) { pico_model::nvic.handler = h; }
inline void irq_set_enabled(uint, bool on) {   // enabling clears a stale pending bit first
    if (on) pico_model::nvic.pending = false;
    pico_model::nvic.enabled = on;
}
inline void irq_set_pending(uint) {
    pico_model::nvic.pending = true;
    pico_model::run_irqs();
}
enum gpio_function_t { GPIO_FUNC_UART = 2 };
inline void gpio_set_function(uint, gpio_function_t) {}
inline void __sev() { ++pico_model::sev_count; }

// ---- pico/time.h ----------------------------------------------------------------------------------
using absolute_time_t = uint64_t;
using alarm_id_t = int32_t;
using alarm_callback_t = int64_t (*)(alarm_id_t, void*);
inline uint64_t time_us_64() { return pico_model::now_us; }
inline absolute_time_t get_absolute_time() { return pico_model::now_us; }
inline absolute_time_t from_us_since_boot(uint64_t us) { return us; }
inline uint32_t to_ms_since_boot(absolute_time_t t) { return static_cast<uint32_t>(t / 1000U); }
inline void sleep_us(uint64_t us) { pico_model::advance_us(us); }
inline void sleep_ms(uint32_t ms) { pico_model::advance_us(uint64_t{ms} * 1000U); }
inline alarm_id_t add_alarm_at(absolute_time_t t, alarm_callback_t cb, void* ctx, bool fire_if_past) {
    if (!pico_model::alarms_free) return -1;
    if (t <= pico_model::now_us) {
        if (fire_if_past) (void)cb(0, ctx);
        return 0;
    }
    pico_model::alarms.push_back({pico_model::next_alarm, t, cb, ctx});
    return pico_model::next_alarm++;
}
inline bool cancel_alarm(alarm_id_t id) {
    for (size_t i = 0; i < pico_model::alarms.size(); ++i) {
        if (pico_model::alarms[i].id != id) continue;
        pico_model::alarms.erase(pico_model::alarms.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
    }
    return false;
}
