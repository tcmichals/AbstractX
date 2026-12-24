// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The real E902 spi.cpp against a model of two sun6i SPI controllers.
// @verifies [SPEC-E902-HAL-01] targets/allwinner_e902/SPECIFICATION.md
#undef NDEBUG

#include "abstractx/domain_dispatcher.hpp"
#include "abstractx/hal/platform.hpp"
#include "asp_coro.hpp"
#include "hal/clic.hpp"
#include "hal/mmio.hpp"
#include "hal/spi.hpp"
#include "hal/timer.hpp"
#include "memory_map.h"

#include <cassert>
#include <cstdio>
#include <deque>
#include <map>
#include <vector>

using abstractx::Dispatcher;
using abstractx::coro::Task;
using namespace abstractx::hal;

namespace {

struct Burst {
    std::vector<uint8_t> tx;
    size_t rx;
    bool dual, cs;
    uint8_t mode;
};

struct Model {
    std::map<uint32_t, uint32_t> r;
    std::deque<uint8_t> txf, rxf;
    std::vector<Burst> bursts;
    uint8_t next = 0;      // device answers 0, 1, 2 ...
    bool dead = false;     // never finishes a burst
    bool xch = false;      // burst running: TCR and the counters cannot be written
    int fifo_reset = 0;    // reads of FCR until its reset bits clear
    int soft_reset = 0;    // the same for GCR
    bool stuck_reset = false;
    size_t lost = 0;       // bytes written during a FIFO reset
    bool ext_cs = false;   // CS is PB4
    uint32_t to_come = 0;  // bytes of the running read not yet in the FIFO
    size_t ready_irqs = 0;
};

Model g_imu{}, g_fpga{};
uint32_t g_pb = 0xFFFFFFFFU;
int g_cs_edges = 0;
uint64_t g_ticks = 0;
uint64_t g_wake = ~0ULL;
struct Irq { hal::irq::Handler fn; void* ctx; };
std::map<uint32_t, Irq> g_irq;
bool g_attach_fails = false;

Model& model(uintptr_t a, uint32_t& off) {
    const bool imu = a >= E902_S_SPI0_BASE && a < E902_S_SPI0_BASE + 0x1000;
    const bool fpga = a >= E902_SPI2_BASE && a < E902_SPI2_BASE + 0x1000;
    assert(imu || fpga);
    off = static_cast<uint32_t>(a - (imu ? E902_S_SPI0_BASE : E902_SPI2_BASE));
    return imu ? g_imu : g_fpga;
}

// The wire fills the FIFO up to the level that asks for a drain, plus a few bytes until the interrupt is served.
void receive(Model& m) {
    const uint32_t level = m.r[0x18] & 0xFFU;
    while (m.to_come != 0 && m.rxf.size() < level + 9U && m.rxf.size() < 64U) { m.rxf.push_back(m.next++); --m.to_come; }
    if (m.rxf.size() >= level) m.r[0x14] |= 1U;
    if (m.to_come == 0) m.r[0x14] |= 1U << 12;
}

void exchange(Model& m) {
    const uint32_t mbc = m.r[0x30], mtc = m.r[0x34], bcc = m.r[0x38], tcr = m.r[0x08];
    const bool dual = (bcc >> 28) & 1U;
    assert((m.r[0x04] & 3U) == 3U);
    assert(mbc >= 1);
    if (mbc > 64) assert(dual && mtc == 0 && (m.r[0x10] & 1U) && (m.r[0x18] & 0xFFU) == 32U);   // drained while it runs
    assert(m.txf.size() == mtc);                         // every byte is in the FIFO first
    if (!dual) assert((bcc & 0xFFFFFFU) == mbc);
    if (dual) assert(mtc == 0 || mtc == mbc);            // half duplex
    const bool cs = m.ext_cs ? (g_pb & (1U << 4)) == 0 : (tcr & (1U << 7)) == 0;
    m.bursts.push_back({{m.txf.begin(), m.txf.end()}, (tcr & (1U << 8)) ? 0U : mbc, dual, cs, static_cast<uint8_t>(tcr & 3U)});
    if (m.dead) { m.xch = true; return; }
    m.txf.clear();
    if (mbc > 64) {
        m.to_come = mbc;
        receive(m);
        return;
    }
    if (!(tcr & (1U << 8))) {
        for (uint32_t i = 0; i < mbc; ++i) m.rxf.push_back(m.next++);
        assert(m.rxf.size() <= 64);
    }
    m.r[0x14] |= 1U << 12;
}

// Deliver interrupts and run coroutines until nothing happens.
void pump() {
    for (bool more = true; more;) {
        more = false;
        for (auto [m, line] : {std::pair{&g_imu, 38U}, std::pair{&g_fpga, 57U}}) {
            if (m->to_come != 0) receive(*m);
            if (m->r[0x14] & m->r[0x10]) {
                if ((m->r[0x14] & (1U << 12)) == 0) ++m->ready_irqs;
                const Irq& i = g_irq.at(line);
                i.fn(i.ctx);
                assert((m->r[0x14] & (1U << 12)) == 0 || m->bursts.size());   // acked or a new burst
                more = true;
            }
        }
        while (Dispatcher::has_pending_resumes()) {
            Dispatcher::process();
            more = true;
        }
    }
}

template <typename F>
SpiResult run(F f) {
    SpiResult out{};
    bool done = false;
    auto body = [](F& fn, SpiResult& o, bool& d) -> Task<void> { o = co_await fn(); d = true; };
    auto t = body(f, out, done);
    t.resume();
    pump();
    if (!done) {                                  // no interrupt came: only the deadline can end it
        assert(g_wake != ~0ULL);                  // and the idle core has a wake armed for it
        if (g_ticks < g_wake) {
            ::hal::spi_deadlines();
            pump();
            assert(!done);                        // not before its time
            g_ticks = g_wake;
        }
        ::hal::spi_deadlines();
        pump();
    }
    assert(done);
    return out;
}

constexpr SpiDevice kDev{.max_hz = 10'000'000};

void reset() {
    for (Model* m : {&g_imu, &g_fpga}) { m->bursts.clear(); m->next = 0; m->dead = false; }
    g_cs_edges = 0;
}

} // namespace

namespace hal::mmio {
uint32_t rd32(uintptr_t a) noexcept {
    if (a == E902_PB_DAT_REG) return g_pb;
    uint32_t off = 0;
    Model& m = model(a, off);
    if (off == 0x1C) return static_cast<uint32_t>(m.rxf.size());
    if (off == 0x18) {
        if (m.stuck_reset) g_ticks += 100;                // time passes while the driver polls
        else if (m.fifo_reset > 0) --m.fifo_reset;
        return m.fifo_reset > 0 ? (1U << 31) | (1U << 15) : 0U;
    }
    if (off == 0x04) {
        if (m.soft_reset > 0) --m.soft_reset;
        return m.r[off] | (m.soft_reset > 0 ? 1U << 31 : 0U);
    }
    if (off == 0x08) return m.r[off] | (m.xch ? 1U << 31 : 0U);
    return m.r[off];
}
void wr32(uintptr_t a, uint32_t v) noexcept {
    if (a == E902_PB_DAT_REG) {
        assert((v | (1U << 4)) == 0xFFFFFFFFU);           // no other port B pin changes
        if (v != g_pb) ++g_cs_edges;
        g_pb = v;
        return;
    }
    uint32_t off = 0;
    Model& m = model(a, off);
    switch (off) {
    case 0x14: m.r[off] &= ~v; break;                     // W1C
    case 0x04:
        if (v >> 31) {                                    // soft reset: ends a stuck burst, registers to default
            m.xch = false;
            m.txf.clear();
            m.rxf.clear();
            m.r.clear();
            m.r[0x08] = 0x87;
            m.soft_reset = 3;
        }
        m.r[off] = v & ~(1U << 31);
        break;
    case 0x30: case 0x34: case 0x38: if (!m.xch) m.r[off] = v; break;
    case 0x18: m.r[off] = v & 0xFFU; if (v >> 31) m.fifo_reset = 3; if (v >> 31) m.txf.clear(); if (v & (1U << 15)) m.rxf.clear(); break;
    case 0x08:
        if (m.xch) break;
        m.r[off] = v & ~(1U << 31);
        if (v >> 31) exchange(m);
        break;
    default: m.r[off] = v;
    }
}
uint8_t rd8(uintptr_t a) noexcept {
    uint32_t off = 0;
    Model& m = model(a, off);
    assert(off == 0x300 && !m.rxf.empty());
    const uint8_t b = m.rxf.front();
    m.rxf.pop_front();
    return b;
}
void wr8(uintptr_t a, uint8_t v) noexcept {
    uint32_t off = 0;
    Model& m = model(a, off);
    assert(off == 0x200 && m.txf.size() < 64);
    if (m.fifo_reset > 0) { ++m.lost; return; }           // the A733 loses it
    m.txf.push_back(v);
}
} // namespace hal::mmio

uint64_t hal::Timer::get_ticks() noexcept { return g_ticks; }
uint64_t hal::Timer::get_time_us() noexcept { return g_ticks / TICKS_PER_US; }
void hal::Timer::arm_wake(uint64_t t) noexcept { g_wake = t; }
bool hal::irq::attach(uint32_t line, Handler fn, void* ctx) noexcept {
    if (g_attach_fails) return false;
    assert(!g_irq.count(line));
    g_irq[line] = {fn, ctx};
    return true;
}
void hal::irq::describe(uint32_t, const char*, const volatile uint32_t*) noexcept {}

int main() {
    g_imu.ext_cs = true;
    ISpi& imu = *get_spi_port(0);
    ISpi& fpga = *get_spi_port(2);
    assert(get_spi_port(3) == nullptr);
    g_attach_fails = true;                                // no interrupt line: init says so, and can be repeated
    assert(!imu.init({}));
    g_attach_fails = false;
    assert(imu.init({}) && fpga.init({}));
    assert(!(imu.capabilities().lanes & spi_lane_bit(SpiLanes::Dual)));
    assert(fpga.capabilities().lanes & spi_lane_bit(SpiLanes::Dual));

    // Register read, single lane, full duplex: both bytes under one CS on PB4.
    {
        reset();
        uint8_t v = 0;
        const auto r = run([&] { return imu.read_reg_async(kDev, 0x75, v); });
        assert(r.status == SpiStatus::Ok);
        assert(g_cs_edges == 2 && (g_pb & (1U << 4)));
        assert(!g_imu.bursts.empty() && g_imu.bursts[0].tx[0] == 0xF5 && !g_imu.bursts[0].dual);
        assert(g_fpga.bursts.empty());
        for (const auto& b : g_imu.bursts) assert(b.cs);
    }
    // Command single lane, 200 bytes back on two lanes: one burst, CS held, nothing sent. A pause between two
    // bursts makes the controller drive IO0 against the FPGA (bench, 2026-12-24: 30 % of the packets damaged).
    {
        reset();
        const uint8_t cmd[1] = {0x5A};
        uint8_t rx[200] = {};
        const auto r = run([&] { return fpga.write_then_read_async(kDev, cmd, rx, SpiLanes::Dual); });
        assert(r.status == SpiStatus::Ok);
        const auto& b = g_fpga.bursts;
        assert(b.size() == 2 && g_fpga.ready_irqs >= 3);
        assert(!b[0].dual && b[0].tx == std::vector<uint8_t>{0x5A} && b[0].rx == 0);
        size_t got = 0;
        for (size_t i = 1; i < b.size(); ++i) {
            assert(b[i].dual && b[i].tx.empty() && b[i].cs);
            got += b[i].rx;
        }
        assert(got == 200);
        for (size_t i = 0; i < 200; ++i) assert(rx[i] == static_cast<uint8_t>(i));
        assert(g_fpga.r[0x08] & (1U << 7));               // CS released
    }
    // One packet and its dummy byte, 65: just over the FIFO.
    {
        reset();
        const uint8_t cmd[1] = {0xA2};
        uint8_t rx[65] = {};
        assert(run([&] { return fpga.write_then_read_async(kDev, cmd, rx, SpiLanes::Dual); }).status == SpiStatus::Ok);
        assert(g_fpga.bursts.size() == 2 && g_fpga.bursts[1].rx == 65);
        for (size_t i = 0; i < 65; ++i) assert(rx[i] == static_cast<uint8_t>(i));
        assert((g_fpga.r[0x10] & 1U) == 0);               // no RX interrupt left on
    }
    // Dual on the IMU's bus is refused, not sent on one lane.
    {
        reset();
        const uint8_t cmd[1] = {1};
        uint8_t rx[4] = {};
        const auto r = run([&] { return imu.write_then_read_async(kDev, cmd, rx, SpiLanes::Dual); });
        assert(r.status != SpiStatus::Ok && g_imu.bursts.empty());
    }
    // No interrupt: times out, releases CS, and the next transfer works.
    {
        reset();
        g_fpga.dead = true;
        uint8_t v = 0;
        auto r = run([&] { return fpga.read_reg_async(kDev, 1, v); });
        assert(r.status == SpiStatus::Timeout && (g_fpga.r[0x08] & (1U << 7)));
        reset();
        r = run([&] { return fpga.read_reg_async(kDev, 1, v); });
        assert(r.status == SpiStatus::Ok);
        assert(g_fpga.lost == 0 && g_imu.lost == 0);
    }
    // A FIFO reset that never ends: a timeout from the main loop, nothing sent, and the next transfer works.
    {
        reset();
        g_imu.stuck_reset = true;
        uint8_t v = 0;
        auto r = run([&] { return imu.read_reg_async(kDev, 1, v); });
        assert(r.status == SpiStatus::Timeout && g_imu.bursts.empty() && (g_pb & (1U << 4)));
        g_imu.stuck_reset = false;
        reset();
        r = run([&] { return imu.read_reg_async(kDev, 1, v); });
        assert(r.status == SpiStatus::Ok);
    }
    // The I/O engine holds the bus: the coroutine waits for it, then runs.
    {
        reset();
        static bool engine_done = false;
        uint8_t er[14] = {}, v = 0;
        struct Cb { void done(SpiStatus s) { engine_done = s == SpiStatus::Ok; } } cb;
        assert(::hal::s_spi0().start({.rx = er, .len = sizeof er}, true, ::hal::SpiBus::Done::create<Cb, &Cb::done>(cb)));
        assert(!::hal::s_spi0().start({.rx = er, .len = 1}, true, {}));
        const auto r = run([&] { return imu.read_reg_async(kDev, 0x75, v); });
        assert(engine_done && r.status == SpiStatus::Ok && er[13] == 13);
    }
    // Both buses, 1000 rounds.
    for (int i = 0; i < 1000; ++i) {
        reset();
        uint8_t v = 0;
        const uint8_t cmd[2] = {1, 2};
        uint8_t rx[64] = {};
        assert(run([&] { return imu.read_reg_async(kDev, 0x1F, v); }).status == SpiStatus::Ok);
        assert(run([&] { return fpga.write_then_read_async(kDev, cmd, rx, SpiLanes::Dual); }).status == SpiStatus::Ok);
        assert(rx[63] == 63 && g_imu.rxf.empty() && g_fpga.rxf.empty() && g_fpga.txf.empty());
    }
    std::puts("test_e902_spi: OK");
}
