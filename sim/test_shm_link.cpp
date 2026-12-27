// @verifies [SPEC-SHM-01] targets/linux/SPECIFICATION.md
/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * TLPs through shared memory; a thread plays the co-processor, a socket pair plays the UIO device:
 *  1. ring: in order, a lapped reader goes on with recent packets and counts the rest, a damaged packet
 *     is not delivered, the count wraps over 0
 *  2. link on the POSIX host: 20,000 packets from another thread, in bursts of 1 to 8, all in order, none lost;
 *     idle, the host sleeps
 *  3. the co-processor restarts (memory cleared, then set up again): followed from its first packet
 *  4. set up again without a new generation, with a lower count: followed too
 *  5. a word written over again and again while it is read: never a mixed packet
 *  6. a packet taken between the co-processor's two writes (its number, then `head`) is not a restart
 *  7. packets to the co-processor: in order, the writer never waits, and goes on after a restart of either side
 */
#undef NDEBUG
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <sys/socket.h>
#include <thread>

#include "abstractx/abstractx.hpp"
#include "abstractx/host/posix_host.hpp"
#include "abstractx/reactor/async_shm_link.hpp"
#include "abstractx/reactor/post_ready.hpp"

using namespace abstractx;

namespace {
Tlp64 packet(uint32_t n) {
    Tlp64 t{};
    t.wire.tag = 1;
    t.wire.timestamp_ns = n;
    for (size_t i = 0; i < sizeof(t.wire.payload); ++i) t.wire.payload[i] = static_cast<uint8_t>(n * 31u + i);
    return t;
}
bool intact(const Tlp64& t) {
    const Tlp64 want = packet(static_cast<uint32_t>(t.wire.timestamp_ns));
    return std::memcmp(&t.wire, &want.wire, sizeof t.wire) == 0;
}

// The co-processor's side
struct Remote {
    shm::Window& w;
    int fd;
    shm::Writer<64> writer{w.to_host};
    void clear() {   // what the loader does
        auto* p = reinterpret_cast<uint32_t*>(&w);
        for (size_t i = 0; i < sizeof(w) / 4; ++i) shm::detail::store(p[i], 0u);
    }
    void start(uint32_t generation) {
        writer.reset();
        shm::detail::store(w.generation, generation);
        shm::detail::store(w.magic, shm::Window::kMagic);
        wake();
    }
    void wake() {   // a full queue already holds a wake-up, as the message box does
        const uint32_t one = 1;
        const ssize_t n = ::write(fd, &one, sizeof one);
        assert(n == sizeof one || errno == EAGAIN);
    }
};

reactor::EpollReactor g_reactor;
struct Seen { uint32_t count{0}, last{0}, wrong{0}; } g_seen;
std::atomic<uint32_t> g_taken{0};   // for the writer's pace

coro::Task<void> reader(reactor::AsyncShmLink& link) {
    for (;;) {
        Tlp64 t{};
        while (link.pop(t)) {
            const auto n = static_cast<uint32_t>(t.wire.timestamp_ns);
            if (!intact(t) || (n != g_seen.last + 1u && n != 1u)) ++g_seen.wrong;
            g_seen.last = n;
            g_taken.store(++g_seen.count);
        }
        if (!co_await link.wait()) co_return;
    }
}
bool got(void* want) noexcept { return g_seen.count >= *static_cast<uint32_t*>(want); }
void run_to(uint32_t count) {
    assert(posix_host::run_until(got, &count, 20'000'000) && "all packets come");
    assert(g_seen.wrong == 0 && g_seen.count == count);
}
} // namespace

int main() {
    {   // 1
        auto ring = std::make_unique<shm::Ring<64>>();
        shm::Writer<64> w{*ring};
        shm::Reader<64> r{*ring};
        Tlp64 t{};
        assert(!r.get(t));
        for (uint32_t n = 1; n <= 5000; ++n) {
            w.put(packet(n));
            assert(r.get(t) && t.wire.timestamp_ns == n && intact(t));
            assert(!r.get(t));
        }
        for (uint32_t n = 5001; n <= 5200; ++n) w.put(packet(n));
        uint32_t taken = 0, last = 5000;
        while (r.get(t)) { assert(intact(t) && t.wire.timestamp_ns > last); last = static_cast<uint32_t>(t.wire.timestamp_ns); ++taken; }
        assert(last == 5200 && taken == 32 && taken + r.lost() == 200 && "lost ones are counted");
        w.put(packet(5201));
        ring->slots[5201 % 64].data[3] ^= 1u;
        w.put(packet(5202));
        const uint32_t lost = r.lost();
        assert(r.get(t) && t.wire.timestamp_ns == 5202 && r.lost() == lost + 1 && "a damaged packet is dropped");
        assert(shm::detail::after(0xFFFFFFFFu) == 1u);
        std::puts("[+] 1 ring");
    }
    {   // 5
        auto ring = std::make_unique<shm::Ring<4>>();
        std::atomic<bool> stop{false};
        std::thread other{[&] {
            shm::Writer<4> w{*ring};
            for (uint32_t n = 1; !stop.load(); ++n) w.put(packet(n));
        }};
        shm::Reader<4> r{*ring};
        Tlp64 t{};
        uint32_t taken = 0;
        uint64_t last = 0;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (std::chrono::steady_clock::now() < end) {
            if (!r.get(t)) continue;
            assert(intact(t) && t.wire.timestamp_ns > last);
            last = t.wire.timestamp_ns;
            ++taken;
        }
        stop.store(true);
        other.join();
        assert(taken > 0);
        std::printf("[+] 5 lapped all the time: %u whole packets, %u lost\n", taken, r.lost());
    }

    Config cfg{};
    cfg.trace.status_period_ms = 0;
    assert(init(cfg));
    int fds[2]{};
    assert(::socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) == 0);
    static shm::Window window{};   // static: the reader task lives until the program ends
    Remote remote{window, fds[1]};
    static reactor::AsyncShmLink link{g_reactor};
    link.attach(fds[0], window);
    assert(posix_host::watch(g_reactor.fd(), &reactor::post_ready, &g_reactor));
    assert(spawn(reader(link), "link"));

    {   // 6: the packet is taken after its number is written and before `head` is: not a restart
        int pair[2]{};
        assert(::socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair) == 0);
        auto w = std::make_unique<shm::Window>();
        reactor::AsyncShmLink l{g_reactor};
        Remote r{*w, pair[1]};
        r.start(3);
        l.attach(pair[0], *w);
        Tlp64 t{};
        for (uint32_t n = 1; n <= 200; ++n) {
            r.writer.put(packet(n));
            shm::detail::store(w->to_host.head, n - 1u);
            assert(l.pop(t) && t.wire.timestamp_ns == n);
            assert(!l.pop(t) && "no old packet comes again");
            assert(!l.wait().await_ready() && "nothing to take: sleep");
            shm::detail::store(w->to_host.head, n);
            assert(!l.pop(t));
        }
        assert(l.restarts() == 0 && l.lost() == 0);
        l.close();
        ::close(pair[1]);
        std::puts("[+] 6 a packet taken before its head is not a restart");
    }

    // 2: the reader waits before the co-processor is up
    uint32_t want = 1;
    (void)posix_host::waits(true);
    assert(!posix_host::run_until(got, &want, 100'000) && !link.running());
    assert(posix_host::waits(true) <= 5 && "idle, the host sleeps");
    constexpr uint32_t kPackets = 20'000;
    std::thread other{[&] {
        remote.start(7);
        uint32_t n = 0;
        while (n < kPackets) {
            for (uint32_t burst = 1 + n % 8; burst > 0 && n < kPackets; --burst) remote.writer.put(packet(++n));
            remote.wake();
            // not more than half a ring ahead: a lapped reader is cases 1 and 5
            while (n - g_taken.load() > 32) std::this_thread::yield();
        }
    }};
    run_to(kPackets);
    other.join();
    assert(link.lost() == 0 && link.restarts() == 0);
    std::puts("[+] 2 20,000 packets from another thread, in order, none lost");

    // 3
    remote.clear();
    assert(!link.running());
    remote.start(9);
    for (uint32_t n = 1; n <= 10; ++n) remote.writer.put(packet(n));
    remote.wake();
    run_to(kPackets + 10);
    assert(link.restarts() == 1);
    // 4
    remote.clear();
    remote.start(9);
    for (uint32_t n = 1; n <= 5; ++n) remote.writer.put(packet(n));
    remote.wake();
    run_to(kPackets + 15);
    assert(link.restarts() == 2 && link.lost() == 0);
    std::puts("[+] 3, 4 a restarted co-processor is followed from its first packet");
    // 7
    remote.clear();
    assert(!link.send(packet(1)));                               // nobody there
    remote.start(11);
    shm::Reader<32> taken{remote.w.to_remote};
    Tlp64 got{};
    uint32_t next = 1;
    for (; next <= 100; ++next) assert(link.send(packet(next)) && taken.get(got) && intact(got) && got.wire.timestamp_ns == next);
    {   // Linux's program starts again while the co-processor runs
        const int other_fd = ::open("/dev/null", O_RDWR);
        reactor::AsyncShmLink again{g_reactor};
        again.attach(other_fd, remote.w);
        for (; next <= 200; ++next) assert(again.send(packet(next)) && taken.get(got) && intact(got) && got.wire.timestamp_ns == next);
        for (; next <= 300; ++next) assert(again.send(packet(next)));   // nobody takes them: the writer does not wait
    }
    assert(taken.get(got) && intact(got) && got.wire.timestamp_ns > 280 && taken.lost() > 80);
    while (taken.get(got)) {}
    assert(got.wire.timestamp_ns == 300);
    // the co-processor starts again while Linux's program runs
    remote.clear();
    remote.start(13);
    shm::Reader<32> fresh{remote.w.to_remote};
    assert(link.send(packet(301)) && fresh.get(got) && got.wire.timestamp_ns == 301);
    assert(!fresh.get(got) && fresh.lost() == 0);
    // again, and its `generation` is the one it had before (a clock that starts at 0 with the processor)
    remote.clear();
    remote.start(13);
    shm::Reader<32> same{remote.w.to_remote};
    assert(link.send(packet(302)) && same.get(got) && got.wire.timestamp_ns == 302 && "taken at once, not 32 packets later");
    // Linux wrote a packet while the memory was cleared: its number is far away. The reader goes on from there.
    remote.clear();
    remote.start(15);
    shm::Reader<32> late{remote.w.to_remote};
    shm::Writer<32> stale{remote.w.to_remote};
    stale.start_at(5000u);
    stale.put(packet(303));
    assert(!late.get(got) && late.rejoin() && !late.rejoin());
    assert(link.send(packet(304)) && late.get(got) && got.wire.timestamp_ns == 304 && late.rejoined() == 1);
    assert(!late.get(got) && !late.rejoin() && "a reader that is up to date does not rejoin");
    {   // the packet is taken after its number is written and before head is: the reader is one ahead, and must not step back
        const uint32_t head = shm::detail::load(remote.w.to_remote.head);
        assert(link.send(packet(305)));
        shm::detail::store(remote.w.to_remote.head, head);           // as if the writer had stopped between its two stores
        assert(late.get(got) && got.wire.timestamp_ns == 305);
        assert(!late.rejoin() && !late.get(got) && "the same packet is not delivered again");
        shm::detail::store(remote.w.to_remote.head, shm::detail::after(head));
        assert(!late.get(got) && !late.rejoin());
    }
    std::puts("[+] 7 packets to the co-processor: in order, never waits, goes on after a restart of either side");
    ::close(fds[1]);
    std::puts("test_shm_link: PASS");
    return 0;
}
