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
        (void)mallopt(M_TRIM_THRESHOLD, -1);
        (void)mallopt(M_MMAP_MAX, 0);
        if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) r.memory = errno;
        volatile unsigned char stack[256 * 1024];
        for (size_t i = 0; i < sizeof(stack); i += 4096) stack[i] = 0;
    }
    return r;
}

} // namespace abstractx::target::linux_rt

#endif // TARGETS_LINUX_REALTIME_HPP
