/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Real-time set-up of a Linux thread ([SPEC-LINUX-RT-01])
 */
#ifndef TARGETS_LINUX_REALTIME_HPP
#define TARGETS_LINUX_REALTIME_HPP

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <malloc.h>
#include <sched.h>
#include <sys/mman.h>

namespace abstractx::target::linux_rt {

struct RealtimeSetup {
    int  core{-1};            // -1: leave it on all cores
    int  priority{0};         // SCHED_FIFO 1..99; 0: leave the scheduling as it is
    bool lock_memory{false};
};

// 0: done, or not asked for. Otherwise the errno.
struct RealtimeResult {
    int core{0};
    int priority{0};
    int memory{0};
    bool ok() const noexcept { return core == 0 && priority == 0 && memory == 0; }
};

// For the calling thread; the memory of the whole process. Start other threads before it.
// @impl [SPEC-LINUX-RT-01] targets/linux/SPECIFICATION.md
inline RealtimeResult make_realtime(const RealtimeSetup& setup) noexcept {
    RealtimeResult r;
    if (setup.core >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        if (setup.core < CPU_SETSIZE) CPU_SET(static_cast<unsigned>(setup.core), &set);
        if (sched_setaffinity(0, sizeof(set), &set) != 0) r.core = errno;
    }
    if (setup.priority > 0) {
        sched_param p{};
        p.sched_priority = setup.priority;
        // Reset on fork: a thread started later does not inherit the priority.
        if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &p) != 0) r.priority = errno;
    }
    if (setup.lock_memory) {
        // Freed memory stays with the process: fetching it again would be a page fault.
        // Other threads may run: each call sets one limit, and they see the old or the new one. Both are valid.
        (void)mallopt(M_TRIM_THRESHOLD, -1);  // NOLINT(concurrency-mt-unsafe): see above
        (void)mallopt(M_MMAP_MAX, 0);         // NOLINT(concurrency-mt-unsafe): see above
        if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) r.memory = errno;
        volatile unsigned char stack[256 * 1024];
        for (size_t i = 0; i < sizeof(stack); i += 4096) stack[i] = 0;
    }
    return r;
}

// Every core but this one, one bit each (the first 64 cores): for the threads that must stay off a real-time thread's core.
inline uint64_t cores_without(int core, long count) noexcept {
    if (count < 2 || core < 0 || core >= 64) return 0;
    const uint64_t all = count >= 64 ? ~uint64_t{0} : (uint64_t{1} << count) - 1u;
    return all & ~(uint64_t{1} << core);
}

// Keeps the calling thread on these cores. 0: done, or cores is 0 (nothing asked). Otherwise the errno.
// @impl [SPEC-LINUX-RT-02] targets/linux/SPECIFICATION.md
inline int stay_on_cores(uint64_t cores) noexcept {
    if (cores == 0) return 0;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (unsigned c = 0; c < 64; ++c) {
        if (((cores >> c) & 1u) != 0u) CPU_SET(c, &set);
    }
    return sched_setaffinity(0, sizeof(set), &set) == 0 ? 0 : errno;
}

// Back to an ordinary thread on all cores: before a program starts itself again (exec keeps priority and cores).
// The memory stays locked until then. 0: done. Otherwise the errno of the first call that failed.
// @impl [SPEC-LINUX-RT-02] targets/linux/SPECIFICATION.md
inline int make_ordinary() noexcept {
    const sched_param ordinary{};
    const int priority = sched_setscheduler(0, SCHED_OTHER, &ordinary) == 0 ? 0 : errno;
    cpu_set_t all;
    CPU_ZERO(&all);
    for (unsigned c = 0; c < CPU_SETSIZE; ++c) CPU_SET(c, &all);
    const int cores = sched_setaffinity(0, sizeof(all), &all) == 0 ? 0 : errno;
    return priority != 0 ? priority : cores;
}

} // namespace abstractx::target::linux_rt

#endif // TARGETS_LINUX_REALTIME_HPP
