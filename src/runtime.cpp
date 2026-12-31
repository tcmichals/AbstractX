/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Master Runtime Implementation
 * ---------------------------------------
 * Authoritative single runtime orchestrator for AbstractX applications.
 */

#include "abstractx/cold.hpp"
#include "abstractx/abstractx.hpp"
#include "abstractx/trace/sink.hpp"
#include "abstractx/trace/trace_dispatcher.hpp"
#include "abstractx/trace/runtime_stats.hpp"
#include "abstractx/trace/step_profile.hpp"
#include "abstractx/trace/event_trace.hpp"
#include <etl/vector.h>
#include <cstdio>

namespace abstractx {

// @impl [SPEC-TRACE-12] docs/DESIGN_SPECIFICATION.md
static_assert(stats::kStreamId < trace::kFirstAppStream && events::kProfileStream < trace::kFirstAppStream &&
              events::kTimelineStream < trace::kFirstAppStream, "streams 64 to 255 belong to applications");

namespace {

Config g_config{};
bool g_initialized{false};

// Fixed pool of active spawned application coroutines (0 B dynamic heap)
constexpr size_t MAX_ACTIVE_TASKS = 16;
etl::vector<coro::Task<void>, MAX_ACTIVE_TASKS> g_tasks;

// shared: ISRs / completion hooks set bits via fetch_or, step() takes via exchange; std::atomic
std::atomic<uint32_t> g_pending_work{0};

void on_spawned_task_done(void*) noexcept {
    g_pending_work.fetch_or(kWorkTaskDone, std::memory_order_release);
}

// Active trace sinks (0 B dynamic heap)
trace::FileTraceSink g_file_sink;
trace::UdpTraceSink  g_udp_sink;
trace::NullTraceSink g_null_sink;
trace::ITraceSink*   g_active_sink{&g_null_sink};

void trace_flush_callback(const uint8_t* data, size_t len, void* /*context*/) {
    if (!data || len == 0) {
        return;
    }
    if (g_active_sink && g_active_sink != &g_null_sink) {
        g_active_sink->write(data, len);
        g_active_sink->flush();
    } else {
        hal::platform_send_telemetry(data, len);
    }
}

uint64_t g_status_due_us{0};

// @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
void copy_name(char* dst, size_t cap, const char* src) noexcept {
    for (size_t i = 0; src && i + 1 < cap && src[i]; ++i) dst[i] = src[i];
}

// @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
void emit_status(uint64_t now_us) noexcept {
    stats::account();
    stats::PlatformStats plat{};
    hal::platform_runtime_stats(plat);
    const auto& st = stats::g_state;

    stats::RuntimeStatsHeader hdr{};
    for (const auto& t : st.tasks) {
        if (t.frame != 0 || t.resumes != 0) ++hdr.n_tasks;
    }
    hdr.n_drivers = static_cast<uint8_t>(plat.n_drivers < stats::kMaxDrivers ? plat.n_drivers : stats::kMaxDrivers);
    hdr.timestamp_us = now_us;
    hdr.cycle_hz = st.hz;
    hdr.cycles = static_cast<uint32_t>(st.mark);
    hdr.idle_cycles = static_cast<uint32_t>(st.idle_cycles);
    hdr.steps = st.steps;
    hdr.pool_used = static_cast<uint32_t>(coro::coro_pool_used());
    hdr.pool_high_water = static_cast<uint32_t>(coro::coro_pool_high_water());
    hdr.pool_capacity = static_cast<uint32_t>(coro::coro_pool_capacity());
    hdr.dropped_resumes = Dispatcher::dropped_resumes();
    hdr.queue_depth = static_cast<uint16_t>(Dispatcher::queue_depth());
    hdr.queue_capacity = static_cast<uint16_t>(Dispatcher::QUEUE_CAPACITY);
    hdr.queue_high_water = static_cast<uint16_t>(Dispatcher::high_water());  // [SPEC-ARCH-16] 5a
    hdr.trace_discarded = static_cast<uint32_t>(trace::g_tracer.get_discarded_count());

    const size_t bytes = sizeof(hdr) + hdr.n_tasks * sizeof(stats::TaskStatsRecord) +
                         hdr.n_drivers * sizeof(stats::DriverStatsRecord);
    (void)trace::g_tracer.emit_stream_packet(stats::kStreamId, bytes, [&](uint8_t* dst) {
        __builtin_memcpy(dst, &hdr, sizeof(hdr));
        dst += sizeof(hdr);
        for (const auto& t : st.tasks) {
            if (t.frame == 0 && t.resumes == 0) continue;
            stats::TaskStatsRecord r{};
            copy_name(r.name, sizeof(r.name), t.name);
            r.frame_addr = static_cast<uint32_t>(t.frame);
            r.resumes = t.resumes;
            r.run_cycles = static_cast<uint32_t>(t.run_cycles);
            r.max_cycles = t.max_cycles > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(t.max_cycles);
            __builtin_memcpy(dst, &r, sizeof(r));
            dst += sizeof(r);
        }
        for (size_t i = 0; i < hdr.n_drivers; ++i) {
            const auto& d = plat.drivers[i];
            stats::DriverStatsRecord r{};
            copy_name(r.name, sizeof(r.name), d.name);
            r.id = d.id;
            r.events = d.events;
            r.cycles = d.cycles;
            r.errors = d.errors;
            __builtin_memcpy(dst, &r, sizeof(r));
            dst += sizeof(r);
        }
    }, now_us);
}

// Profiler samples ([SPEC-TRACE-09]) and timeline spans ([SPEC-TRACE-10]) into CTF packets:
// when a packet is full, or `wait_us` after the first waiting item. A packet the transport
// cannot take stays in the ring for the next call.
// @impl [SPEC-TRACE-09] [SPEC-TRACE-10] docs/DESIGN_SPECIFICATION.md
template <typename T, typename Header>
void drain_once(events::Ring<T>& ring, uint8_t stream, size_t max_n, uint64_t wait_us,
                Header hdr, uint64_t now_us) noexcept {
    uint32_t n = ring.size();
    if (n == 0) {
        ring.first_wait_us = 0;
        return;
    }
    if (!hal::platform_trace_listening()) {  // nobody reads: empty the ring, no drops counted
        ring.tail.store(ring.tail.load(std::memory_order_relaxed) + n, std::memory_order_release);
        ring.first_wait_us = 0;
        return;
    }
    if (ring.first_wait_us == 0) ring.first_wait_us = now_us;
    if (n < max_n && now_us - ring.first_wait_us < wait_us) return;
    if (n > max_n) n = static_cast<uint32_t>(max_n);
    hdr.n = static_cast<uint16_t>(n);
    hdr.dropped = ring.dropped.load(std::memory_order_relaxed);
    const uint32_t t = ring.tail.load(std::memory_order_relaxed);
    const bool sent = trace::g_tracer.emit_stream_packet(stream, sizeof(hdr) + n * sizeof(T), [&](uint8_t* dst) {
        __builtin_memcpy(dst, &hdr, sizeof(hdr));
        dst += sizeof(hdr);
        for (uint32_t i = 0; i < n; ++i) {
            __builtin_memcpy(dst + i * sizeof(T), &ring.items[(t + i) & ring.mask], sizeof(T));
        }
    }, now_us);
    if (sent) {
        ring.tail.store(t + n, std::memory_order_release);
        ring.first_wait_us = ring.size() ? now_us : 0;
    }
}

// Up to 4 packets per call so a busy target keeps up ([SPEC-TRACE-10]).
template <typename T, typename Header>
void drain_ring(events::Ring<T>& ring, uint8_t stream, size_t max_n, uint64_t wait_us,
                Header hdr, uint64_t now_us) noexcept {
    for (int i = 0; i < 4; ++i) {
        const uint32_t before = ring.tail.load(std::memory_order_relaxed);
        drain_once(ring, stream, max_n, wait_us, hdr, now_us);
        if (ring.tail.load(std::memory_order_relaxed) == before || ring.size() < max_n) break;
    }
}

// at_once: also packets that are not full and have not waited yet.
// @impl [SPEC-TRACE-09] [SPEC-TRACE-10] docs/DESIGN_SPECIFICATION.md
void events_service(uint64_t now_us, bool at_once = false) noexcept {
    auto& ev = events::g_events;
    if (ev.samples.items) {
        events::ProfileHeader h{};
        h.sample_hz = ev.sample_hz;
        drain_ring(ev.samples, events::kProfileStream, events::kMaxSamplesPerPacket, at_once ? 0 : events::kProfileFlushUs, h, now_us);
    }
    if (ev.timeline_on) {
        events::TimelineHeader h{};
        h.cycle_hz = stats::g_state.hz;
        h.cycles_now = stats::now_cycles();
        drain_ring(ev.spans, events::kTimelineStream, events::kMaxEventsPerPacket, at_once ? 0 : events::kTimelineFlushUs, h, now_us);
    }
}

} // anonymous namespace

// Weak defaults. The one with a buffer, platform_event_buffers(), is in default_event_buffers.cpp: here its 2 KB stayed in
// every program, also in one whose target has its own.
__attribute__((weak)) void hal::platform_profile_start(uint32_t /*hz*/) noexcept {}
// @impl [SPEC-E906-IPC-05] targets/allwinner_e906/SPECIFICATION.md
__attribute__((weak)) bool hal::platform_trace_listening() noexcept { return true; }
__attribute__((weak)) trace::ITraceTransport* hal::platform_trace_writer(void (*)(const uint8_t*, size_t), uint64_t) noexcept { return nullptr; }
__attribute__((weak)) bool hal::platform_trace_writer_drain(uint32_t) noexcept { return true; }
__attribute__((weak)) void hal::platform_bind_io_rings(MpscTlpRing<>*, MpscTlpRing<>*) noexcept {}
__attribute__((weak)) uint32_t hal::platform_default_imu_drdy_pin() noexcept { return 20U; }
// @impl [SPEC-HAL-10] docs/DESIGN_SPECIFICATION.md
__attribute__((weak)) hal::ISpi* hal::get_spi_port(uint8_t index) noexcept {
    return index == 0 ? &hal::get_spi_driver() : nullptr;
}
__attribute__((weak)) hal::IUart* hal::get_uart_port(uint8_t index) noexcept {
    return index == 0 ? &hal::get_uart_driver() : nullptr;
}
__attribute__((weak)) hal::II2c* hal::get_i2c_port(uint8_t index) noexcept {
    return index == 0 ? &hal::get_i2c_driver() : nullptr;
}

// Weak default: a platform without interrupt counters reports no drivers.
__attribute__((weak)) void hal::platform_runtime_stats(stats::PlatformStats& out) noexcept {
    out.n_drivers = 0;
}

// @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
ABSTRACTX_COLD void status_service_at(uint64_t now_us) noexcept {
    if (!g_initialized) {
        return;
    }
    events_service(now_us);  // [SPEC-TRACE-09] [SPEC-TRACE-10]
    const uint32_t period_ms = g_config.trace.status_period_ms;
    if (period_ms == 0 || now_us < g_status_due_us) {
        return;
    }
    const uint64_t period_us = static_cast<uint64_t>(period_ms) * 1000u;
    // Next deadline on the period grid; after a long stall, skip the missed ones.
    g_status_due_us = (g_status_due_us != 0 && now_us - g_status_due_us < period_us)
                          ? g_status_due_us + period_us : now_us + period_us;
    if (hal::platform_trace_listening()) {  // nobody reads: skip, do not count a discard
        emit_status(now_us);
    }
}

void status_service() noexcept {
    if (!g_initialized) {
        return;
    }
    status_service_at(hal::get_timer_driver().get_time_us());
}

uint64_t status_deadline_us() noexcept {
    return g_config.trace.status_period_ms ? g_status_due_us : UINT64_MAX;
}

// @impl [SPEC-ARCH-06] [SPEC-TRACE-04] docs/DESIGN_SPECIFICATION.md#spec-arch-06
// @impl [SPEC-TGT-03] targets/SPECIFICATION.md (order in which the target is called)
bool init(const Config& config) noexcept {
    g_config = config;

    // 1. Initialize underlying platform clocks, stdio, and hardware peripherals
    hal::platform_init();

    // 2. Configure transparent CTF 1.8 trace sink. A writer thread of an earlier init() may still use the old one.
    (void)hal::platform_trace_writer(nullptr, 0);
    if (g_config.trace.sink_type == TraceSinkType::File) {
        const char* path = g_config.trace.sink_target ? g_config.trace.sink_target : "trace.ctf";
        g_file_sink.open(path);
        g_active_sink = &g_file_sink;
    } else if (g_config.trace.sink_type == TraceSinkType::Udp) {
        const char* target = g_config.trace.sink_target ? g_config.trace.sink_target : "127.0.0.1:9870";
        g_udp_sink.open(target);
        g_active_sink = &g_udp_sink;
    } else {
        g_active_sink = &g_null_sink;
    }
    // Zero-copy transport if the platform has one ([SPEC-TRACE-07]), otherwise
    // the static pool feeding the configured host sink.
    if (g_config.trace.writer_thread) {
        trace::ITraceTransport* writer = hal::platform_trace_writer(
            +[](const uint8_t* data, size_t len) { trace_flush_callback(data, len, nullptr); }, g_config.trace.writer_cores);
        if (writer == nullptr) {  // [SPEC-TRACE-11]: never write in this thread instead
            if (g_active_sink && g_active_sink != &g_null_sink) {
                g_active_sink->close();
                g_active_sink = &g_null_sink;
            }
            g_initialized = false;
            return false;
        }
        trace::g_tracer.set_transport(writer);
    } else if (trace::ITraceTransport* transport = hal::platform_trace_transport()) {
        trace::g_tracer.set_transport(transport);
    } else {
        trace::g_tracer.set_flush_handler(trace_flush_callback, nullptr);
    }

    // 2b. Profiler and timeline rings from the platform ([SPEC-TRACE-09], [SPEC-TRACE-10])
    {
        hal::EventBuffers buf{};
        hal::platform_event_buffers(buf);
        events::attach_timeline(buf.spans, buf.n_spans, g_config.trace.timeline);
        events::attach_profile(buf.samples, buf.n_samples, g_config.trace.profile_hz);
        hal::platform_profile_start(events::g_events.sample_hz);
    }

    // 3. Initialize and arm target ioProcessor
    hal::platform_bind_io_rings(g_config.io_setup.egress_tx_ring, g_config.io_setup.ingress_rx_ring);
    auto& io_proc = hal::get_target_io_processor();
    if (g_config.io_setup.channels.data() != nullptr) {
        io_proc.init(g_config.io_setup);
    } else {
        io_proc.start();
    }

    g_initialized = true;
    return true;
}

// @impl [SPEC-TRACE-11] docs/DESIGN_SPECIFICATION.md
bool trace_finish(uint32_t timeout_ms) noexcept {
    const auto waiting = [] { return events::g_events.samples.size() + events::g_events.spans.size(); };
    const uint64_t now_us = hal::get_timer_driver().get_time_us();
    for (uint32_t before = waiting(); before != 0; before = waiting()) {
        events_service(now_us, true);
        if (waiting() < before) continue;
        if (!hal::platform_trace_writer_drain(timeout_ms)) return false;   // no free slot: make room, try once more
        events_service(now_us, true);
        if (waiting() >= before) return false;
    }
    if (g_config.trace.status_period_ms != 0) {      // the counters up to the end, not up to the last period
        if (!hal::platform_trace_writer_drain(timeout_ms)) return false;
        emit_status(now_us);
    }
    trace::g_tracer.flush(now_us);
    return hal::platform_trace_writer_drain(timeout_ms) && !g_active_sink->failed();
}

// @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
bool spawn(coro::Task<void> task, const char* name) noexcept {
    if (!task.done() && name) {
        stats::name_task(task.handle().address(), name);
    }
    return spawn(std::move(task));
}

// @impl [SPEC-ARCH-06] docs/DESIGN_SPECIFICATION.md#spec-arch-06
bool spawn(coro::Task<void> task) noexcept {
    if (task.done()) {
        return false;
    }

    if (g_tasks.full()) {
        // Drain any completed tasks to make room
        for (auto it = g_tasks.begin(); it != g_tasks.end();) {
            if (it->done()) {
                it = g_tasks.erase(it);
            } else {
                ++it;
            }
        }
    }

    if (g_tasks.full()) {
        return false;
    }
    task.set_completion_hook(&on_spawned_task_done, nullptr);
    g_tasks.push_back(std::move(task));
    // Kick off the coroutine into the cooperative scheduler
    const auto h = g_tasks.back().handle();
    {
        stats::ResumeScope charge(h.address());  // [SPEC-TRACE-08]
        // resume: spawn() starts a never-run task ([SPEC-ARCH-10])
        h.resume();
    }
    if (h.done()) {
        g_pending_work.fetch_or(kWorkTaskDone, std::memory_order_release);
    }
    return true;
}

void notify_work(uint32_t flags) noexcept {
    g_pending_work.fetch_or(flags, std::memory_order_release);
}

// shared: step() only (the one thread that runs AbstractX); read by the same thread
static uint32_t g_ready_run = 0;
static uint32_t g_ready_run_max = 0;

// @impl [SPEC-ARCH-15] docs/DESIGN_SPECIFICATION.md (a host never spins silently)
uint32_t longest_ready_run(bool reset) noexcept {
    const uint32_t m = g_ready_run_max;
    if (reset) g_ready_run_max = g_ready_run;
    return m;
}

// @impl [SPEC-ARCH-06] [SPEC-ARCH-15] docs/DESIGN_SPECIFICATION.md#spec-arch-06
// @impl [SPEC-TGT-04] targets/SPECIFICATION.md (order of one pass)
uint64_t step() noexcept {
    // @impl [SPEC-E906-BENCH-09] apps/e906_bench/SPECIFICATION.md (compile to nothing unless ABX_STEP_PROFILE)
    stats::step_begin();
    // 0. Sleeps the host must poll for ([SPEC-ARCH-15]); a no-op when the timer wakes us itself
    auto& timer = hal::get_timer_driver();
    (void)timer.service_due_us();
    stats::step_mark(stats::StepPhase::Timer);

    // 1. Drain and resume all ready coroutines in the Dispatcher
    if (Dispatcher::has_pending_resumes()) {
        Dispatcher::process();
    }
    stats::step_mark(stats::StepPhase::Dispatch);

    // 2. Step the target I/O processor reactor
    hal::get_target_io_processor().step(0);
    stats::step_mark(stats::StepPhase::Io);

    // 3. Service background network stack
    hal::platform_poll_network();
    stats::step_mark(stats::StepPhase::Network);

    // 4. Snapshot pending work flags (set by task final_suspend or notify_work)
    const uint32_t work = g_pending_work.exchange(0, std::memory_order_acquire);

    // 5. Flush trace buffer and service runtime status using one timer read when needed ([SPEC-TRACE-08])
    stats::count_step();
    const bool trace_pending = trace::g_tracer.has_pending_events() || ((work & kWorkTraceFlush) != 0);
    const bool events_pending = events::has_pending();
    const bool status_check = (g_config.trace.status_period_ms != 0) &&
                              ((stats::g_state.steps & 0x3Fu) == 1u || !Dispatcher::has_pending_resumes());
    if (trace_pending || events_pending || status_check) {
        const uint64_t now_us = hal::get_timer_driver().get_time_us();
        if (trace_pending) {
            trace::g_tracer.flush(now_us);
        }
        status_service_at(now_us);
    }
    stats::step_mark(stats::StepPhase::Flush);

    // 6. Clean up finished tasks from the active pool only when a spawned task completed
    if ((work & kWorkTaskDone) != 0 && !g_tasks.empty()) {
        for (auto it = g_tasks.begin(); it != g_tasks.end();) {
            if (it->done()) {
                it = g_tasks.erase(it);
            } else {
                ++it;
            }
        }
    }

    stats::step_mark(stats::StepPhase::Tasks);

    // 7. When to call again ([SPEC-ARCH-15]); asked again because a coroutine may have just slept
    const uint64_t timer_due = timer.service_due_us();
    stats::step_mark(stats::StepPhase::Deadline);
    if (Dispatcher::has_pending_resumes()) {
        // @impl [SPEC-ARCH-15] docs/DESIGN_SPECIFICATION.md (a host never spins silently)
        if (++g_ready_run > g_ready_run_max) g_ready_run_max = g_ready_run;
        return kNow;
    }
    g_ready_run = 0;
    const uint64_t status_due = status_deadline_us();
    return timer_due < status_due ? timer_due : status_due;
}

void StepAwaiter::await_suspend(std::coroutine_handle<> h) noexcept {
    (void)post(h);  // [SPEC-ARCH-16] coroutine context
}

// @impl [SPEC-ARCH-06] docs/DESIGN_SPECIFICATION.md#spec-arch-06
StepAwaiter step_async() noexcept {
    return {};
}

// @impl [SPEC-ARCH-06] [SPEC-TRACE-04] docs/DESIGN_SPECIFICATION.md#spec-arch-06
coro::Task<void> service_task() noexcept {
    auto& io_proc = hal::get_target_io_processor();
    auto& timer   = hal::get_timer_driver();

    while (true) {
        io_proc.step(0);
        trace::g_tracer.flush(timer.get_time_us());
        co_await step_async();
    }
}


// @impl [SPEC-ARCH-06] docs/DESIGN_SPECIFICATION.md#spec-arch-06
void run(coro::Task<void> main_app_task) {
    if (!g_initialized) {
        init();
    }

    // resume: start the never-run main task ([SPEC-ARCH-10])
    main_app_task.resume();

    while (!main_app_task.done()) {
        step();
        // Sleep only when nothing is runnable; otherwise ready coroutines would
        // wait for an unrelated interrupt. platform_idle_wait() must re-check
        // with interrupts masked to close the check-then-sleep race.
        if (!Dispatcher::has_pending_resumes()) {
            hal::platform_idle_wait();
        }
    }

    // Final cleanup and flush
    step();
    (void)trace_finish(1000);
    (void)hal::platform_trace_writer(nullptr, 0);
    if (g_active_sink) {
        g_active_sink->close();
        g_active_sink = &g_null_sink;
    }
}

} // namespace abstractx
