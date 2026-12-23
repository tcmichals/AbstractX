// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-IMULAT-01] apps/imu_latency_app/SPECIFICATION.md
// Allwinner A733 registers a Linux program maps through /dev/mem.
#pragma once
#include <cstdint>
namespace abstractx::target::a733 {
constexpr long     kRPioPage = 0x07025000;   // r_pio, ports PL and PM
constexpr uint32_t kPmIntDeb = 0x238;        // PM_INT_DEB: bit 0 = 24 MHz sampling
constexpr long     kSampleRing = 0x73000;    // SRAM A2, 4 KB ([SPEC-IMULAT-02])
} // namespace abstractx::target::a733
