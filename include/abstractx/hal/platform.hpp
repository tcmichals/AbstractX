/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX HAL: Unified Platform Lifecycle & Driver Factory Interface
 * ---------------------------------------------------------------------
 * Encapsulates all silicon-specific and board-specific operations:
 * - Boot & Clocks Initialization (stdio, peripheral clocks, power)
 * - Inter-Domain Launch (Core 1 on dual-core AMP, RT threads on Linux)
 * - Idle Power Management (WFE on ARM, WFI on RISC-V, yield on POSIX)
 * - Background Polling (Wi-Fi / Network servicing)
 * - Universal HAL Driver Factories (SPI, I2C, UART, Timer, GPIO, ioProcessor)
 *
 * Guarantees that applications in apps/ contain ZERO #ifdef silicon checks.
 */

#pragma once

#include "abstractx/hal/spi.hpp"
#include "abstractx/hal/i2c.hpp"
#include "abstractx/hal/uart.hpp"
#include "abstractx/hal/timer.hpp"
#include "abstractx/hal/gpio.hpp"
#include "abstractx/hal/io_processor.hpp"

namespace abstractx::trace {
class ITraceTransport;
}
// @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
namespace abstractx::stats {
struct PlatformStats;
}
// @impl [SPEC-TRACE-09] [SPEC-TRACE-10] docs/DESIGN_SPECIFICATION.md
namespace abstractx::events {
struct ProfileSample;
struct TimelineEvent;
}

namespace abstractx::hal {

// @impl [SPEC-TGT-02] targets/SPECIFICATION.md (required and optional functions)
// Initialize silicon clocks, standard I/O console, and board power domains
void platform_init() noexcept;

// Launch the secondary / worker processing domain (Core 1 on dual-core AMP, worker thread on Linux)
void platform_launch_processing_domain(void (*entry)()) noexcept;

// Backward-compatible alias
inline void platform_launch_flight_domain(void (*entry)()) noexcept {
    platform_launch_processing_domain(entry);
}

// Power-saving sleep while waiting for events (__wfe, __wfi, or yield)
void platform_idle_wait() noexcept;

// Background networking / wireless stack servicing hook
void platform_poll_network() noexcept;

// Send barectf or TLP telemetry packet over the platform's egress transport (UDP / Shared Memory)
void platform_send_telemetry(const uint8_t* data, size_t len) noexcept;

// Zero-copy trace transport for this platform ([SPEC-TRACE-07]): the tracer
// writes CTF packets straight into its buffers. nullptr = use the static pool
// and platform_send_telemetry() (host targets, where the kernel copies anyway).
trace::ITraceTransport* platform_trace_transport() noexcept;

// A transport that keeps packets in a static ring and calls write(data, len) for each on a second thread.
// nullptr: this target has no threads (weak default). Called again, it finishes the old one first.
// @impl [SPEC-TRACE-11] docs/DESIGN_SPECIFICATION.md
trace::ITraceTransport* platform_trace_writer(void (*write)(const uint8_t* data, size_t len), uint64_t cores) noexcept;
// Waits until that ring is empty; true if it is (or was never used).
bool platform_trace_writer_drain(uint32_t timeout_ms) noexcept;

// Driver / interrupt counters for the runtime status report.
// @impl [SPEC-TRACE-08] docs/DESIGN_SPECIFICATION.md
// The core's weak default reports none.
void platform_runtime_stats(stats::PlatformStats& out) noexcept;

// Ring storage for profiler samples and timeline spans, and the sample timer.
// @impl [SPEC-TRACE-09] [SPEC-TRACE-10] docs/DESIGN_SPECIFICATION.md
// Weak defaults: a 128-span timeline ring in .bss, no profiler.
struct EventBuffers {
    events::ProfileSample* samples{nullptr};
    uint32_t               n_samples{0};   // power of two
    events::TimelineEvent* spans{nullptr};
    uint32_t               n_spans{0};     // power of two
};
void platform_event_buffers(EventBuffers& out) noexcept;
// Start interrupting at hz and calling events::sample(pc); 0 stops. Weak default: no sampler.
void platform_profile_start(uint32_t hz) noexcept;
// True while a host reads the trace transport ([SPEC-E906-IPC-05]); weak default: always.
bool platform_trace_listening() noexcept;

// Bind application egress/ingress TLP rings to the platform's host IPC channel (e.g. RPMsg abstractx-tlp).
void platform_bind_io_rings(MpscTlpRing<>* egress_tx_ring, MpscTlpRing<>* ingress_rx_ring) noexcept;

// Target's default IMU DRDY GPIO pin number (e.g. PI8 = 264 on E906, GP20 = 20 on Pico/Linux).
uint32_t platform_default_imu_drdy_pin() noexcept;

// Universal HAL Driver Accessors
// @impl [SPEC-HAL-10] docs/DESIGN_SPECIFICATION.md
ISpi&         get_spi_driver() noexcept;
ISpi*         get_spi_port(uint8_t bus) noexcept;
inline ISpi&  get_spi_driver(uint8_t bus) noexcept {
    ISpi* p = get_spi_port(bus);
    return p ? *p : get_spi_driver();
}
II2c&         get_i2c_driver() noexcept;
II2c*         get_i2c_port(uint8_t bus) noexcept;
inline II2c&  get_i2c_driver(uint8_t bus) noexcept {
    II2c* p = get_i2c_port(bus);
    return p ? *p : get_i2c_driver();
}
IUart&        get_uart_driver() noexcept;
// Port `index`, or null when the target has none; port 0 = get_uart_driver(). Weak default: port 0 only.
IUart*        get_uart_port(uint8_t index) noexcept;
inline IUart& get_uart_driver(uint8_t index) noexcept {
    IUart* p = get_uart_port(index);
    return p ? *p : get_uart_driver();
}
ITimer&       get_timer_driver() noexcept;
IGpio&        get_gpio_driver() noexcept;
IIoProcessor& get_target_io_processor() noexcept;

} // namespace abstractx::hal
