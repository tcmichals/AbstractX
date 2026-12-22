// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

// @impl [SPEC-E902-HAL-01] targets/allwinner_e902/SPECIFICATION.md
// Register access; a host test provides these functions with a model of the block.
namespace hal::mmio {
#if defined(__riscv)
inline uint32_t rd32(uintptr_t a) noexcept { return *reinterpret_cast<volatile uint32_t*>(a); }
inline void wr32(uintptr_t a, uint32_t v) noexcept { *reinterpret_cast<volatile uint32_t*>(a) = v; }
inline uint8_t rd8(uintptr_t a) noexcept { return *reinterpret_cast<volatile uint8_t*>(a); }
inline void wr8(uintptr_t a, uint8_t v) noexcept { *reinterpret_cast<volatile uint8_t*>(a) = v; }
#else
uint32_t rd32(uintptr_t a) noexcept;
void wr32(uintptr_t a, uint32_t v) noexcept;
uint8_t rd8(uintptr_t a) noexcept;
void wr8(uintptr_t a, uint8_t v) noexcept;
#endif
} // namespace hal::mmio
