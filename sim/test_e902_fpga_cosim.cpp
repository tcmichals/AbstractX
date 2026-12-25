// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The real E902 SPI driver and FPGA link against the real FPGA RTL, wire by wire: a model of the A733's SPI2
// (64-byte FIFO, 10 MHz, who drives IO0 and IO1) between spi.cpp and the Verilated asp_top of abstractx-fpga.
// @verifies [SPEC-E902-FPGA-01] targets/allwinner_e902/SPECIFICATION.md (FpgaLink run service seal)
// @verifies [SPEC-E902-HAL-01] targets/allwinner_e902/SPECIFICATION.md (SpiBus)
#undef NDEBUG
#include "abstractx/domain_dispatcher.hpp"
#include "hal/clic.hpp"
#include "hal/fpga_link.hpp"
#include "hal/mmio.hpp"
#include "hal/spi.hpp"
#include "hal/timer.hpp"
#include "memory_map.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <dlfcn.h>
#include <functional>
#include <map>
#include <random>
#include <vector>

using abstractx::Dispatcher;
using abstractx::Tlp64;

namespace {

// ---- the FPGA --------------------------------------------------------------------------------------------------
struct Fpga {
    void* (*open)(); int (*find)(const char*); void (*set)(void*, int, uint32_t); uint32_t (*get)(void*, int);
    void (*clock)(void*);
    void* h = nullptr;
    int cs, sclk, io0, io1, o0, o1, oe0, oe1, irq, rst;
    void load(const char* path) {
        void* so = dlopen(path, RTLD_NOW);
        if (so == nullptr) { std::puts(dlerror()); std::exit(1); }
        auto sym = [so](const char* n) { void* p = dlsym(so, n); assert(p); return p; };
        open = reinterpret_cast<decltype(open)>(sym("axf_open"));
        find = reinterpret_cast<decltype(find)>(sym("axf_find"));
        set = reinterpret_cast<decltype(set)>(sym("axf_set"));
        get = reinterpret_cast<decltype(get)>(sym("axf_get"));
        clock = reinterpret_cast<decltype(clock)>(sym("axf_clock"));
        h = open();
        auto id = [this](const char* n) { const int i = find(n); assert(i >= 0); return i; };
        cs = id("spi_cs_n"); sclk = id("spi_sclk"); io0 = id("spi_io0"); io1 = id("spi_io1");
        o0 = id("spi_io0_o"); o1 = id("spi_io1_o"); oe0 = id("spi_io0_oe"); oe1 = id("spi_io1_oe");
        irq = id("o_int_req"); rst = id("rst_n");
        set(h, find("i_uart_rx"), 1);
        set(h, cs, 1);
        reset();
    }
    void reset() {
        set(h, rst, 0);
        for (int i = 0; i < 20; ++i) clock(h);
        set(h, rst, 1);
        for (int i = 0; i < 20; ++i) clock(h);
    }
} g_fpga;

// ---- time and wires --------------------------------------------------------------------------------------------
constexpr uint64_t kFpgaPs = 9'259, kHalfPs = 50'000, kWirePs = 15'000;
uint64_t g_ps = 0, g_next_clock = 0, g_wake = ~0ULL;
struct Irq { hal::irq::Handler fn; void* ctx; };
std::map<uint32_t, Irq> g_irq;
hal::gpio_irq::Callback g_edge = nullptr;
void* g_edge_ctx = nullptr;
bool g_edge_pending = false, g_int_level = false;
bool g_unplugged = false;          // the FPGA does not answer: its outputs read 0
uint64_t g_bus_uses = 0;           // SPI register accesses
uint64_t g_clashes = 0;            // both ends drove the same wire
std::deque<std::pair<uint64_t, uint8_t>> g_from_fpga;   // (time, IO1 IO0) after the wire

struct Spi2 {
    std::map<uint32_t, uint32_t> r;
    std::deque<uint8_t> tx, rx;
    bool running = false, high = false;
    uint32_t bytes = 0;            // of this burst
    uint32_t at = 0, k = 0;        // byte, and SCLK period in it
    uint64_t next_edge = 0;
    uint8_t in = 0, out = 0, shift = 0;
    size_t deepest = 0;
    // Bytes after the single-lane count are dual, bytes after the transmit count are received (A733 manual 18.8).
    bool dual() const { return ((r.at(0x38) >> 28) & 1U) != 0 && at >= (r.at(0x38) & 0xFFFFFFU); }
    bool sending() const { return at < r.at(0x34); }
    bool reading() const { return running && dual() && !sending(); }
    uint32_t per() const { return dual() ? 4U : 8U; }
    bool cs_high() const { return (r.count(0x08) ? r.at(0x08) : 0x80U) & (1U << 7); }
} g_spi;

void wires() {
    const bool cs = g_spi.cs_high();
    g_fpga.set(g_fpga.h, g_fpga.cs, cs);
    g_fpga.set(g_fpga.h, g_fpga.sclk, g_spi.high);
    // The controller drives IO0 whenever it is not in a dual read, also between two bursts (bench, 2026-12-24).
    const bool host0 = !cs && !g_spi.reading();
    const bool host1 = !cs && g_spi.running && g_spi.dual() && !g_spi.reading();
    const bool oe0 = g_fpga.get(g_fpga.h, g_fpga.oe0) != 0, oe1 = g_fpga.get(g_fpga.h, g_fpga.oe1) != 0;
    if ((host0 && oe0) || (host1 && oe1)) ++g_clashes;           // @rule TURN-1 TURN-2 TURN-3
    g_fpga.set(g_fpga.h, g_fpga.io0, host0 ? g_spi.out & 1U : 0U);
    g_fpga.set(g_fpga.h, g_fpga.io1, host1 ? g_spi.out >> 1 : 0U);
}

void put_out() {                   // the bits of this SCLK period
    const uint32_t k = g_spi.k;
    if (!g_spi.sending()) { g_spi.out = 0; return; }
    if (k == 0) {
        assert(!g_spi.tx.empty());                               // the driver was too late
        g_spi.shift = g_spi.tx.front();
        g_spi.tx.pop_front();
    }
    const uint8_t b = g_spi.shift;
    g_spi.out = g_spi.dual() ? (b >> (6 - 2 * k)) & 3U : (b >> (7 - k)) & 1U;
}

void sclk_edge() {
    if (!g_spi.high) {             // rising: sample what left the FPGA kWirePs ago
        g_spi.high = true;
        uint8_t v = 0;
        for (const auto& [t, x] : g_from_fpga) if (t + kWirePs <= g_ps) v = x;
        g_spi.in = static_cast<uint8_t>(g_spi.dual() ? g_spi.in << 2 | v : g_spi.in << 1 | v >> 1);
        if (g_spi.k == g_spi.per() - 1U && (!g_spi.sending() || !(g_spi.r[0x08] & (1U << 8)))) {
            g_spi.rx.push_back(g_spi.in);
            g_spi.deepest = std::max(g_spi.deepest, g_spi.rx.size());
            assert(g_spi.rx.size() <= 64);      // the driver was too late
        }
        return;
    }
    g_spi.high = false;
    if (++g_spi.k == g_spi.per()) { g_spi.k = 0; ++g_spi.at; }
    if (g_spi.at == g_spi.bytes) {
        g_spi.running = false;
        assert(g_spi.tx.empty());
        g_spi.r[0x14] |= 1U << 12;
    } else {
        put_out();
    }
}

void advance(uint64_t ps) {
    const uint64_t end = g_ps + ps;
    while (g_ps < end) {
        g_ps = std::min({end, g_next_clock, g_spi.running ? g_spi.next_edge : uint64_t{~0ULL}});
        if (g_spi.running && g_ps == g_spi.next_edge) { sclk_edge(); g_spi.next_edge += kHalfPs; }
        if (g_ps == g_next_clock) {
            g_next_clock += kFpgaPs;
            wires();
            g_fpga.clock(g_fpga.h);
            const bool drives = g_fpga.get(g_fpga.h, g_fpga.oe0) && g_fpga.get(g_fpga.h, g_fpga.oe1) && !g_unplugged;
            const uint8_t v = drives ? static_cast<uint8_t>(g_fpga.get(g_fpga.h, g_fpga.o1) << 1 | g_fpga.get(g_fpga.h, g_fpga.o0)) : 0;
            if (g_from_fpga.empty() || g_from_fpga.back().second != v) g_from_fpga.emplace_back(g_ps, v);
            while (g_from_fpga.size() > 8) g_from_fpga.pop_front();
            const bool level = g_fpga.get(g_fpga.h, g_fpga.irq) != 0 && !g_unplugged;
            if (level && !g_int_level) g_edge_pending = true;
            g_int_level = level;
        }
    }
    if (g_spi.rx.size() >= (g_spi.r[0x18] & 0xFFU) && (g_spi.r[0x18] & 0xFFU) != 0) g_spi.r[0x14] |= 1U;
}

// ---- the program -----------------------------------------------------------------------------------------------
bool g_post_fails = false;
std::vector<Tlp64> g_got;
void on_tlp(const Tlp64& t) { g_got.push_back(t); }
hal::FpgaLink g_link{hal::FpgaLink::OnTlp::create<&on_tlp>()}, g_restarted{hal::FpgaLink::OnTlp::create<&on_tlp>()};
hal::FpgaLink* g_active = &g_link;

// One turn of the main loop. irq_ps: how late interrupts are served.
void turn(uint64_t irq_ps = 1'000'000) {
    advance(irq_ps);
    if (g_edge_pending && g_edge) {
        g_edge_pending = false;
        const uint64_t before = g_bus_uses;
        g_edge(g_edge_ctx, hal::kFpgaIntPin, 0);
        assert(g_bus_uses - before < 20);                        // @rule INT-2: starts at most one status read
    }
    for (auto& [line, i] : g_irq) if (line == 57U && (g_spi.r[0x14] & g_spi.r[0x10])) i.fn(i.ctx);
    if (Dispatcher::has_pending_resumes()) Dispatcher::process();
    hal::spi_deadlines();
    g_active->service();
}
bool until(const std::function<bool()>& done, int turns = 20'000, uint64_t irq_ps = 1'000'000) {
    for (int i = 0; i < turns; ++i) { if (done()) return true; turn(irq_ps); }
    return done();
}
void settle() { for (int i = 0; i < 200; ++i) turn(); }

constexpr uint32_t kId = 0x40000000U, kScratch = 0x40000008U;

void clean(const char* what) {
    const auto& c = g_link.counters();
    if (c.bad_crc + c.fpga_errors + c.bus_errors + c.bad_status + g_clashes != 0) {
        std::printf("%s: bad crc %u, fpga errors %u, bus errors %u, bad status %u, wire clashes %llu\n", what, c.bad_crc, c.fpga_errors,
                    c.bus_errors, c.bad_status, static_cast<unsigned long long>(g_clashes));
        std::exit(1);
    }
    std::printf("ok: %s\n", what);
}

} // namespace

// ---- what spi.cpp and fpga_link.hpp call -----------------------------------------------------------------------
namespace hal::mmio {
uint32_t rd32(uintptr_t a) noexcept {
    ++g_bus_uses;
    advance(50'000);
    if (a < E902_SPI2_BASE || a >= E902_SPI2_BASE + 0x1000) return 0;
    const auto off = static_cast<uint32_t>(a - E902_SPI2_BASE);
    if (off == 0x1C) return static_cast<uint32_t>(g_spi.rx.size() | g_spi.tx.size() << 16);
    if (off == 0x300) {
        uint32_t v = 0;
        assert(g_spi.rx.size() >= 4);
        for (int i = 0; i < 4; ++i) { v |= static_cast<uint32_t>(g_spi.rx.front()) << (8 * i); g_spi.rx.pop_front(); }
        return v;
    }
    if (off == 0x18) return 0;                                   // resets are over at once
    if (off == 0x08) return g_spi.r[off] | (g_spi.running ? 1U << 31 : 0U);
    return g_spi.r[off];
}
void wr32(uintptr_t a, uint32_t v) noexcept {
    ++g_bus_uses;
    advance(50'000);
    if (a < E902_SPI2_BASE || a >= E902_SPI2_BASE + 0x1000) return;
    const auto off = static_cast<uint32_t>(a - E902_SPI2_BASE);
    switch (off) {
    case 0x04: if (v >> 31) { g_spi = Spi2{}; g_spi.r[0x08] = 0x87; g_spi.r[0x38] = 0; g_spi.r[0x34] = 0; } g_spi.r[off] = v & ~(1U << 31); break;
    case 0x08:
        if (g_spi.running) break;
        g_spi.r[off] = v & ~(1U << 31);
        if (v >> 31) {
            assert(g_spi.tx.size() == g_spi.r[0x34]);
            // The A733 does not send dual data after single-lane bytes in one burst (bench, 2026-12-24).
            assert((g_spi.r[0x38] >> 28 & 1U) == 0 || (g_spi.r[0x38] & 0xFFFFFFU) == 0 || (g_spi.r[0x38] & 0xFFFFFFU) == g_spi.r[0x34]);
            g_spi.at = g_spi.k = 0;
            g_spi.bytes = g_spi.r[0x30];
            g_spi.running = true;
            g_spi.next_edge = g_ps + kHalfPs;
            put_out();
        }
        break;
    case 0x14: g_spi.r[off] &= ~v; break;
    case 0x200:
        assert(g_spi.tx.size() <= 60);
        for (int i = 0; i < 4; ++i) g_spi.tx.push_back(static_cast<uint8_t>(v >> (8 * i)));
        break;
    case 0x18: if (v >> 31) g_spi.tx.clear(); if (v & (1U << 15)) g_spi.rx.clear(); g_spi.r[off] = v & 0xFFU; break;
    default: g_spi.r[off] = v;
    }
}
uint8_t rd8(uintptr_t) noexcept {
    advance(50'000);
    assert(!g_spi.rx.empty());
    const uint8_t b = g_spi.rx.front();
    g_spi.rx.pop_front();
    return b;
}
void wr8(uintptr_t, uint8_t v) noexcept {
    advance(50'000);
    assert(g_spi.tx.size() < 64);
    g_spi.tx.push_back(v);
}
} // namespace hal::mmio
uint64_t hal::Timer::get_ticks() noexcept { return g_ps * TICKS_PER_US / 1'000'000U; }
uint64_t hal::Timer::get_time_us() noexcept { return g_ps / 1'000'000U; }
void hal::Timer::arm_wake(uint64_t t) noexcept { g_wake = t; }
bool hal::irq::attach(uint32_t line, Handler fn, void* ctx) noexcept { g_irq[line] = {fn, ctx}; return true; }
void hal::irq::describe(uint32_t, const char*, const volatile uint32_t*) noexcept {}
bool hal::gpio_irq::arm(uint32_t gpio, bool rising, Callback cb, void* ctx) noexcept {
    assert(gpio == hal::kFpgaIntPin && rising);
    g_edge = cb;
    g_edge_ctx = ctx;
    return true;
}

int main() {
    const char* lib = std::getenv("AXF_LIB");
    if (lib == nullptr || *lib == '\0') { std::puts("SKIP: AXF_LIB is not set (needs abstractx-fpga next to this repository)"); return 77; }
    g_fpga.load(lib);
    assert(g_link.init());
    auto task = g_link.run();
    task.resume();

    // One at a time.
    for (uint32_t i = 0; i < 50; ++i) {
        const uint32_t v = i * 0x9E3779B9U;
        g_got.clear();
        assert(g_link.send(Tlp64::make_mem_write(kScratch, v, 1)) && g_link.send(Tlp64::make_mem_read(kScratch, 2)));
        assert(until([] { return !g_got.empty(); }));
        assert(g_got[0].wire.tag == 2 && g_got[0].payload_word(0) == v);
    }
    clean("50 writes read back");

    // @rule INT-3 INT-4 LINK-1 LINK-2 LINK-3
    // As many as the queue takes, again and again, without waiting for answers.
    std::mt19937 rng{1};
    std::deque<uint8_t> want;
    size_t answered = 0;
    g_got.clear();
    int turns = 0;
    for (uint32_t sent = 0; answered < 400;) {
        if (++turns > 50'000) { std::printf("lost: %zu of %u answered\n", answered, sent); std::exit(1); }
        while (sent < 400 && g_link.send(Tlp64::make_mem_read(kId, static_cast<uint8_t>(sent % 200U)))) want.push_back(static_cast<uint8_t>(sent++ % 200U));
        turn(100'000 + rng() % 9'000'000U);                       // interrupts up to 9 us late
        for (const auto& t : g_got) {
            assert(!want.empty() && t.wire.tag == want.front() && t.payload_word(0) == 0xABF10164U);
            want.pop_front();
            ++answered;
        }
        g_got.clear();
    }
    clean("400 overlapping reads, all answered, in order");

    // @rule LINK-7
    // An address nobody has.
    assert(g_link.send(Tlp64::make_mem_read(0x40000C00U, 7)) && g_link.send(Tlp64::make_mem_read(kId, 8)));
    assert(until([] { return g_got.size() == 2; }));
    assert(g_got[0].wire.tag == 7 && g_got[0].wire.flags == 1 && g_got[1].payload_word(0) == 0xABF10164U);
    clean("an address nobody has, and the link goes on");

    // @rule INT-6
    // The queue of coroutines is full when INT_REQ comes: the link must still wake later.
    settle();
    g_got.clear();
    g_post_fails = true;
    abstractx::set_executor({.post = [](std::coroutine_handle<> h) noexcept { return !g_post_fails && abstractx::ring_post(h); },
                             .post_from_isr = [](std::coroutine_handle<> h) noexcept { return !g_post_fails && abstractx::ring_post_from_isr(h); }});
    assert(g_link.send(Tlp64::make_mem_read(kId, 9)));
    settle();
    g_post_fails = false;
    assert(until([] { return g_got.size() == 1; }));
    clean("a wake-up that did not fit is made good");

    // The main loop cannot take packets for a while: 8 wait in the E902, the rest stay in the FPGA, none is lost.
    settle();
    g_got.clear();
    g_post_fails = true;
    for (uint32_t sent = 0; sent < 14;) { if (g_link.send(Tlp64::make_mem_read(kId, static_cast<uint8_t>(sent)))) ++sent; turn(); }
    for (int i = 0; i < 3000; ++i) turn();                       // 3 ms: 14 packets need less than 1
    assert(g_got.empty() && g_int_level);
    g_post_fails = false;
    assert(until([] { return g_got.size() == 14; }));
    for (size_t i = 0; i < 14; ++i) assert(g_got[i].wire.tag == i);
    clean("14 packets for 8 places, none lost");

    // The FPGA is away while an answer waits for the host, then back: it is fetched without another send.
    settle();
    g_got.clear();
    assert(g_link.send(Tlp64::make_mem_read(kId, 10)));
    assert(until([] { return g_link.counters().sent != 0 && g_int_level; }));
    g_unplugged = true;
    for (int i = 0; i < 2000; ++i) turn();
    assert(!g_link.alive() && g_link.counters().bad_status != 0);
    g_unplugged = false;
    g_int_level = true;                                          // still high: no new edge comes
    assert(until([] { return g_got.size() == 1; }, 60'000));
    assert(g_link.alive() && g_got[0].wire.tag == 10);
    std::puts("ok: an answer that waited while the FPGA was away is fetched");
    assert(g_clashes == 0);

    // @rule INT-7
    // The E902 starts again while a packet waits: INT_REQ is high already, so no edge comes.
    settle();
    g_got.clear();
    assert(g_link.send(Tlp64::make_mem_read(kId, 11)));
    assert(until([] { return g_int_level; }));
    g_unplugged = true;                                          // keeps the first link from fetching it
    for (int i = 0; i < 2000; ++i) turn();
    g_unplugged = false;
    g_int_level = true;
    g_edge_pending = false;
    g_active = &g_restarted;
    assert(g_restarted.init());
    auto again = g_restarted.run();
    again.resume();
    assert(until([] { return g_got.size() == 1; }) && g_got[0].wire.tag == 11);
    std::puts("ok: a packet that waited while the E902 started is fetched");
    std::printf("deepest RX FIFO %zu of 64\ntest_e902_fpga_cosim: OK\n", g_spi.deepest);
    std::fflush(stdout);
    std::_Exit(0);
}
