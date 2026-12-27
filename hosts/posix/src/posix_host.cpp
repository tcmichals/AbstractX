/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * @impl [SPEC-ARCH-16] docs/DESIGN_SPECIFICATION.md (POSIX host: eventfd + ppoll, timeout = deadline)
 */
#include "abstractx/host/posix_host.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <ctime>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include "abstractx/abstractx.hpp"
#include "abstractx/trace/runtime_stats.hpp"

namespace abstractx::posix_host {
namespace {

// shared: created once and never closed, so a wake() racing the end of a run writes a valid fd
// (closing it let a late wake() write into a reused fd number: found by TSan, 2026-11-04)
std::atomic<int> s_efd{-1};
std::atomic<bool> s_stop{false};     // shared: stop() from any thread; run() reads
std::atomic<uint32_t> s_waits{0};    // shared: run() counts; anyone reads
thread_local bool t_is_host = false; // the thread running loop(): it is awake, so no self-wake

void wake_hook() noexcept {
    if (t_is_host) return;  // a post from the AbstractX thread itself: step() sees it
    const int fd = s_efd.load(std::memory_order_acquire);
    if (fd >= 0) {
        const uint64_t one = 1;
        (void)!::write(fd, &one, sizeof one);  // a counter: a wake before the wait is not lost
    }
}

uint64_t now_us() noexcept {
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);  // the clock LinuxTimerDriver::get_time_us() uses
    return static_cast<uint64_t>(ts.tv_sec) * 1'000'000u + static_cast<uint64_t>(ts.tv_nsec) / 1'000u;
}

struct Watch {
    int fd{-1};
    ReadyFn ready{nullptr};
    void* ctx{nullptr};
};
std::array<Watch, kMaxWatches> s_watches{};  // host thread only (watch() before run() is the same thread)
uint32_t s_watched{0};

// Block until a wake, a watched fd or the deadline (kNever: no deadline), never longer than limit_us
// from now. With a deadline of kNow it only looks at the watched fds: a busy coroutine cannot starve them.
void wait_for(int fd, uint64_t deadline_us, uint64_t limit_us) noexcept {
    const uint64_t now = now_us();
    uint64_t until = deadline_us < limit_us ? deadline_us : limit_us;
    if (until <= now) {
        if (s_watched == 0) return;
        until = now;
    }
    const uint64_t d = until - now;
    timespec ts{static_cast<time_t>(d / 1'000'000u), static_cast<long>((d % 1'000'000u) * 1'000u)};
    std::array<pollfd, kMaxWatches + 1> p{};
    std::array<Watch, kMaxWatches> seen{};   // a callback may change s_watches
    p[0] = {fd, POLLIN, 0};
    nfds_t n = 1;
    for (const Watch& w : s_watches) {
        if (w.fd < 0) continue;
        seen[n - 1] = w;
        p[n++] = {w.fd, POLLIN, 0};
    }
    // @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md (the sleep is idle time; a look at the fds is not)
    if (d != 0) {
        s_waits.fetch_add(1, std::memory_order_relaxed);
        stats::idle_begin();
    }
    const int woken = ::ppoll(p.data(), n, until == kNever ? nullptr : &ts, nullptr);
    if (d != 0) stats::idle_end();
    if (woken <= 0) return;
    if (p[0].revents != 0) {
        uint64_t v = 0;
        (void)!::read(fd, &v, sizeof v);  // clear the wake count
    }
    for (nfds_t i = 1; i < n; ++i) {
        if (p[i].revents != 0) seen[i - 1].ready(seen[i - 1].ctx);
    }
}

int the_eventfd() noexcept {
    static const int fd = [] {
        const int f = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        s_efd.store(f, std::memory_order_release);
        return f;
    }();
    return fd;
}

bool loop(DoneFn done, void* ctx, uint64_t limit_us) noexcept {
    const int fd = the_eventfd();
    if (fd < 0) return false;
    set_wake({&wake_hook, &wake_hook});
    t_is_host = true;
    bool ok = false;
    for (;;) {
        const uint64_t next = step();
        if (done != nullptr && done(ctx)) { ok = true; break; }
        if (s_stop.exchange(false, std::memory_order_acq_rel)) break;
        if (limit_us != kNever && now_us() >= limit_us) break;
        wait_for(fd, next, limit_us);  // kNow: returns at once
    }
    t_is_host = false;
    set_wake({});  // a wake() after this only increments the counter; the next run clears it
    return ok;
}

} // namespace

// @impl [SPEC-ARCH-16] docs/DESIGN_SPECIFICATION.md (10: the host that passes the conformance checks)
bool run_until(DoneFn done, void* ctx, uint64_t give_up_us) noexcept {
    return loop(done, ctx, now_us() + give_up_us);
}

bool watch(int fd, ReadyFn ready, void* ctx) noexcept {
    if (fd < 0 || ready == nullptr) return false;
    Watch* place = nullptr;
    for (Watch& w : s_watches) {
        if (w.fd == fd) return false;
        if (w.fd < 0 && place == nullptr) place = &w;
    }
    if (place == nullptr) return false;
    *place = Watch{fd, ready, ctx};
    ++s_watched;
    return true;
}

void unwatch(int fd) noexcept {
    if (fd < 0) return;
    for (Watch& w : s_watches) {
        if (w.fd != fd) continue;
        w = Watch{};
        --s_watched;
    }
}

void run() noexcept { (void)loop(nullptr, nullptr, kNever); }

void stop() noexcept {
    s_stop.store(true, std::memory_order_release);
    const int fd = s_efd.load(std::memory_order_acquire);
    if (fd >= 0) {
        const uint64_t one = 1;
        (void)!::write(fd, &one, sizeof one);
    }
}

uint32_t waits(bool reset) noexcept {
    return reset ? s_waits.exchange(0, std::memory_order_relaxed) : s_waits.load(std::memory_order_relaxed);
}

} // namespace abstractx::posix_host
