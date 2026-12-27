/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef TARGETS_PICO2W_HAL_FRAME_RING_HPP
#define TARGETS_PICO2W_HAL_FRAME_RING_HPP

#include "abstractx/trace/frame_ring.hpp"

namespace abstractx::hal::pico {

// @impl [SPEC-PICO-CORE-01] targets/pico2w_rp2350/SPECIFICATION.md
template <size_t SlotBytes, size_t Slots>
using FrameRing = trace::FrameRing<SlotBytes, Slots>;

} // namespace abstractx::hal::pico

#endif // TARGETS_PICO2W_HAL_FRAME_RING_HPP
