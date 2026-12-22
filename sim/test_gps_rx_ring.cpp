/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Test: the u-blox driver reads the UART receive ring itself [SPEC-GPS-02]
 * A fake UART owns a ring the test fills the way a circular DMA would. Nothing calls
 * on_uart_rx_ready(): next_fix_async() must complete from the ring alone.
 * Checks: one frame in one piece; a frame split over three deliveries; noise before the frame;
 * two frames delivered together give two fixes (bytes of the second are not given back early);
 * a frame without gnssFixOK completes with valid == false; a frame partly overwritten gives no fix and
 * the whole ones after it do; a cancelled read returns an invalid fix.
 */
// @verifies [SPEC-GPS-02] docs/DESIGN_SPECIFICATION.md
#undef NDEBUG
#include "applib/drivers/gps/ublox_gps.hpp"
#include "asp_coro.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace abstractx::hal;
using abstractx::Dispatcher;
using abstractx::coro::Task;
using abstractx::sensor::gps::GpsFix;
using applib::drivers::gps::UbloxGps;

namespace {

class FakeUart : public IUart {
public:
    void init(uint32_t) override {}
    void write_byte(uint8_t) override {}
    void puts(const char*) override {}
    size_t write(std::span<const uint8_t> b) override { return b.size(); }
    bool read_byte(uint8_t&) override { return false; }
    size_t read(std::span<uint8_t>) override { return 0; }
    void flush() override {}
    UartRxRingBase* rx_ring() noexcept override { return &ring_; }

    void dma(std::span<const uint8_t> bytes, bool eof = true) {
        auto mem = ring_.dma_region();
        for (uint8_t b : bytes) mem[wr_++ % mem.size()] = b;
        ring_.produced_from_isr(bytes.size(), eof);
    }

    UartRxRing<64, 4> ring_;   // 256 bytes
    uint32_t wr_{0};

protected:
    void start_hardware_transfer_from_isr(const UartTxRequest&) noexcept override {}
};

std::vector<uint8_t> nav_pvt(int32_t lat, uint8_t fix_type = 3, uint8_t flags = 1) {
    std::vector<uint8_t> p{0xB5, 0x62, 0x01, 0x07, 92, 0};
    std::vector<uint8_t> body(92, 0);
    body[20] = fix_type;
    body[21] = flags;
    body[23] = 12;
    std::memcpy(&body[28], &lat, 4);
    p.insert(p.end(), body.begin(), body.end());
    uint8_t a = 0, b = 0;
    for (size_t i = 2; i < p.size(); ++i) { a = static_cast<uint8_t>(a + p[i]); b = static_cast<uint8_t>(b + a); }
    p.push_back(a);
    p.push_back(b);
    return p;
}

void drain() {
    while (Dispatcher::has_pending_resumes()) Dispatcher::process();
}

int    g_done = 0;
GpsFix g_fix{};
Task<void> one_fix(UbloxGps& gps) {
    g_fix = co_await gps.next_fix_async();
    ++g_done;
}

} // namespace

int main() {
    FakeUart uart;
    UbloxGps gps(uart);

    // 1. One frame, one delivery.
    {
        auto t = one_fix(gps);
        t.resume();
        drain();
        assert(g_done == 0);
        uart.dma(nav_pvt(111));
        drain();
        assert(g_done == 1 && g_fix.valid && g_fix.lat_1e7 == 111 && g_fix.satellites == 12);
        assert(uart.rx_stats().dropped_bytes == 0);
    }
    // 2. Noise, then a frame split over three deliveries.
    {
        auto t = one_fix(gps);
        t.resume();
        const uint8_t noise[] = {'$', 'G', 'N', 0xB5, 0x00, '\r', '\n'};
        uart.dma(noise);
        drain();
        assert(g_done == 1);
        const auto f = nav_pvt(222);
        uart.dma(std::span<const uint8_t>(f.data(), 10), false);
        drain();
        uart.dma(std::span<const uint8_t>(f.data() + 10, 50), false);
        drain();
        assert(g_done == 1);
        uart.dma(std::span<const uint8_t>(f.data() + 60, f.size() - 60));
        drain();
        assert(g_done == 2 && g_fix.valid && g_fix.lat_1e7 == 222);
    }
    // 3. Two frames in one delivery: two fixes, the second from bytes still in the ring.
    {
        auto f = nav_pvt(333);
        const auto g = nav_pvt(444);
        f.insert(f.end(), g.begin(), g.end());
        uart.dma(f);
        auto t1 = one_fix(gps);
        t1.resume();
        drain();
        assert(g_done == 3 && g_fix.lat_1e7 == 333);
        auto t2 = one_fix(gps);
        t2.resume();
        drain();
        assert(g_done == 4 && g_fix.lat_1e7 == 444);
    }
    // 4. gnssFixOK clear: the frame completes, the fix is not valid.
    {
        auto t = one_fix(gps);
        t.resume();
        uart.dma(nav_pvt(555, 3, 0));
        drain();
        assert(g_done == 5 && !g_fix.valid);
    }
    // 5. Three frames arrive while nobody reads (300 bytes into a 256-byte ring): the first is
    //    partly overwritten and gives no fix; the two whole ones follow in order.
    {
        for (int i = 0; i < 3; ++i) uart.dma(nav_pvt(600 + i));
        auto t = one_fix(gps);
        t.resume();
        drain();
        assert(g_done == 6 && g_fix.valid && g_fix.lat_1e7 == 601);
        assert(uart.rx_stats().dropped_bytes > 0);
        auto t2 = one_fix(gps);
        t2.resume();
        drain();
        assert(g_done == 7 && g_fix.valid && g_fix.lat_1e7 == 602);
    }
    // 6. Cancelled read: an invalid fix, not a hang.
    {
        auto t = one_fix(gps);
        t.resume();
        drain();
        assert(g_done == 7);
        uart.cancel_read();
        drain();
        assert(g_done == 8 && !g_fix.valid);
    }
    // 7. The parser still works after the cancel.
    {
        auto t = one_fix(gps);
        t.resume();
        uart.dma(nav_pvt(888));
        drain();
        assert(g_done == 9 && g_fix.valid && g_fix.lat_1e7 == 888);
    }
    std::printf("test_gps_rx_ring: PASS\n");
    return 0;
}
