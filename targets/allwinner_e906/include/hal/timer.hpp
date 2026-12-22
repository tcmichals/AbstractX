#pragma once

#include <stdint.h>
#include <coroutine>
#include <etl/intrusive_links.h>
#include "hal/soc.hpp"

namespace hal {

class Timer {
public:
    // mtime counts the crystal: 24 MHz on the T527, 26 MHz on the A733
    static constexpr uint64_t TICKS_PER_US   = soc::kTimerMHz;
    static constexpr uint64_t TICKS_PER_MS   = TICKS_PER_US * 1'000ULL;
    static constexpr uint64_t CLOCK_FREQ_HZ  = TICKS_PER_US * 1'000'000ULL;

    static void init() noexcept;

    // Monotonic timestamp functions (64-bit atomic counter read, never wraps in normal lifetimes)
    static uint64_t get_ticks() noexcept;
    static uint64_t get_time_us() noexcept;
    static uint64_t get_time_ns() noexcept;
    static uint32_t get_time_ms() noexcept;

    // Hardware alarm configuration (CLINT / Core Timer comparator)
    static void cancel_alarm() noexcept;
    // @impl [SPEC-E906-IRQ-03] targets/allwinner_e906/SPECIFICATION.md
    // Make sure a timer interrupt fires at target_ticks (for wfi waits); does not resume anything.
    static void arm_wake(uint64_t target_ticks) noexcept;

    // @impl [SPEC-E906-IRQ-06] targets/allwinner_e906/SPECIFICATION.md
    // Profiler sample period (0 = off): handle_irq() records events::sample(trap pc) each period.
    static void set_sample_period(uint64_t ticks) noexcept;

    // Top-half ISR called from riscv_trap_dispatcher on MTIP (mcause 7)
    static void handle_irq() noexcept;
    // An RTOS owns mtimecmp ([SPEC-E906-RTOS-03]): never write it; serve waiters from its tick.
    static void use_external_tick() noexcept;
    static bool uses_external_tick() noexcept;
    // @impl [SPEC-E906-RTOS-03] apps/e906_freertos_app/SPECIFICATION.md
    // Task context (masks interrupts): post due waiters; true if any was posted.
    static bool service_due() noexcept;
    // Earliest pending sleep deadline in ticks, or UINT64_MAX when none.
    static uint64_t next_deadline_ticks() noexcept;

    // ------------------------------------------------------------------------
    // Non-Blocking Coroutine Sleep Awaiters (ZERO POLLING / ZERO HARD LOOPS)
    // @impl [SPEC-E906-IRQ-03] targets/allwinner_e906/SPECIFICATION.md
    // ------------------------------------------------------------------------
    struct SleepAwaiter : public etl::bidirectional_link<0> {
        using Callback = void (*)(void* ctx) noexcept;

        uint64_t                target_ticks{0};
        std::coroutine_handle<> handle{nullptr};
        Callback                callback{nullptr};
        void*                   ctx{nullptr};

        constexpr SleepAwaiter() noexcept = default;
        constexpr explicit SleepAwaiter(uint64_t ticks) noexcept : target_ticks(ticks) {}
        ~SleepAwaiter() noexcept;

        bool await_ready() const noexcept;
        bool await_suspend(std::coroutine_handle<> h) noexcept;
        void await_resume() noexcept {}
    };

    static void schedule_waiter(SleepAwaiter* node) noexcept;
    static void cancel_waiter(SleepAwaiter* node) noexcept;

    static SleepAwaiter sleep_ticks_async(uint64_t ticks) noexcept;
    static SleepAwaiter sleep_us_async(uint32_t us) noexcept;
    static SleepAwaiter sleep_ms_async(uint32_t ms) noexcept;

    // Early-boot or bounded synchronous delays (uses low-power WFI when interrupts enabled)
    static void delay_ticks(uint64_t ticks) noexcept;
    static void delay_us(uint32_t us) noexcept;
    static void delay_ms(uint32_t ms) noexcept;
};

} // namespace hal