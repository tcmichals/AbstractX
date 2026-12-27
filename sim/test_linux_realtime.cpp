/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * @verifies [SPEC-LINUX-RT-01] targets/linux/SPECIFICATION.md
 * @verifies [SPEC-LINUX-RT-02] targets/linux/SPECIFICATION.md: cores_without(), stay_on_cores(), make_ordinary()
 * Priority and locked memory need rights a test run may not have: then the errors must say so.
 */
#undef NDEBUG
#include "realtime.hpp"   // first: it must compile with nothing before it

#include <cassert>
#include <cstdio>
#include <cstring>
#include <sys/resource.h>
#include <thread>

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

    // 4. The other cores: every core but the real-time one; none when there is only one core or no core was given
    assert(cores_without(1, 4) == 0b1101u && cores_without(0, 2) == 0b10u && cores_without(3, 64) == ~(uint64_t{1} << 3));
    assert(cores_without(0, 1) == 0 && cores_without(-1, 4) == 0 && cores_without(64, 128) == 0 && cores_without(2, 100) == ~uint64_t{4});

    // 5. A thread is put on given cores; 0 changes nothing; a core that is not there is reported.
    // This thread itself: with the memory locked a new thread's stack may not fit in the limit of a test run.
    int other = -1;
    for (int c = 0; c < 64 && other < 0; ++c) {
        if (c != core && CPU_ISSET(static_cast<unsigned>(c), &all)) other = c;
    }
    cpu_set_t now;
    assert(stay_on_cores(0) == 0 && sched_getaffinity(0, sizeof(now), &now) == 0 && CPU_COUNT(&now) == 1 && CPU_ISSET(static_cast<unsigned>(core), &now));
    if (other >= 0) {
        assert(stay_on_cores(uint64_t{1} << other) == 0 && sched_getcpu() == other);
        assert(sched_getaffinity(0, sizeof(now), &now) == 0 && CPU_COUNT(&now) == 1);
    }
    if (!CPU_ISSET(63, &all)) assert(stay_on_cores(uint64_t{1} << 63) == EINVAL);

    // 6. Back to an ordinary thread on all the cores it had: what a program does before it starts itself again
    assert(make_ordinary() == 0 && sched_getscheduler(0) == SCHED_OTHER);
    cpu_set_t after;
    cpu_set_t both;
    assert(sched_getaffinity(0, sizeof(after), &after) == 0);
    CPU_AND(&both, &after, &all);
    assert(CPU_EQUAL(&both, &all) && "every core it had; more when the test was started on some cores only (taskset)");
    std::printf("other cores, a thread on its cores (%s), ordinary again on %d cores\n", other >= 0 ? "moved" : "one core only", CPU_COUNT(&after));
    return 0;
}
