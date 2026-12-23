// @verifies [SPEC-REACTOR-05] targets/linux/SPECIFICATION.md
/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Coroutines on a UDP socket run on the POSIX host's thread:
 *  1. idle, the host sleeps: no waits without an event
 *  2. 200 packets sent 1 ms apart by another thread each arrive, and long before a 1 ms poll would
 *  3. a coroutine that is always ready does not starve the socket
 *  4. a receiver destroyed while it waits is not resumed by a later packet
 */
#undef NDEBUG
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <thread>

#include "abstractx/abstractx.hpp"
#include "abstractx/host/posix_host.hpp"
#include "abstractx/reactor/async_socket.hpp"
#include "abstractx/reactor/post_ready.hpp"

using namespace abstractx;
using Clock = std::chrono::steady_clock;

namespace {
reactor::EpollReactor g_reactor;
reactor::AsyncUdpSocket g_rx{g_reactor};
constexpr size_t kPackets = 200;
std::array<int64_t, 2 * kPackets> g_late_ns{};
size_t g_got = 0;
bool g_spin = true;

int64_t now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }

coro::Task<void> receiver() {
    std::array<uint8_t, 64> buf{};
    for (;;) {
        const ssize_t n = co_await g_rx.recv_async(buf);
        if (n != static_cast<ssize_t>(sizeof(int64_t))) continue;
        int64_t sent = 0;
        std::memcpy(&sent, buf.data(), sizeof sent);
        if (g_got < g_late_ns.size()) g_late_ns[g_got] = now_ns() - sent;
        ++g_got;
    }
}
coro::Task<void> busy() {
    while (g_spin) co_await coro::yield();
}

void send(int fd, const sockaddr_in& to) {
    const int64_t t = now_ns();
    assert(::sendto(fd, &t, sizeof t, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to) == sizeof t);
}
bool got_all(void* want) noexcept { return g_got >= *static_cast<size_t*>(want); }
} // namespace

int main() {
    Config cfg{};
    cfg.trace.status_period_ms = 0;
    assert(init(cfg));
    assert(g_rx.bind(0, "127.0.0.1"));
    sockaddr_in to{};
    socklen_t len = sizeof to;
    assert(::getsockname(g_rx.fd(), reinterpret_cast<sockaddr*>(&to), &len) == 0);
    const int tx = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert(tx >= 0);

    assert(posix_host::watch(g_reactor.fd(), &reactor::post_ready, &g_reactor));
    assert(!posix_host::watch(g_reactor.fd(), &reactor::post_ready, &g_reactor) && "one watch per fd");
    assert(spawn(receiver(), "rx"));

    size_t want = 1;
    (void)posix_host::waits(true);
    assert(!posix_host::run_until(got_all, &want, 100'000));
    std::printf("[+] 1 idle for 100 ms: %u waits\n", posix_host::waits());
    assert(posix_host::waits() < 10);

    want = kPackets;
    std::thread sender([&] {
        for (size_t i = 0; i < kPackets; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            send(tx, to);
        }
    });
    assert(posix_host::run_until(got_all, &want, 5'000'000));
    sender.join();
    std::sort(g_late_ns.begin(), g_late_ns.begin() + kPackets);
    const int64_t median = g_late_ns[kPackets / 2];
    std::printf("[+] 2 %zu packets, median %lld ns from send to coroutine\n", g_got, static_cast<long long>(median));
    assert(median < 400'000 && "a loop that sleeps 1 ms has a median of 500 us");

    assert(spawn(busy(), "busy"));
    want = kPackets + 1;
    send(tx, to);
    assert(posix_host::run_until(got_all, &want, 1'000'000) && "the socket is served while a coroutine spins");
    g_spin = false;
    std::puts("[+] 3 a busy coroutine does not starve the socket");

    reactor::AsyncUdpSocket other{g_reactor};
    assert(other.bind(0, "127.0.0.1"));
    len = sizeof to;
    assert(::getsockname(other.fd(), reinterpret_cast<sockaddr*>(&to), &len) == 0);
    int resumed = 0;
    {
        auto waits_then_dies = [](reactor::AsyncUdpSocket& s, int& n) -> coro::Task<void> {
            std::array<uint8_t, 64> buf{};
            (void)co_await s.recv_async(buf);
            ++n;
        }(other, resumed);
        (void)waits_then_dies.resume();
    }
    send(tx, to);
    want = kPackets + 2;
    assert(!posix_host::run_until(got_all, &want, 20'000));
    assert(resumed == 0);
    std::puts("[+] 4 a destroyed receiver is not resumed");

    posix_host::unwatch(g_reactor.fd());
    ::close(tx);
    std::puts("[PASS] test_posix_host_watch");
    return 0;
}
