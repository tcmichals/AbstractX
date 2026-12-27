/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Master Runtime Interface & Autonomous Domain Orchestrator
 * --------------------------------------------------------------------
 * The Single Authoritative Public API for all AbstractX applications.
 *
 * Encapsulates:
 * 1. Unified Configuration & Startup (init)
 * 2. Autonomous Component Placement (Core 0 vs Core 1, E906 vs Linux, SITL)
 * 3. Transparent CTF 1.8 Tracing & Stream Sinks (UDP :9870, File, Shared SRAM)
 * 4. Cooperative Coroutine Scheduling (spawn, step, step_async, run)
 *
 * Guarantee: Zero application #ifdef directives. 100% portable C++20.
 */

#ifndef ABSTRACTX_ABSTRACTX_HPP
#define ABSTRACTX_ABSTRACTX_HPP

#include "abstractx/coro.hpp"
#include "abstractx/deadline.hpp"
#include "abstractx/wake.hpp"
#include "abstractx/hal/platform.hpp"
#include "abstractx/trace/tracer.hpp"
#include "abstractx/trace/sink.hpp"
#include "abstractx/trace/trace_dispatcher.hpp"
#include "abstractx/hal/io_processor.hpp"
#include "abstractx/platform_topology.hpp"

namespace abstractx {

// Trace Sink Topology
enum class TraceSinkType : uint8_t {
    None           = 0,
    Udp            = 1, // Live UDP streaming (e.g. :9870 to Visualizer Studio)
    File           = 2, // Binary CTF file logging (e.g. "trace.ctf" for Babeltrace)
    SharedSramRing = 3  // E906/RP2350 shared memory to Linux remoteproc/msgbox
};

// Export BufferProfile from trace namespace
using trace::BufferProfile;

// Startup Tracing Configuration
struct TraceConfig {
    TraceSinkType sink_type{TraceSinkType::None};
    const char*   sink_target{nullptr}; // Destination IP ("127.0.0.1") or filepath ("trace.ctf")
    BufferProfile buffer_profile{BufferProfile::PingPong_1K_x2};
    uint16_t      port{9870};
    uint32_t      flush_watermark_bytes{1024};
    uint32_t      flush_interval_ms{10};
    // @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
    uint32_t      status_period_ms{1000};  // runtime status report, 0 = off
    // @impl [SPEC-TRACE-09] [SPEC-TRACE-10] docs/DESIGN_SPECIFICATION.md
    uint32_t      profile_hz{1000};        // PC samples per second (if the platform samples), 0 = off
    bool          timeline{true};          // resume / interrupt / idle spans
    // @impl [SPEC-TRACE-11] docs/DESIGN_SPECIFICATION.md
    bool          writer_thread{false};    // file and network writes on a second thread, never in step()
    uint64_t      writer_cores{0};         // CPU cores for it, one bit each; 0 = all
};

// Complete Master AbstractX Configuration
struct Config {
    TraceConfig                   trace{};
    hal::IoProcessorSetup         io_setup{};
    topology::PlatformTopologyTable topology{};
    bool                          enable_auto_placement{true};
};

/*
 * 1. Initialize AbstractX Master Runtime:
 *    Detects target silicon topology, configures HAL drivers, establishes SPSC rings,
 *    and launches hardware coprocessors / background workers automatically.
 */
bool init(const Config& config = {}) noexcept;

// Before the program ends, with TraceConfig::writer_thread: hands over everything recorded and waits until
// it is written. False: not all of it within timeout_ms. Call from the thread that calls step().
// @impl [SPEC-TRACE-11] docs/DESIGN_SPECIFICATION.md
bool trace_finish(uint32_t timeout_ms) noexcept;

/*
 * 2. Spawn Application Coroutine:
 *    Registers a user coroutine into the cooperative runtime dispatcher.
 *    Returns false (and destroys the task) when all task slots hold live tasks.
 */
bool spawn(coro::Task<void> task) noexcept;
// Same, and names the coroutine in the runtime status report.
// @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
bool spawn(coro::Task<void> task, const char* name) noexcept;

// Cooperative Step Awaiter that re-enqueues the coroutine handle into the Dispatcher
struct StepAwaiter {
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) noexcept;
    void await_resume() noexcept {}
};

// Event-driven pending-work bitmask for abstractx::step() ([SPEC-ARCH-06])
enum WorkFlags : uint32_t {
    kWorkDispatcher = 1u << 0,
    kWorkIoEgress   = 1u << 1,
    kWorkPlatform   = 1u << 2,
    kWorkTraceFlush = 1u << 3,
    kWorkTaskDone   = 1u << 4,
    kWorkAll        = 0x1Fu,
};

void notify_work(uint32_t flags) noexcept;

/*
 * 3. Cooperative Step in Synchronous Loops:
 *    Pumps the Dispatcher, drains ready coroutines, and services AbstractX I/O.
 *    Returns when the host must call again: kNow, a deadline in us of
 *    hal::get_timer_driver().get_time_us(), or kNever (only on a wake).
 */
// @impl [SPEC-ARCH-15] docs/DESIGN_SPECIFICATION.md
uint64_t step() noexcept;

// Longest run of consecutive step() calls that returned kNow ([SPEC-ARCH-15]): a coroutine that
// never waits keeps the host's thread busy; this makes it visible. reset = start a new window.
uint32_t longest_ready_run(bool reset = false) noexcept;

/*
 * 3a. Wake route ([SPEC-ARCH-15]): the host registers how to wake the thread that
 *     calls step(); an event source publishes first, then calls wake() (task/thread)
 *     or wake_from_isr() (interrupt). Both are no-ops until a host registers hooks.
 */
// (declared in abstractx/wake.hpp: WakeHooks, set_wake, wake, wake_from_isr)

/*
 * 4. Cooperative Step in Coroutine Loops:
 *    Usage: co_await abstractx::step_async();
 *    Cooperatively yields execution to let other coroutines and I/O run,
 *    automatically re-scheduling itself on the next Dispatcher cycle.
 */
StepAwaiter step_async() noexcept;


/*
 * 5. Master Application Runner:
 *    Drives step() until the user's primary coroutine completes. The CPU idles
 *    (platform_idle_wait) only when no coroutine is ready to run.
 */
void run(coro::Task<void> main_app_task);

/*
 * 6. AbstractX Service Coroutine:
 *    Pumps io_processor and flushes CTF traces. run() does not need it (step()
 *    already does this work); spawn it only when driving the Dispatcher from a
 *    custom loop that does not call step().
 */
coro::Task<void> service_task() noexcept;

/*
 * 7. Runtime Status:
 *    step() calls status_service(); loops that run outside step() for a long time
 *    (an interpreter's VM hook) call it too. status_deadline_us() is when the next
 *    report is due, so an idle loop can arm a wake for it.
 */
// @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
void status_service() noexcept;
uint64_t status_deadline_us() noexcept;

} // namespace abstractx

#endif // ABSTRACTX_ABSTRACTX_HPP
