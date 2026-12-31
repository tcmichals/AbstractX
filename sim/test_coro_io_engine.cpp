// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @verifies [SPEC-ARCH-09] docs/DESIGN_SPECIFICATION.md
// @verifies [SPEC-ARCH-16] docs/DESIGN_SPECIFICATION.md
//
// Tests CoroutineIoEngine correctness:
// 1. async_write() is a posted write (never suspends, never leaks a tag).
// 2. Tag reuse between poll_completions() and deferred await_resume() delivers
//    each awaiter's own response via its awaiter-local result slot.
// 3. Destroying a cancelled awaiter after its tag was reused does not clear
//    the new owner's awaiting coroutine handle.

#include "abstractx/abstractx.hpp"
#include "abstractx/hal/io_engine.hpp"
#include "asp_coro.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <optional>

using namespace abstractx;
using namespace abstractx::coro;

namespace {

class FakeRegBackend final : public hal::IIoBackend {
public:
    uint32_t last_addr{0};
    uint32_t last_val{0};
    uint32_t write_count{0};

    void write_reg(uint32_t addr, uint32_t val) noexcept override {
        last_addr = addr;
        last_val = val;
        ++write_count;
    }

    uint32_t read_reg(uint32_t addr) noexcept override {
        return addr + 0x1000U;
    }
};

Task<void> write_task(CoroutineIoEngine& io, uint32_t addr, uint32_t val, bool& done, uint32_t& echoed) {
    Tlp64 cpl = co_await io.async_write(addr, val);
    echoed = cpl.payload_word(0);
    done = true;
}

Task<void> read_task(CoroutineIoEngine& io, uint32_t addr, bool& done, uint32_t& out) {
    Tlp64 cpl = co_await io.async_read(addr);
    out = cpl.payload_word(0);
    done = true;
}

Task<void> stream_task(CoroutineIoEngine& io, Channel ch, bool& done, uint32_t& out) {
    Tlp64 pkt = co_await io.async_await_stream(ch);
    out = pkt.payload_word(0);
    done = true;
}

} // namespace

int main() {
    Dispatcher::reset();
    SpscTlpRing<> host_tx{};
    SpscTlpRing<> host_rx{};
    CoroutineIoEngine io(host_tx, host_rx);

    // 1. async_write() completes as posted write without hanging or leaking a tag.
    {
        bool done = false;
        uint32_t echoed = 0;
        auto t = write_task(io, 0x2000U, 0xDEADBEEFU, done, echoed);
        // resume: start test coroutine
        t.resume();
        assert(done && "async_write must complete without waiting for a completion TLP");
        assert(echoed == 0xDEADBEEFU);

        Tlp64 sent{};
        auto opt = host_tx.pop();
        assert(opt.has_value());
        sent = *opt;
        assert(sent.wire.type == ASP_TLP_TYPE_MEM_WR);
        assert(sent.wire.target_address == 0x2000U);
        assert(sent.payload_word(0) == 0xDEADBEEFU);
    }

    // 2. Tag reuse after deferred resume: awaiter A gets A's response, B gets B's response.
    {
        // Drain all tags except 1 so the second request immediately reuses the freed tag.
        uint8_t held[CoroutineIoEngine::MAX_PENDING_TAGS]{};
        size_t n_held = 0;
        for (;;) {
            uint8_t tag = io.allocate_tag();
            if (tag == 0) break;
            held[n_held++] = tag;
        }
        assert(n_held >= 1);
        const uint8_t reused_tag = held[n_held - 1];
        io.release_tag(reused_tag);
        --n_held;

        bool done_a = false, done_b = false;
        uint32_t val_a = 0, val_b = 0;
        auto ta = read_task(io, 0x100U, done_a, val_a);
        // resume: start awaiter A (acquires reused_tag and suspends)
        ta.resume();
        assert(!done_a);
        auto req_a = host_tx.pop();
        assert(req_a.has_value() && req_a->wire.tag == reused_tag);

        // Complete A (deferred resume: A stays queued in Dispatcher, tag is now free)
        assert(host_rx.push(Tlp64::make_completion_data(reused_tag, 0xAAAA1111U)));
        assert(io.poll_completions() == 1);
        assert(!done_a);

        // Start awaiter B before A resumes: B MUST acquire the exact same tag.
        auto tb = read_task(io, 0x200U, done_b, val_b);
        // resume: start awaiter B (reuses reused_tag)
        tb.resume();
        assert(!done_b);
        auto req_b = host_tx.pop();
        assert(req_b.has_value() && req_b->wire.tag == reused_tag);

        // Now complete B too, then process Dispatcher so both A and B resume.
        assert(host_rx.push(Tlp64::make_completion_data(reused_tag, 0xBBBB2222U)));
        assert(io.poll_completions() == 1);
        Dispatcher::process();
        assert(done_a && val_a == 0xAAAA1111U && "awaiter A must receive its own response, not B's");
        assert(done_b && val_b == 0xBBBB2222U && "awaiter B must receive its own response");

        // 3. Cancelled awaiter destroyed after tag reuse must NOT clobber new owner.
        {
            bool done_c = false, done_d = false;
            uint32_t val_c = 0, val_d = 0;
            {
                std::optional<Task<void>> td;
                {
                    auto tc = read_task(io, 0x300U, done_c, val_c);
                    // resume: start awaiter C (acquires reused_tag)
                    tc.resume();
                    assert(host_tx.pop().has_value());
                    // Complete C so tag becomes free while tc is still alive (not resumed yet).
                    assert(host_rx.push(Tlp64::make_completion_data(reused_tag, 0xCCCC3333U)));
                    assert(io.poll_completions() == 1);

                    // Start D which reuses reused_tag.
                    td.emplace(read_task(io, 0x400U, done_d, val_d));
                    // resume: start awaiter D
                    td->resume();
                    assert(host_tx.pop().has_value());
                }
                // tc is now destroyed; it must NOT clear D's awaiting_coro or result_slot!
                assert(host_rx.push(Tlp64::make_completion_data(reused_tag, 0xDDDD4444U)));
                assert(io.poll_completions() == 1);
                Dispatcher::process();
                assert(!done_c);
                assert(done_d && val_d == 0xDDDD4444U && "destroying cancelled awaiter must not hang new tag owner");
            }
        }

        for (size_t i = 0; i < n_held; ++i) {
            io.release_tag(held[i]);
        }
    }

    // 4. StreamAwaiter keeps its own packet across deferred resume.
    {
        bool done_s1 = false, done_s2 = false;
        uint32_t val_s1 = 0, val_s2 = 0;
        auto s1 = stream_task(io, Channel::Telemetry, done_s1, val_s1);
        // resume: start stream awaiter 1
        s1.resume();
        Tlp64 p1{};
        p1.wire.type = ASP_TLP_TYPE_DMA_STREAM;
        p1.wire.channel = static_cast<uint8_t>(Channel::Telemetry);
        p1.set_payload_word(0, 0x11223344U);
        assert(host_rx.push(p1));
        assert(io.poll_completions() == 1);
        assert(!done_s1);

        // Start awaiter 2 before s1 resumes; deliver p2 (kept as carry since s1 woken in same pass,
        // so poll on next pass).
        auto s2 = stream_task(io, Channel::Telemetry, done_s2, val_s2);
        // resume: start stream awaiter 2
        s2.resume();
        Tlp64 p2{};
        p2.wire.type = ASP_TLP_TYPE_DMA_STREAM;
        p2.wire.channel = static_cast<uint8_t>(Channel::Telemetry);
        p2.set_payload_word(0, 0x55667788U);
        assert(host_rx.push(p2));
        assert(io.poll_completions() == 1);
        Dispatcher::process();
        assert(done_s1 && val_s1 == 0x11223344U && "stream awaiter 1 must receive packet 1");
        assert(done_s2 && val_s2 == 0x55667788U && "stream awaiter 2 must receive packet 2");
    }

    std::printf("CoroutineIoEngine tests: PASS\n");
    return 0;
}
