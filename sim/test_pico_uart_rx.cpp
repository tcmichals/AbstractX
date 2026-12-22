/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pico 2 W UART0 driver (targets/pico2w_rp2350/src/hal_uart.cpp, built with PICO_ON_DEVICE) against
 * the PL011 / SDK model in sim/pico_shim: receive ring, end of frame, wrap, overrun, line errors,
 * read deadline, one consumer, init while a read waits, and the send queue beside it.
 *
 * @verifies [SPEC-PICO-HAL-05] PicoUart rx_ring read_async on_irq_from_isr poll_deadline read init
 * @verifies [SPEC-PICO-HAL-01] PicoUart write tx_dropped (UART send queue)
 */
#include "abstractx_pico.hpp"
#include "applib/drivers/gps/ublox_gps.hpp"
#include "asp_coro.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

using namespace abstractx::hal;
using abstractx::Dispatcher;
using abstractx::coro::Task;
namespace model = pico_model;

// Executor debug check (builds without NDEBUG): a post from the wrong context asserts.
int abstractx::hal::in_isr() noexcept { return model::nvic.active ? 1 : 0; }

namespace {

PicoUart dut;

struct Got {
    int                  done{0};
    UartStatus           status{UartStatus::Ok};
    std::vector<uint8_t> bytes;
    size_t               second{0};
    uint32_t             dropped{0};
    uint8_t              errors{0};
};
Got g;

Task<void> reader(size_t min, uint32_t timeout_us) {
    const UartRxView v = co_await dut.read_async(min, timeout_us);
    g.status = v.status;
    g.bytes.assign(v.first.begin(), v.first.end());
    g.bytes.insert(g.bytes.end(), v.second.begin(), v.second.end());
    g.second = v.second.size();
    g.dropped = v.dropped;
    g.errors = v.line_errors;
    (void)dut.release_rx(v.size());
    ++g.done;
}

void pump() {
    while (Dispatcher::has_pending_resumes()) Dispatcher::process();
}

uint8_t g_seq = 0;
std::vector<uint8_t> make_frame(size_t n) {
    std::vector<uint8_t> f(n);
    for (auto& b : f) b = g_seq++;
    return f;
}

// Bytes on the wire; the interrupt is served after every `late` bytes.
void send(const std::vector<uint8_t>& f, size_t late = 1) {
    size_t i = 0;
    for (uint8_t b : f) {
        model::rx(b);
        if (++i % late == 0) model::run_irqs();
    }
    model::run_irqs();
}
void end_frame() {
    model::rx_idle();
    model::run_irqs();
}

// Before any coroutine reads: polled calls take the bytes, a full ring counts what it lost.
void test_polled() {
    dut.init(115200);
    CHECK(dut.rx_ring() != nullptr && model::uart.baud == 115200);
    const auto f = make_frame(20);
    send(f);
    end_frame();
    uint8_t b = 0;
    CHECK(dut.read_byte(b) && b == f[0]);
    uint8_t rest[64];
    CHECK(dut.read(rest) == 19 && std::memcmp(rest, &f[1], 19) == 0);
    CHECK(!dut.read_byte(b));

    send(make_frame(1000));
    end_frame();
    std::vector<uint8_t> all(1024);
    const size_t n = dut.read(all);
    CHECK(n > 0 && n <= 512 && dut.rx_dropped() == 1000 - n);
    CHECK(all[n - 1] == static_cast<uint8_t>(g_seq - 1));   // the newest bytes are kept

    send(make_frame(9));
    end_frame();
    dut.init(9600);
    CHECK(!dut.read_byte(b));   // init discards unread polled bytes
}

// A frame split over several interrupts: nothing before the time-out, then all of it.
void test_split_frame() {
    auto t = reader(400, 0);
    t.resume();
    const auto f = make_frame(37);
    const uint32_t irqs = model::nvic.taken;
    send(f);
    CHECK(model::nvic.taken - irqs >= 4);
    pump();
    CHECK(g.done == 0);
    end_frame();
    pump();
    CHECK(g.done == 1 && g.status == UartStatus::Ok && g.bytes == f && g.errors == 0 && g.dropped == 0);
}

// Every length ends with an end of frame, also when the last byte is the one that hits the trigger,
// and when the interrupt is served late. 1000+ frames: the ring wraps, nothing grows.
void test_every_length_and_wrap() {
    size_t high_water = 0;
    int wrapped = 0;
    for (int round = 0; round < 12; ++round) {
        const size_t late = static_cast<size_t>(round % 6) * 5 + 1;   // 1, 6, ... 26 bytes
        for (size_t len = 1; len <= 100; ++len) {
            const int before = g.done;
            auto t = reader(400, 0);
            t.resume();
            const auto f = make_frame(len);
            send(f, late);
            end_frame();
            pump();
            CHECK(g.done == before + 1);
            CHECK(g.bytes == f && g.dropped == 0);
            if (g.second != 0) ++wrapped;
        }
        if (round == 0) high_water = abstractx::coro::coro_pool_high_water();
    }
    CHECK(wrapped > 20);
    CHECK(abstractx::coro::coro_pool_high_water() == high_water && Dispatcher::dropped_resumes() == 0);
    CHECK(model::uart.rx_fifo.empty() && dut.rx_stats().overrun == 0);
}

// A reader that wants a few bytes is woken by the level interrupt, before the end of the frame.
void test_min_bytes() {
    const int before = g.done;
    auto t = reader(1, 0);
    t.resume();
    const auto f = make_frame(8);
    send(f);
    pump();
    CHECK(g.done == before + 1 && g.bytes.size() == 7);   // one byte stays for the time-out
    end_frame();
    auto t2 = reader(1, 0);
    t2.resume();
    pump();
    CHECK(g.done == before + 2 && g.bytes.size() == 1 && g.bytes[0] == f[7]);
}

// The FIFO overran: 32 bytes kept, one overrun counted although DR.OE comes with a later byte.
void test_fifo_overrun() {
    const auto f = make_frame(40);
    send(f, 1000);
    end_frame();
    auto t = reader(1, 0);
    t.resume();
    pump();
    CHECK(g.bytes == std::vector<uint8_t>(f.begin(), f.begin() + 32));
    CHECK(g.errors == UartLineError::Overrun && dut.rx_stats().overrun == 1);
    send(make_frame(1));
    end_frame();
    auto t2 = reader(1, 0);
    t2.resume();
    pump();
    CHECK(g.bytes.size() == 1 && g.errors == 0 && dut.rx_stats().overrun == 1);
}

// The reader was away: the oldest bytes are dropped and counted, the newest delivered.
void test_ring_overrun() {
    const uint32_t before = dut.rx_stats().dropped_bytes;
    const auto f = make_frame(700);
    send(f);
    end_frame();
    auto t = reader(1, 0);
    t.resume();
    pump();
    CHECK(g.dropped > 0 && g.dropped + g.bytes.size() == 700);
    CHECK(std::equal(g.bytes.rbegin(), g.bytes.rend(), f.rbegin()));
    CHECK(dut.rx_stats().dropped_bytes == before + g.dropped);
}

void test_line_errors() {
    const UartRxStats s0 = dut.rx_stats();
    const auto one = [](uint32_t dr_bits) {
        model::rx('a');
        model::rx('b', dr_bits);
        model::rx('c');
        end_frame();
        auto t = reader(1, 0);
        t.resume();
        pump();
        CHECK(g.bytes.size() == 3);
        return g.errors;
    };
    CHECK(one(UART_UARTDR_FE_BITS) == UartLineError::Framing);
    CHECK(one(UART_UARTDR_PE_BITS) == UartLineError::Parity);
    CHECK(one(UART_UARTDR_BE_BITS | UART_UARTDR_FE_BITS) == UartLineError::Break);
    CHECK(one(0) == 0);   // reported once
    const UartRxStats s = dut.rx_stats();
    CHECK(s.framing == s0.framing + 1 && s.parity == s0.parity + 1 && s.breaks == s0.breaks + 1 &&
          s.overrun == s0.overrun);
}

void test_deadline() {
    for (const bool alarm : {true, false}) {
        model::alarms_free = alarm;
        const int before = g.done;
        auto t = reader(400, 5000);
        t.resume();
        send(make_frame(8));
        const uint32_t sev = model::sev_count;
        model::advance_us(4999);
        dut.poll_deadline();
        pump();
        CHECK(g.done == before && model::sev_count == sev);
        model::advance_us(1);
        CHECK(model::sev_count == sev + (alarm ? 1U : 0U));   // wakes a wfe idle
        CHECK(!Dispatcher::has_pending_resumes());            // the alarm itself ends nothing
        const uint32_t irqs = model::nvic.taken;
        dut.poll_deadline();
        CHECK(model::nvic.taken == irqs + 1);   // ended in interrupt context ([SPEC-ARCH-16])
        pump();
        CHECK(g.done == before + 1 && g.status == UartStatus::Timeout && g.bytes.size() == 7);
        end_frame();   // the byte left in the FIFO
        auto rest = reader(1, 0);
        rest.resume();
        pump();
        CHECK(g.bytes.size() == 1);
    }
    model::alarms_free = true;

    // Data first: the old deadline must not end the next read.
    auto t = reader(1, 5000);
    t.resume();
    send(make_frame(1));
    end_frame();
    pump();
    CHECK(g.status == UartStatus::Ok);
    const int before = g.done;
    auto t2 = reader(1, 0);
    t2.resume();
    model::advance_us(6000);
    dut.poll_deadline();
    pump();
    CHECK(g.done == before);
    send(make_frame(1));
    end_frame();
    pump();
    CHECK(g.done == before + 1 && g.status == UartStatus::Ok);
}

// One consumer: with a coroutine on the ring, the polled calls get nothing and take nothing.
void test_one_consumer() {
    const auto f = make_frame(5);
    send(f);
    end_frame();
    uint8_t b = 0;
    uint8_t buf[8];
    CHECK(!dut.read_byte(b) && dut.read(buf) == 0);
    auto t = reader(1, 0);
    t.resume();
    pump();
    CHECK(g.bytes == f);
}

// A baud change while a read waits: the read still ends with the next frame.
// set_baud_rate(): the new rate; masks, a waiting read and bytes already received stay
void test_baud_change() {
    const int before = g.done;
    auto t = reader(400, 0);
    t.resume();
    const auto f = make_frame(20);
    send(std::vector<uint8_t>(f.begin(), f.begin() + 10));
    CHECK(dut.set_baud_rate(9600) && model::uart.baud == 9600);
    CHECK(!dut.set_baud_rate(0) && model::uart.baud == 9600);
    send(std::vector<uint8_t>(f.begin() + 10, f.end()));
    end_frame();
    pump();
    CHECK(g.done == before + 1 && g.bytes == f);
}

void test_init_while_waiting() {
    const int before = g.done;
    auto t = reader(400, 0);
    t.resume();
    dut.init(38400);
    const auto f = make_frame(12);
    send(f);
    end_frame();
    pump();
    CHECK(g.done == before + 1 && g.bytes == f);
}

// Transmit drains in order and does not disturb the receive interrupts.
void test_transmit() {
    const uint32_t imsc = model::uart.imsc;
    const uint32_t ifls = model::uart.ifls;
    model::uart.wire.clear();
    std::vector<uint8_t> msg(200);
    for (size_t i = 0; i < msg.size(); ++i) msg[i] = static_cast<uint8_t>(i * 7);
    CHECK(dut.write(msg) == msg.size());
    CHECK(model::uart.imsc == (imsc | UART_UARTIMSC_TXIM_BITS) && model::uart.ifls == ifls);
    const int before = g.done;
    auto t = reader(400, 0);
    t.resume();
    const auto f = make_frame(50);
    for (uint8_t b : f) {   // both directions at once
        model::rx(b);
        model::tx_shift(5);
        model::run_irqs();
    }
    end_frame();
    pump();
    CHECK(g.done == before + 1 && g.bytes == f);
    CHECK(model::uart.wire == msg && model::uart.imsc == imsc);

    const uint32_t dropped = dut.tx_dropped();
    const std::vector<uint8_t> big(1000, 0x55);
    const size_t taken = dut.write(big);
    CHECK(taken < big.size() && dut.tx_dropped() == dropped + 1);   // stops at the first that does not fit
    model::uart.wire.clear();
    for (int i = 0; i < 1000; ++i) { model::tx_shift(5); model::run_irqs(); }
    CHECK(model::uart.wire.size() == taken);
}

applib::drivers::gps::GpsFix g_fix{};
Task<void> one_fix(applib::drivers::gps::UbloxGps& gps) { g_fix = co_await gps.next_fix_async(); }

// The reason for the ring: a NAV-PVT frame on the wire becomes a fix.
void test_gps() {
    std::vector<uint8_t> p{0xB5, 0x62, 0x01, 0x07, 92, 0};
    std::vector<uint8_t> body(92, 0);
    body[20] = 3;
    body[21] = 1;
    body[23] = 12;
    const int32_t lat = 473977418;
    std::memcpy(&body[28], &lat, 4);
    p.insert(p.end(), body.begin(), body.end());
    uint8_t a = 0, b = 0;
    for (size_t i = 2; i < p.size(); ++i) {
        a = static_cast<uint8_t>(a + p[i]);
        b = static_cast<uint8_t>(b + a);
    }
    p.push_back(a);
    p.push_back(b);

    applib::drivers::gps::UbloxGps gps(dut);
    gps.init(9600);
    auto t = one_fix(gps);
    t.resume();
    for (uint8_t c : p) {
        model::rx(c);
        model::run_irqs();
        pump();
    }
    end_frame();
    pump();
    CHECK(g_fix.valid && g_fix.lat_1e7 == lat && g_fix.satellites == 12);
}

} // namespace

int main() {
    CHECK(!PicoUart{}.set_baud_rate(9600));   // before init(): refused, not a silent success
    test_polled();                  // first: before a coroutine claims the ring
    test_split_frame();
    test_every_length_and_wrap();
    test_min_bytes();
    test_fifo_overrun();
    test_ring_overrun();
    test_line_errors();
    test_deadline();
    test_one_consumer();
    test_init_while_waiting();
    test_baud_change();
    test_transmit();
    test_gps();
    std::printf("test_pico_uart_rx: all checks passed (%d reads, %u interrupts)\n", g.done, model::nvic.taken);
    return 0;
}
