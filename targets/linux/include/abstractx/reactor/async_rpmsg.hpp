// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-REACTOR-03] targets/linux/SPECIFICATION.md#spec-reactor-03

#ifndef ABSTRACTX_REACTOR_ASYNC_RPMSG_HPP
#define ABSTRACTX_REACTOR_ASYNC_RPMSG_HPP

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <type_traits>
#include <span>
#include <coroutine>
#include "asp_coro.hpp"
#include "epoll_reactor.hpp"
#include <linux/rpmsg.h>
#include <sys/ioctl.h>
#include <array>
#include <cstdio>
#include <cstring>

namespace abstractx::reactor {

/**
 * @brief Zero-Copy Asynchronous Linux RPMsg-Lite Character Endpoint
 * 
 * Interacts with Linux virtio_rpmsg_bus character devices (/dev/rpmsgX)
 * providing non-blocking C++20 coroutine awaitables for inter-core communication
 * (e.g. Linux ARM <-> XuanTie E906 RISC-V / Cortex-M33).
 */
class AsyncRpmsgEndpoint {
public:
    explicit AsyncRpmsgEndpoint(EpollReactor& reactor) noexcept
        : reactor_(&reactor), fd_(-1) {}

    ~AsyncRpmsgEndpoint() noexcept {
        close();
    }

    AsyncRpmsgEndpoint(const AsyncRpmsgEndpoint&) = delete;
    AsyncRpmsgEndpoint& operator=(const AsyncRpmsgEndpoint&) = delete;

    // Moving carries the reactor the fd is registered with. Do not move or close
    // while an awaiter is suspended: its coroutine would never be resumed.
    AsyncRpmsgEndpoint(AsyncRpmsgEndpoint&& other) noexcept
        : created_(other.created_), reactor_(other.reactor_), fd_(other.fd_) {
        other.fd_ = -1;
        other.created_ = false;
    }

    AsyncRpmsgEndpoint& operator=(AsyncRpmsgEndpoint&& other) noexcept {
        if (this != &other) {
            close();
            reactor_ = other.reactor_;
            fd_ = other.fd_;
            created_ = other.created_;
            other.fd_ = -1;
            other.created_ = false;
        }
        return *this;
    }

    bool open(const char* dev_path = "/dev/rpmsg0") noexcept {
        if (fd_ >= 0) return true;
        fd_ = ::open(dev_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        return fd_ >= 0;
    }

    // Connect to the channel the co-processor announces under this name and address. Linux makes no
    // /dev/rpmsgN for it by itself: the control device does, on request, and the kernel picks N.
    // The device node goes away when the endpoint is closed ([SPEC-REACTOR-03]).
    bool open_channel(const char* name, uint32_t remote_addr, const char* ctrl_path = "/dev/rpmsg_ctrl0") noexcept {
        if (fd_ >= 0) return true;
        std::array<bool, kMaxNodes> before{};
        for (size_t i = 0; i < kMaxNodes; ++i) before[i] = node_exists(i);
        const int ctrl = ::open(ctrl_path, O_RDWR | O_CLOEXEC);
        if (ctrl < 0) return false;
        rpmsg_endpoint_info info{};
        std::strncpy(info.name, name, sizeof(info.name) - 1);
        info.src = 0xFFFFFFFFU;   // any
        info.dst = remote_addr;
        const bool made = ::ioctl(ctrl, RPMSG_CREATE_EPT_IOCTL, &info) == 0;
        ::close(ctrl);
        if (!made) return false;
        for (size_t i = 0; i < kMaxNodes; ++i) {
            if (before[i] || !node_exists(i)) continue;
            std::array<char, 24> path = node_path(i);
            if (!open(path.data())) return false;
            created_ = true;
            return true;
        }
        return false;
    }

    void close() noexcept {
        if (fd_ >= 0) {
            reactor_->remove_fd(fd_);
            // The kernel deletes the device itself when the co-processor goes. Deleting it a second time is
            // a NULL access inside the kernel (rpmsg_char, Linux 7.1), so ask only while it is still there.
            if (created_ && !channel_gone()) (void)::ioctl(fd_, RPMSG_DESTROY_EPT_IOCTL);
            created_ = false;
            ::close(fd_);
            fd_ = -1;
        }
    }

    // rpmsg_char reports an error condition once its endpoint was removed
    [[nodiscard]] bool channel_gone() const noexcept {
        pollfd p{fd_, 0, 0};
        return ::poll(&p, 1, 0) != 0;
    }

    [[nodiscard]] int fd() const noexcept { return fd_; }
    [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }

    // One registration per fd (EPOLLONESHOT carries one handle): a second
    // concurrent awaiter would overwrite the first, so it fails with EBUSY.
    // errno is saved in the awaiter: by resume time other code has run.
    // @impl [SPEC-REACTOR-03] targets/linux/SPECIFICATION.md#spec-reactor-03
    template <bool kWrite>
    struct IoAwaiter {
        AsyncRpmsgEndpoint& endpoint;
        std::span<std::conditional_t<kWrite, const uint8_t, uint8_t>> buffer;
        ssize_t result{0};
        int err{0};
        bool registered{false};

        ~IoAwaiter() noexcept {   // destroyed while it waits: the reactor must not post its coroutine
            if (!registered) return;
            endpoint.waiting_ = false;
            (void)endpoint.reactor_->modify_fd(endpoint.fd_, 0);
        }

        void attempt() noexcept {
            if constexpr (kWrite) {
                result = ::write(endpoint.fd_, buffer.data(), buffer.size());
            } else {
                result = ::read(endpoint.fd_, buffer.data(), buffer.size());
            }
            err = result < 0 ? errno : 0;
        }
        [[nodiscard]] bool would_block() const noexcept {
            return result < 0 && (err == EAGAIN || err == EWOULDBLOCK);
        }

        bool await_ready() noexcept {
            attempt();
            return !would_block();
        }

        bool await_suspend(std::coroutine_handle<> handle) noexcept {
            if (endpoint.waiting_) {
                result = -1;
                err = EBUSY;
                return false;
            }
            const uint32_t events = (kWrite ? EPOLLOUT : EPOLLIN) | EPOLLONESHOT;
            if (!endpoint.reactor_->modify_fd(endpoint.fd_, events, handle.address()) &&
                !endpoint.reactor_->add_fd(endpoint.fd_, events, handle.address())) {
                result = -1;
                err = errno;
                return false;
            }
            endpoint.waiting_ = registered = true;
            return true;
        }

        // Returns bytes moved, or -1 with the saved errno restored (EAGAIN after a
        // spurious wakeup: the caller awaits again).
        ssize_t await_resume() noexcept {
            if (registered) {
                endpoint.waiting_ = registered = false;
                if (would_block()) {
                    attempt();
                }
            }
            if (result < 0) {
                errno = err;
            }
            return result;
        }
    };
    using RecvAwaiter = IoAwaiter<false>;
    using SendAwaiter = IoAwaiter<true>;

    RecvAwaiter recv_async(std::span<uint8_t> buf) noexcept {
        return RecvAwaiter{*this, buf};
    }

    SendAwaiter send_async(std::span<const uint8_t> buf) noexcept {
        return SendAwaiter{*this, buf};
    }

private:
    static constexpr size_t kMaxNodes = 16;
    static std::array<char, 24> node_path(size_t i) noexcept {
        std::array<char, 24> path{};
        (void)std::snprintf(path.data(), path.size(), "/dev/rpmsg%u", static_cast<unsigned>(i));
        return path;
    }
    static bool node_exists(size_t i) noexcept { return ::access(node_path(i).data(), F_OK) == 0; }

    bool created_{false};   // we made the endpoint, so we remove it
    EpollReactor* reactor_;
    int fd_{-1};
    bool waiting_{false};
};

} // namespace abstractx::reactor

#endif // ABSTRACTX_REACTOR_ASYNC_RPMSG_HPP
