// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// FPGA link test: checks the SPI link, and passes Linux's TLPs to the FPGA and back.
// @impl [SPEC-E902-APP-02] apps/fpga_link_app/SPECIFICATION.md
#include "abstractx/abstractx.hpp"
#include "abstractx/hal/platform.hpp"
#include "hal/fpga_link.hpp"
#include "hal/rpmsg_endpoints.hpp"
#include "hal/trace.hpp"

namespace abstractx::hal {
extern ::hal::RpmsgTlpChannel g_tlp_channel;
}

namespace {
namespace ax = abstractx;
using ax::Tlp64;

constexpr uint32_t kScratch = 0x40000008U;
constexpr uint32_t kLeds = 0x4000000CU;     // bits 0..5, 0 = on
constexpr uint8_t  kOwnTag = 0xFFU;         // Linux uses 0..0xFE
constexpr uint32_t kTests = 20000U;
constexpr uint32_t kReplyTimeoutUs = 20'000U;

struct Test {
    uint32_t done{0}, good{0}, wrong{0}, lost{0}, worst_us{0};
} g_test;
ax::coro::Event g_reply;
uint32_t g_reply_value = 0;

void on_tlp(const Tlp64& t) {
    if (t.wire.tag == kOwnTag) {
        g_reply_value = t.payload_word(0);
        g_reply.set();
        return;
    }
    if (ax::hal::g_tlp_channel.host_connected()) (void)ax::hal::g_tlp_channel.send(t);
}
hal::FpgaLink g_link{hal::FpgaLink::OnTlp::create<&on_tlp>()};

ax::coro::Task<bool> wait_reply() { co_await g_reply; co_return true; }

// One write and one read back of the scratch register.
ax::coro::Task<void> round_trip(uint32_t v) {
    auto& timer = ax::hal::get_timer_driver();
    g_reply.reset();
    const uint64_t t0 = timer.get_time_us();
    (void)g_link.send(Tlp64::make_mem_write(kScratch, v, kOwnTag));
    (void)g_link.send(Tlp64::make_mem_read(kScratch, kOwnTag));
    (void)co_await ax::coro::with_timeout(wait_reply(), timer, kReplyTimeoutUs);
    ++g_test.done;
    if (!g_reply.is_set()) { ++g_test.lost; co_return; }
    const auto us = static_cast<uint32_t>(timer.get_time_us() - t0);
    if (us > g_test.worst_us) g_test.worst_us = us;
    if (g_reply_value == v) ++g_test.good; else ++g_test.wrong;
}

ax::coro::Task<void> test_task() {
    uint32_t v = 0x12345678U;
    auto next = [&v] { v ^= v << 13; v ^= v >> 17; v ^= v << 5; return v; };   // xorshift32
    // Without an answer, 20 are enough. A bad link stops at 100 lost.
    for (uint32_t i = 0; i < kTests && (g_link.alive() || i < 20U) && g_test.lost < 100U; ++i) co_await round_trip(next());
    for (uint32_t s = 0;; ++s) {
        co_await round_trip(next());
        const auto& c = g_link.counters();
        if (!ax::hal::g_tlp_channel.host_connected()) {   // the board LEDs are Linux's once it is there
            uint32_t on = 1U | ((s & 1U) << 1) | ((c.interrupts != 0 ? 1U : 0U) << 2);
            if (c.bad_crc + c.fpga_errors + c.bus_errors + g_test.wrong + g_test.lost != 0) on |= 1U << 3;
            (void)g_link.send(Tlp64::make_mem_write(kLeds, ~on & 0x3FU, kOwnTag));
        }
        hal::Trace::init();
        hal::Trace::printf("fpga link %u s: %s, linux %s\n", s, g_link.alive() ? "alive" : "NO ANSWER",
                           ax::hal::g_tlp_channel.host_connected() ? "connected" : "not connected");
        hal::Trace::printf("scratch tests %u: good %u wrong %u lost %u, worst %u us\n", g_test.done, g_test.good, g_test.wrong,
                           g_test.lost, g_test.worst_us);
        hal::Trace::printf("sent %u received %u interrupts %u\n", c.sent, c.received, c.interrupts);
        hal::Trace::printf("bad crc %u fpga errors %u bad status %u bus errors %u\n", c.bad_crc, c.fpga_errors, c.bad_status, c.bus_errors);
        hal::Trace::printf("not sent %u, dropped from linux %u\n", c.not_sent, ax::hal::g_tlp_channel.rx_dropped());
        hal::Trace::printf("last status %02x %02x %02x %02x %02x\n", c.raw[0], c.raw[1], c.raw[2], c.raw[3], c.raw[4]);
        (void)co_await ax::hal::get_timer_driver().sleep_ms_async(1000U);
    }
}
} // namespace

int main() {
    ax::init();
    const bool armed = g_link.init();
    ax::hal::g_tlp_channel.set_ingress_ring(&g_link.tx_ring());
    if (!armed || !ax::spawn(g_link.run(), "fpga") || !ax::spawn(test_task(), "test")) {
        hal::Trace::printf("fpga link: start failed, INT_REQ armed=%u\n", armed ? 1U : 0U);
    }
    for (;;) {
        const uint64_t next = ax::step();
        g_link.service();
        if (next != ax::kNow && !ax::Dispatcher::has_pending_resumes()) ax::hal::platform_idle_wait();
    }
}
