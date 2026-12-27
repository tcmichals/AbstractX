/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * @verifies [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md (Linux: a clock from init(), busy and idle time)
 */
#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

#include "abstractx/abstractx.hpp"
#include "abstractx/host/posix_host.hpp"
#include "abstractx/trace/runtime_stats.hpp"

using namespace abstractx;
using Clock = std::chrono::steady_clock;

namespace {
bool g_done = false;
constexpr int kRounds = 20;

// Works 1 ms, sleeps 4 ms.
coro::Task<void> worker() {
    for (int i = 0; i < kRounds; ++i) {
        const auto until = Clock::now() + std::chrono::milliseconds(1);
        while (Clock::now() < until) {}
        co_await hal::get_timer_driver().sleep_us_async(4'000);
    }
    g_done = true;
}
} // namespace

int main() {
    const std::string path = "/tmp/abx_linux_profile_" + std::to_string(::getpid()) + ".ctf";
    Config cfg{};
    cfg.trace.sink_type = TraceSinkType::File;
    cfg.trace.sink_target = path.c_str();
    cfg.trace.status_period_ms = 10;
    assert(init(cfg));
    assert(stats::g_state.hz != 0 && "init() sets the cycle clock on Linux");
    stats::reset();
    const auto start = Clock::now();
    assert(spawn(worker(), "worker"));
    assert(posix_host::run_until([](void*) noexcept { return g_done; }, nullptr, 10'000'000));
    const double wall = std::chrono::duration<double>(Clock::now() - start).count();

    const double hz = stats::g_state.hz;
    double run = 0;
    for (const auto& t : stats::g_state.tasks) if (t.name && std::strcmp(t.name, "worker") == 0) run = double(t.run_cycles) / hz;
    const double idle = double(stats::g_state.idle_cycles) / hz;
    std::printf("wall %.4f s, worker %.4f s, idle %.4f s\n", wall, run, idle);
    // Bounds that a loaded PC cannot break: a busy PC makes each part longer, never shorter.
    assert(run >= kRounds * 0.001 && run <= wall);
    assert(idle >= kRounds * 0.004 * 0.5 && run + idle <= wall * 1.001);

    // Step through the file by packet size: it must end exactly at the last byte.
    std::FILE* f = std::fopen(path.c_str(), "rb");
    assert(f);
    std::vector<unsigned char> data(1u << 22);
    data.resize(std::fread(data.data(), 1, data.size(), f));
    std::fclose(f);
    ::unlink(path.c_str());
    size_t at = 0, packets = 0;
    while (at < data.size()) {
        uint32_t magic = 0, bits = 0;
        assert(at + 40 <= data.size());
        std::memcpy(&magic, &data[at], 4);
        std::memcpy(&bits, &data[at + 8], 4);
        assert(magic == trace::CTF_MAGIC && "packet_size_bits leads to the next packet");
        at += bits / 8;
        ++packets;
    }
    assert(at == data.size() && packets > 3);
    std::printf("[PASS] test_linux_profile: %zu packets\n", packets);
    return 0;
}
