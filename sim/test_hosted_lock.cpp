/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Test: hosted InterruptLock on Linux [SPEC-ARCH-01]
 * A waiter must sleep, not spin: a spinning SCHED_FIFO waiter on the holder's core stops the
 * holder for good (Cubie A7Z board hang, 2026-12-23).
 * @verifies [SPEC-ARCH-01] docs/DESIGN_SPECIFICATION.md
 */
#include "abstractx/interrupt_lock.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <pthread.h>
#include <sched.h>
#include <thread>
#include <time.h>

namespace {

using abstractx::InterruptGuard;

uint64_t now_ns(clockid_t clock) {
    timespec t{};
    clock_gettime(clock, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1'000'000'000U + static_cast<uint64_t>(t.tv_nsec);
}

void sleep_ms(long ms) {
    const timespec t{.tv_sec = 0, .tv_nsec = ms * 1'000'000};
    nanosleep(&t, nullptr);
}

// The holder sleeps 100 ms with the lock held; the waiter must spend that time asleep.
bool waiter_sleeps() {
    std::atomic<bool> held{false};
    uint64_t cpu = 0, wall = 0;
    std::thread holder([&] {
        InterruptGuard outer;
        InterruptGuard nested;
        held.store(true);
        sleep_ms(100);
    });
    while (!held.load()) sleep_ms(1);
    std::thread waiter([&] {
        const uint64_t c = now_ns(CLOCK_THREAD_CPUTIME_ID), w = now_ns(CLOCK_MONOTONIC);
        { InterruptGuard g; }
        cpu = now_ns(CLOCK_THREAD_CPUTIME_ID) - c;
        wall = now_ns(CLOCK_MONOTONIC) - w;
    });
    holder.join();
    waiter.join();
    std::printf("waiter: %.1f ms waited, %.2f ms of CPU time\n", static_cast<double>(wall) / 1e6, static_cast<double>(cpu) / 1e6);
    return wall > 20'000'000U && cpu < wall / 5U;
}

// Two threads, many short sections: no update may be lost.
bool excludes() {
    constexpr int kRounds = 100'000;
    int shared = 0;
    const auto work = [&] {
        for (int i = 0; i < kRounds; ++i) {
            InterruptGuard outer;
            InterruptGuard nested;
            ++shared;
        }
    };
    std::thread a(work), b(work);
    a.join();
    b.join();
    return shared == 2 * kRounds;
}

enum class Result { Pass, Fail, Skipped };

// The board hang: holder and waiter are SCHED_FIFO on one core and the holder sleeps with the lock.
Result fifo_same_core() {
    // The rescuer outranks both, so a spinning waiter fails the test instead of the machine.
    const auto fifo = [](int priority) {
        const sched_param p{.sched_priority = priority};
        return pthread_setschedparam(pthread_self(), SCHED_FIFO, &p) == 0;
    };
    cpu_set_t before, one;
    if (sched_getaffinity(0, sizeof(before), &before) != 0) return Result::Skipped;
    int cpu = 0;
    while (cpu < CPU_SETSIZE && !CPU_ISSET(static_cast<size_t>(cpu), &before)) ++cpu;
    CPU_ZERO(&one);
    CPU_SET(static_cast<size_t>(cpu), &one);

    std::atomic<bool> held{false}, done{false}, refused{false};
    std::atomic<pthread_t> waiter_id{};
    std::thread holder([&] {
        if (!fifo(10) || pthread_setaffinity_np(pthread_self(), sizeof(one), &one) != 0) { refused = true; held = true; return; }
        InterruptGuard g;
        held.store(true);
        sleep_ms(50);
    });
    while (!held.load()) sleep_ms(1);
    if (refused) { holder.join(); return Result::Skipped; }
    std::thread waiter([&] {
        (void)fifo(10);
        pthread_setaffinity_np(pthread_self(), sizeof(one), &one);
        waiter_id.store(pthread_self());
        { InterruptGuard g; }
        done.store(true);
    });
    bool rescued = false;
    std::thread rescuer([&] {
        (void)fifo(20);
        for (int i = 0; i < 200 && !done.load(); ++i) sleep_ms(10);
        if (!done.load()) {
            rescued = true;
            const sched_param p{};
            pthread_setschedparam(waiter_id.load(), SCHED_OTHER, &p);
        }
    });
    rescuer.join();
    holder.join();
    waiter.join();
    return rescued ? Result::Fail : Result::Pass;
}

}  // namespace

int main() {
    if (!excludes()) { std::printf("[FAIL] lost updates\n"); return 1; }
    if (!waiter_sleeps()) { std::printf("[FAIL] the waiter spins while the holder sleeps\n"); return 1; }
    const Result r = fifo_same_core();
    if (r == Result::Fail) { std::printf("[FAIL] SCHED_FIFO waiter keeps the holder off its core\n"); return 1; }
    std::printf("[PASS] hosted InterruptLock: exclusion, waiter sleeps, SCHED_FIFO on one core %s\n",
                r == Result::Pass ? "ok" : "skipped (no realtime permission)");
    return 0;
}
