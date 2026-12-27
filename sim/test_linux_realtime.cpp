/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * @verifies [SPEC-LINUX-RT-01] targets/linux/SPECIFICATION.md
 * Priority and locked memory need rights a test run may not have: then the errors must say so.
 */
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstring>
#include <sys/resource.h>
#include <thread>

#include "realtime.hpp"

using namespace abstractx::target::linux_rt;

namespace {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kFakeMlock = true;
#else
constexpr bool kFakeMlock = false;
#endif
long locked_kb() {
    std::FILE* f = std::fopen("/proc/self/status", "r");
    assert(f != nullptr);
    char line[256];
    long kb = -1;
    while (std::fgets(line, sizeof(line), f) != nullptr) (void)std::sscanf(line, "VmLck: %ld", &kb);
    (void)std::fclose(f);
    return kb;
}
long page_faults() {
    rusage u{};
    assert(getrusage(RUSAGE_SELF, &u) == 0);
    return u.ru_minflt + u.ru_majflt;
}
}  // namespace

int main() {
    // 1. Nothing asked for: nothing changed.
    assert(make_realtime({}).ok() && sched_getscheduler(0) == SCHED_OTHER);

    // 2. A core that does not exist is reported.
    RealtimeSetup wrong;
    wrong.core = CPU_SETSIZE;
    assert(make_realtime(wrong).core == EINVAL && !make_realtime(wrong).ok());

    // 3. All three. What worked is really there; what did not has its reason.
    cpu_set_t all;
    assert(sched_getaffinity(0, sizeof(all), &all) == 0);
    int core = 0;
    while (!CPU_ISSET(static_cast<unsigned>(core), &all)) ++core;
    RealtimeSetup s;
    s.core = core;
    s.priority = 10;
    s.lock_memory = true;
    const RealtimeResult r = make_realtime(s);
    assert(r.core == 0 && sched_getcpu() == core);
    if (r.priority == 0) {
        assert((sched_getscheduler(0) & ~SCHED_RESET_ON_FORK) == SCHED_FIFO);
        std::thread([] { assert((sched_getscheduler(0) & ~SCHED_RESET_ON_FORK) == SCHED_OTHER); }).join();
    } else {
        assert(r.priority == EPERM && sched_getscheduler(0) == SCHED_OTHER);
    }
    // ASan and TSan replace mlockall() by one that says yes and does nothing: only the plain build checks this.
    if (r.memory == 0 && !kFakeMlock) {
        assert(locked_kb() > 0);
        const long before = page_faults();
        volatile unsigned char stack[128 * 1024];
        for (size_t i = 0; i < sizeof(stack); i += 4096) stack[i] = 1;
        assert(page_faults() == before);
    } else if (r.memory != 0) {
        assert(r.memory == ENOMEM || r.memory == EPERM);
    }
    std::printf("core ok, priority %s, locked memory %s (%ld kB)\n", r.priority ? std::strerror(r.priority) : "ok",
                r.memory ? std::strerror(r.memory) : "ok", locked_kb());
    return 0;
}
