/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Linux Platform Hooks & Lifecycle Functions
 */

#include "abstractx/hal/platform.hpp"
#include "abstractx/trace/runtime_stats.hpp"
#include "trace_writer.hpp"
#include <ctime>
#include <thread>
#include <chrono>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cstring>

namespace abstractx::hal {

static int g_udp_sock = -1;
static struct sockaddr_in g_dest_addr{};

void platform_init() noexcept {
    // @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md (Linux: 10 ns steps, so 32-bit counters wrap after 42 s)
    stats::set_cycle_clock(+[]() noexcept -> uint64_t {
        timespec ts{};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<uint64_t>(ts.tv_sec) * 100'000'000u + static_cast<uint64_t>(ts.tv_nsec) / 10u;
    }, 100'000'000u);
    g_udp_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_udp_sock >= 0) {
        int broadcast = 1;
        setsockopt(g_udp_sock, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));
        std::memset(&g_dest_addr, 0, sizeof(g_dest_addr));
        g_dest_addr.sin_family = AF_INET;
        g_dest_addr.sin_port = htons(9870);
        g_dest_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    }
}

void platform_launch_processing_domain(void (*entry)()) noexcept {
    if (entry) {
        std::thread worker_thread(entry);
        worker_thread.detach();
    }
}

// @impl [SPEC-TGT-05] targets/SPECIFICATION.md
void platform_idle_wait() noexcept {
    stats::idle_begin();
    std::this_thread::sleep_for(std::chrono::microseconds(100));
    stats::idle_end();
}

void platform_poll_network() noexcept {
    // Linux network polling
}

// Host: static pool + sinks; the kernel copies on write()/sendto().
trace::ITraceTransport* platform_trace_transport() noexcept {
    return nullptr;
}

static TraceWriter g_trace_writer;

// @impl [SPEC-TRACE-11] docs/DESIGN_SPECIFICATION.md
trace::ITraceTransport* platform_trace_writer(void (*write)(const uint8_t*, size_t), uint64_t cores) noexcept {
    g_trace_writer.stop();
    return write != nullptr && g_trace_writer.start(write, cores) ? &g_trace_writer : nullptr;
}

bool platform_trace_writer_drain(uint32_t timeout_ms) noexcept { return g_trace_writer.drain(timeout_ms); }

void platform_send_telemetry(const uint8_t* data, size_t len) noexcept {
    if (g_udp_sock >= 0 && data && len > 0) {
        sendto(g_udp_sock, data, len, 0,
               reinterpret_cast<struct sockaddr*>(&g_dest_addr), sizeof(g_dest_addr));
    }
}

} // namespace abstractx::hal
