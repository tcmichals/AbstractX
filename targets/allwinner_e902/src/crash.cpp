// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-E902-ARCH-01] targets/allwinner_e902/SPECIFICATION.md
#include "hal/crash.hpp"
#include "hal/trace.hpp"

void hal::CrashHandler::handle(const CrashFrame& f) noexcept {
    Trace::printf("\nE902 TRAP mcause=0x%08x mepc=0x%08x mtval=0x%08x mstatus=0x%08x\n", f.mcause, f.mepc, f.mtval, f.mstatus);
    Trace::printf("ra=0x%08x sp=0x%08x gp=0x%08x tp=0x%08x\n", f.ra, f.sp, f.gp, f.tp);
    Trace::printf("t0=0x%08x t1=0x%08x t2=0x%08x s0=0x%08x s1=0x%08x\n", f.t0, f.t1, f.t2, f.s0, f.s1);
    Trace::printf("a0=0x%08x a1=0x%08x a2=0x%08x a3=0x%08x a4=0x%08x a5=0x%08x\n", f.a[0], f.a[1], f.a[2], f.a[3], f.a[4], f.a[5]);
}
