// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The real gpio_irq.cpp, with plain memory at the A733's R_PIO address.
// @verifies [SPEC-E902-IRQ-02] targets/allwinner_e902/SPECIFICATION.md
#undef NDEBUG

#include "hal/clic.hpp"
#include "hal/gpio_irq.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <sys/mman.h>

namespace {
constexpr uintptr_t kRpio = 0x07025000U;
constexpr uint32_t kPm3 = hal::gpio_irq::pin('M', 3), kPm4 = hal::gpio_irq::pin('M', 4);
volatile uint32_t& reg(uint32_t off) { return *reinterpret_cast<volatile uint32_t*>(kRpio + off); }

uint32_t g_line = 0;
hal::irq::Handler g_handler = nullptr;
void* g_ctx = nullptr;
int g_calls = 0;
} // namespace

bool hal::irq::attach(uint32_t line, Handler fn, void* ctx) noexcept {
    g_line = line;
    g_handler = fn;
    g_ctx = ctx;
    return true;
}
void hal::irq::describe(uint32_t, const char*, const volatile uint32_t*) noexcept {}

int main() {
    void* p = mmap(reinterpret_cast<void*>(kRpio), 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    assert(p == reinterpret_cast<void*>(kRpio));
    reg(0x30) = 0x001F1111U;      // PM mux, PM3 is a plain input
    reg(0x220) = 0x00002222U;     // the other pins' edge setting stays
    reg(0x238) = 0xFFFFFF70U;     // 32 kHz, slowest prescale; the reserved bits stay
    reg(0x230) = 1U << 4;         // left on by the program before: nobody would clear its edges

    assert(hal::gpio_irq::arm(kPm3, true, [](void*, uint32_t gpio, uint32_t) { g_calls += gpio == kPm3; }, nullptr));
    assert(reg(0x30) == 0x001FE111U);            // PM3 = interrupt function, nothing else changed
    assert(reg(0x220) == 0x00000222U);           // rising edge
    assert((reg(0x238) & 0x71U) == 0x01U);       // 24 MHz, no prescale: an 8 us pulse is seen
    assert((reg(0x238) & ~0x71U) == 0xFFFFFF00U);
    assert(reg(0x230) == (1U << 3) && g_line == 28);   // PM4 is off

    reg(0x234) = 0;                              // the line is shared: not our edge
    g_handler(g_ctx);
    assert(g_calls == 0);
    reg(0x234) = 1U << 3;
    g_handler(g_ctx);
    assert(g_calls == 1 && hal::gpio_irq::edges(kPm3) == 1);

    reg(0x230) = 0;                              // Linux masked it
    assert(hal::gpio_irq::rearm_if_masked(kPm3) && reg(0x230) == (1U << 3));
    assert(hal::gpio_irq::arm(kPm4, true, nullptr, nullptr));
    assert(reg(0x230) == ((1U << 3) | (1U << 4)));      // a second pin leaves the first on
    hal::gpio_irq::disarm(kPm4);
    hal::gpio_irq::disarm(kPm3);
    assert(reg(0x230) == 0);
    assert(!hal::gpio_irq::arm(hal::gpio_irq::pin('B', 1), true, nullptr, nullptr));
    std::puts("test_e902_gpio_irq: OK");
}
