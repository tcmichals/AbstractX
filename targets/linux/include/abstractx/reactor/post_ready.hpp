// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-REACTOR-05] targets/linux/SPECIFICATION.md#spec-reactor-05

#ifndef ABSTRACTX_REACTOR_POST_READY_HPP
#define ABSTRACTX_REACTOR_POST_READY_HPP

#include <array>
#include <coroutine>

#include "abstractx/wake.hpp"
#include "asp_coro.hpp"
#include "epoll_reactor.hpp"

namespace abstractx::reactor {

// Posts every coroutine whose fd is ready; does not wait. The reactor must hold awaiters only (their
// coroutine is the event's pointer). A host calls it when the reactor's own fd is readable.
inline void post_ready(void* reactor) noexcept {
    std::array<epoll_event, 16> events{};
    const int n = static_cast<EpollReactor*>(reactor)->wait(events, 0);
    for (int i = 0; i < n; ++i) {
        void* const frame = events[static_cast<size_t>(i)].data.ptr;
        if (frame != nullptr) (void)abstractx::post(std::coroutine_handle<>::from_address(frame));
    }
}

} // namespace abstractx::reactor

#endif // ABSTRACTX_REACTOR_POST_READY_HPP
