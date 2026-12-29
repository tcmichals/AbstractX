/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Allwinner XuanTie E906 Platform Hooks & Driver Factories
 */

#include <cstring>
#include "abstractx/hal/platform.hpp"
#include "abstractx/domain_dispatcher.hpp"
#include "abstractx/interrupt_lock.hpp"
#include "hal/idle_policy.hpp"
#include "hal/timer.hpp"
#include "hal/tick_math.hpp"
#include "hal/msgbox.hpp"
#include "hal/clic.hpp"
#include "hal/soc.hpp"
#include "hal/trace.hpp"
#include "hal/rpmsg_endpoints.hpp"
#include "resource_table.h"
#include "abstractx/abstractx.hpp"
#include "abstractx/trace/runtime_stats.hpp"
#include "abstractx/trace/event_trace.hpp"

extern "C" const struct rpmsg_resource_table global_resource_table;

namespace abstractx::hal {

// Timer HAL Adapter for E906
class E906TimerDriver final : public ITimer {
public:
    E906TimerDriver() = default;

    void delay_us(uint32_t us) override {
        ::hal::Timer::delay_us(us);
    }

    void delay_ms(uint32_t ms) override {
        ::hal::Timer::delay_ms(ms);
    }

    uint64_t get_time_us() const override {
        return ::hal::Timer::get_time_us();
    }

    uint32_t get_time_ms() const override {
        return ::hal::Timer::get_time_ms();
    }

    // @impl [SPEC-ARCH-15] docs/DESIGN_SPECIFICATION.md (step() expires sleeps)
    // @impl [SPEC-E906-IRQ-03] targets/allwinner_e906/SPECIFICATION.md (bare metal too: the alarm only wakes)
    uint64_t service_due_us() noexcept override {
        (void)::hal::Timer::service_due();
        const uint64_t t = ::hal::Timer::next_deadline_ticks();
        if (t == UINT64_MAX) return kNever;
        return ::hal::ticks::divide<static_cast<uint32_t>(::hal::Timer::TICKS_PER_US)>(t + ::hal::Timer::TICKS_PER_US - 1u).q;  // round up
    }

protected:
    // @impl [SPEC-HAL-05] docs/DESIGN_SPECIFICATION.md (one alarm: the earliest sleep deadline)
    // The driver's one hal::Timer node sits at the earliest deadline; its callback runs from the
    // line-7 interrupt on bare metal, or from hal::Timer::service_due() in the AbstractX task under
    // an RTOS ([SPEC-E906-RTOS-03]).
    Alarm arm_alarm(uint64_t deadline_us) noexcept override {
        alarm_.target_ticks = deadline_us * ::hal::Timer::TICKS_PER_US;
        alarm_.handle = nullptr;
        alarm_.callback = &E906TimerDriver::on_alarm;
        alarm_.ctx = this;
        ::hal::Timer::schedule_waiter(&alarm_);  // re-inserts if already linked
        return Alarm::Armed;
    }

    void disarm_alarm() noexcept override { ::hal::Timer::cancel_waiter(&alarm_); }

private:
    static void on_alarm(void* ctx) noexcept {
        auto* self = static_cast<E906TimerDriver*>(ctx);
        (void)self->expire_sleeps(self->get_time_us(), false);  // from service_due(): step() context
    }

    ::hal::Timer::SleepAwaiter alarm_{};
};

static E906TimerDriver g_e906_timer;

ITimer& get_timer_driver() noexcept {
    return g_e906_timer;
}

// RPMsg to Linux ([SPEC-E906-IPC-04]); ring state lives in rpmsg.cpp.
::hal::Rpmsg g_rpmsg;
::hal::RpmsgTraceTransport g_trace_transport{g_rpmsg};
::hal::RpmsgTlpChannel g_tlp_channel{g_rpmsg};

void platform_init() noexcept {
#if defined(__riscv)
    uint32_t mtvec = 0;
    __asm__ volatile("csrr %0, mtvec" : "=r"(mtvec));
    g_e906_diag[3] = mtvec;
#endif
    ::hal::soc::init();
    ::hal::Trace::printf("AbstractX on XuanTie %s\n", ::hal::soc::kCoreName);
    ::hal::Timer::init();
    // Runtime status clock: mcycle at 200 MHz ([SPEC-E906-IRQ-05], [SPEC-TRACE-08])
    stats::set_cycle_clock(+[]() noexcept -> uint64_t {
        uint32_t hi0 = 0, hi1 = 0, lo = 0;
#if defined(__riscv)
        do {
            __asm__ volatile("csrr %0, mcycleh" : "=r"(hi0));
            __asm__ volatile("csrr %0, mcycle" : "=r"(lo));
            __asm__ volatile("csrr %0, mcycleh" : "=r"(hi1));
        } while (hi0 != hi1);
#endif
        return (static_cast<uint64_t>(hi0) << 32) | lo;
    }, 200'000'000u);
    ::hal::irq::describe(::hal::clic::kLineTimer, "timer");
    ::hal::irq::describe(::hal::clic::kLineMsgbox, "msgbox");
    g_rpmsg.init(&global_resource_table);
    g_trace_transport.attach();
    g_tlp_channel.attach();
}

void platform_launch_processing_domain(void (*entry)()) noexcept {
    if (entry) {
        entry();
    }
}

// @impl [SPEC-ARCH-06] docs/DESIGN_SPECIFICATION.md#spec-arch-06
// @impl [SPEC-E906-IRQ-01] targets/allwinner_e906/SPECIFICATION.md
// Sleep with MIE set, so nothing depends on wfi waking while interrupts are
// masked (not verified on the E906). Race-free: check with MIE clear, then enable
// and wfi; an interrupt that arrives in between is taken on the wfi itself and the
// trap entry (startup.S) returns past it. noinline: the label must be unique.
// @impl [SPEC-TGT-05] targets/SPECIFICATION.md
__attribute__((noinline)) void platform_idle_wait() noexcept {
    const interrupt_flags_t flags = disable_interrupts_save_flags();
    // @impl [SPEC-E906-IRQ-04] targets/allwinner_e906/SPECIFICATION.md (kicks on + ring re-check before wfi)
    if (!Dispatcher::has_pending_resumes() && !::hal::rpmsg_doorbell_pending() &&
        !::hal::rpmsg_pending_before_sleep()) {
        g_e906_diag[0] = g_e906_diag[0] + 1u;
        g_e906_diag[4] = *reinterpret_cast<volatile uint32_t*>(::hal::clic::kIntBase + 4U * ::hal::clic::kLineMsgbox);
        g_e906_diag[5] = *reinterpret_cast<volatile uint32_t*>(::hal::clic::kIntBase + 4U * ::hal::clic::kLineTimer);
        uint32_t mie = 0, mstatus = 0;
        __asm__ volatile("csrr %0, mie" : "=r"(mie));
        __asm__ volatile("csrr %0, mstatus" : "=r"(mstatus));
        g_e906_diag[6] = mie;
        g_e906_diag[7] = mstatus;
        // Wake for the next status report even if nothing else happens ([SPEC-E906-IRQ-05]),
        // sooner while a kick is owed: nothing else would retry it ([SPEC-E906-IPC-02]).
        // @impl [SPEC-E906-IPC-02] targets/allwinner_e906/SPECIFICATION.md
        const uint64_t due_us = ::hal::idle::wake_deadline_us(::hal::Timer::get_time_us(),
                                                              status_deadline_us(), g_rpmsg.kick_owed());
        if (due_us != UINT64_MAX) {
            ::hal::Timer::arm_wake(due_us * ::hal::Timer::TICKS_PER_US);
        }
        stats::idle_begin();  // idle = this window minus the ISR cycles taken in it
        // @impl [SPEC-E906-IRQ-06] targets/allwinner_e906/SPECIFICATION.md (still asleep)
        g_idle_sleeping = 1u;  // interrupts masked; any real interrupt's trap return clears it
        __asm__ volatile(
            "csrs mstatus, %0\n"
            ".global e906_idle_wfi\n"
            "e906_idle_wfi:\n"
            "wfi\n"
            :: "r"(1U << 3) : "memory");
        g_idle_sleeping = 0u;
        stats::idle_end();
    }
    restore_interrupts_flags(flags);
}

// @impl [SPEC-E906-IRQ-04] targets/allwinner_e906/SPECIFICATION.md
void platform_poll_network() noexcept {
    // No network stack on the coprocessor: announcements, host messages only
    // after a message box interrupt, then any partial TLP batch so TLPs never
    // wait for a full message.
    g_tlp_channel.service();
    g_trace_transport.service();
    if (::hal::rpmsg_take_doorbell()) {
        (void)g_rpmsg.poll();  // irq-gated: only after a message box interrupt
    }
    ::hal::rpmsg_arm_doorbell();
    g_tlp_channel.flush();
    g_rpmsg.flush_kick();  // a kick the full FIFO refused is retried, never spun on ([SPEC-E906-IPC-02])
    ::hal::soc::service(); // driver deadlines of this chip's ports
}

// shared: telemetry producers increment, platform_poll_network reads; volatile counter
volatile uint32_t g_telemetry_dropped{0};

// @impl [SPEC-E906-IPC-04] [SPEC-TRACE-07] targets/allwinner_e906/SPECIFICATION.md
// Profiler and timeline rings in SRAM Space 1 (.sram_c, NOLOAD: no zeroing needed, the rings
// track their own fill) ([SPEC-E906-IRQ-06], [SPEC-E906-MEM-01]).
// @impl [SPEC-E906-IRQ-06] targets/allwinner_e906/SPECIFICATION.md
namespace {
__attribute__((section(".sram_c"))) events::ProfileSample s_profile_ring[256];
__attribute__((section(".sram_c"))) events::TimelineEvent s_timeline_ring[512];
}

void platform_event_buffers(EventBuffers& out) noexcept {
    out = EventBuffers{s_profile_ring, 256, s_timeline_ring, 512};
}

// @impl [SPEC-E906-IPC-05] targets/allwinner_e906/SPECIFICATION.md
bool platform_trace_listening() noexcept {
    return g_trace_transport.listening();
}

void platform_bind_io_rings(MpscTlpRing<>* egress_tx_ring, MpscTlpRing<>* ingress_rx_ring) noexcept {
    (void)ingress_rx_ring;
    if (egress_tx_ring) {
        g_tlp_channel.set_ingress_ring(egress_tx_ring);
    }
}

void platform_profile_start(uint32_t hz) noexcept {
    static_assert(::hal::Timer::CLOCK_FREQ_HZ <= 0xFFFFFFFFu);   // a 32-bit divide: the 64-bit one costs 1.2 KB on cores without it
    ::hal::Timer::set_sample_period(hz ? static_cast<uint32_t>(::hal::Timer::CLOCK_FREQ_HZ) / hz : 0u);
}

trace::ITraceTransport* platform_trace_transport() noexcept {
    return &g_trace_transport;
}

// Callers hand over already-built 64-byte TLPs (e.g. gps_imu_app): each goes
// into a slot of the TLP endpoint's current batch (one 64-byte copy). Lengths
// that are not a whole number of TLPs are dropped and counted.
// @impl [SPEC-E906-IPC-04] targets/allwinner_e906/SPECIFICATION.md
void platform_send_telemetry(const uint8_t* data, size_t len) noexcept {
    constexpr size_t kTlp = ::hal::RpmsgTlpChannel::kTlpBytes;
    if (!data || len == 0 || len % kTlp != 0) {
        g_telemetry_dropped = g_telemetry_dropped + 1u;
        return;
    }
    for (size_t off = 0; off < len; off += kTlp) {
        asp_tlp64_unaligned_t* slot = g_tlp_channel.emplace();
        if (!slot) {
            g_telemetry_dropped = g_telemetry_dropped + 1u;
            return;
        }
        std::memcpy(slot, data + off, kTlp);   // either side may be unaligned
    }
}

} // namespace abstractx::hal
