// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>

// @impl [SPEC-E902-ARCH-01] targets/allwinner_e902/SPECIFICATION.md
namespace hal {
struct CrashFrame {   // trap frame of bsp/startup.S
    uint32_t ra, sp, gp, tp, t0, t1, t2, s0, s1, a[6];
    uint32_t mepc, mcause, mtval, mstatus, pad;
};
static_assert(sizeof(CrashFrame) == 80, "startup.S FRAME");
static_assert(__builtin_offsetof(CrashFrame, mepc) == 60, "startup.S mepc offset");

struct CrashHandler {
    static void handle(const CrashFrame& f) noexcept;
};
} // namespace hal
