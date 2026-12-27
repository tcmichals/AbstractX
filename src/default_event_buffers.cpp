/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// @impl [SPEC-TRACE-09] [SPEC-TRACE-10] docs/DESIGN_SPECIFICATION.md
// Weak default ([SPEC-TRACE-10]): a small timeline ring, no profiler sampler. In a file of its own, so that a target with its
// own buffers does not also carry these 2 KB (measured on the E902, 2026-12-27).
#include "abstractx/abstractx.hpp"
#include "abstractx/trace/event_trace.hpp"

namespace abstractx {
__attribute__((weak)) void hal::platform_event_buffers(hal::EventBuffers& out) noexcept {
    static events::TimelineEvent spans[128];
    out = hal::EventBuffers{nullptr, 0, spans, 128};
}
} // namespace abstractx
