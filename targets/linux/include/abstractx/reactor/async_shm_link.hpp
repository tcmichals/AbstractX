// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-SHM-01] targets/linux/SPECIFICATION.md#spec-shm-01

#ifndef ABSTRACTX_REACTOR_ASYNC_SHM_LINK_HPP
#define ABSTRACTX_REACTOR_ASYNC_SHM_LINK_HPP

#include <array>
#include <coroutine>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <unistd.h>

#include "abstractx/shm_tlp_ring.hpp"
#include "epoll_reactor.hpp"

namespace abstractx::reactor {

// TLPs from a co-processor through shared memory. The kernel only wakes the reader (a UIO device whose
// event is the co-processor's mailbox word); it never touches the data. One task reads:
//     for (;;) { while (link.pop(tlp)) use(tlp);  if (!co_await link.wait()) break; }
class AsyncShmLink {
public:
    explicit AsyncShmLink(EpollReactor& reactor) noexcept : reactor_(reactor) {}
    ~AsyncShmLink() noexcept { close(); }
    AsyncShmLink(const AsyncShmLink&) = delete;
    AsyncShmLink& operator=(const AsyncShmLink&) = delete;

    // The UIO device with this name in /sys/class/uio. False with errno EBUSY: another program has it.
    bool open(const char* name = "mbox-shmem") noexcept {
        if (fd_ >= 0) return true;
        for (int i = 0; i < kMaxDevices; ++i) {
            std::array<char, 40> path{};
            (void)std::snprintf(path.data(), path.size(), "/sys/class/uio/uio%d/name", i);
            const int f = ::open(path.data(), O_RDONLY | O_CLOEXEC);
            if (f < 0) continue;
            std::array<char, 64> found{};
            const ssize_t n = ::read(f, found.data(), found.size() - 1);
            ::close(f);
            if (n <= 0) continue;
            found[std::strcspn(found.data(), "\n")] = '\0';
            if (std::strcmp(found.data(), name) != 0) continue;
            (void)std::snprintf(path.data(), path.size(), "/dev/uio%d", i);
            const int fd = ::open(path.data(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) return false;
            // One program at a time: two would both send ([SPEC-SHM-01]). The lock goes with the process.
            if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
                ::close(fd);
                errno = EBUSY;
                return false;
            }
            void* const map = ::mmap(nullptr, kMapBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (map == MAP_FAILED) {
                ::close(fd);
                return false;
            }
            mapped_ = true;
            attach(fd, *static_cast<shm::Window*>(map));
            return true;
        }
        return false;
    }

    // Takes the event descriptor; `window` stays the caller's. Packets from before now are not delivered.
    void attach(int fd, shm::Window& window) noexcept {
        fd_ = fd;
        window_ = &window;
        reader_ = shm::Reader<64>{window.to_host};
        tx_generation_ = 0u;
        if (running()) {
            generation_ = shm::detail::load(window.generation);
            head_ = shm::detail::load(window.to_host.head);
            reader_.start_at(head_);
        }
    }

    void close() noexcept {
        if (fd_ < 0) return;
        (void)reactor_.remove_fd(fd_);
        ::close(fd_);
        fd_ = -1;
        if (mapped_) (void)::munmap(window_, kMapBytes);
        mapped_ = false;
        window_ = nullptr;
    }

    // The next packet; false when there is none. A restarted co-processor is followed from its first packet.
    [[nodiscard]] bool pop(Tlp64& tlp) noexcept {
        if (!running()) return false;
        const uint32_t generation = shm::detail::load(window_->generation);
        const uint32_t head = shm::detail::load(window_->to_host.head);
        // `head` against its own last value, not against the packets taken: the co-processor writes a packet's
        // number before `head`, so a packet taken in between is newer than `head`.
        if (generation != generation_ || before(head, head_)) {
            if (generation_ != 0u) ++restarts_;
            generation_ = generation;
            reader_.start_at(0u);
        }
        head_ = head;
        return reader_.get(tlp);
    }

    // To the co-processor; never waits. False: it is not running. A slow reader there loses the oldest packets.
    // One program at a time may send. After a restart of either side the numbers go on where the ring stands.
    bool send(const Tlp64& tlp) noexcept {
        if (!running()) return false;
        shm::Writer<32> writer{window_->to_remote};
        const uint32_t generation = shm::detail::load(window_->generation);
        if (generation != tx_generation_) {
            tx_generation_ = generation;                       // never 0
            tx_seq_ = shm::detail::load(window_->to_remote.head);
        }
        writer.start_at(tx_seq_);
        writer.put(tlp);
        tx_seq_ = shm::detail::after(tx_seq_);
        return true;
    }

    // The co-processor has set the memory up. False while it is stopped only once its memory was cleared.
    [[nodiscard]] bool running() const noexcept {
        return window_ != nullptr && shm::detail::load(window_->magic) == shm::Window::kMagic;
    }

    struct Awaiter {
        AsyncShmLink& link;
        bool ok{true};
        bool waiting{false};

        ~Awaiter() noexcept { if (waiting) (void)link.reactor_.modify_fd(link.fd_, 0); }

        // Takes the events so far, then looks at the ring: a packet put after the look makes the fd ready.
        bool await_ready() noexcept {
            uint32_t events = 0u;
            while (::read(link.fd_, &events, sizeof(events)) > 0) {}
            return link.has_packet();
        }
        bool await_suspend(std::coroutine_handle<> h) noexcept {
            waiting = link.reactor_.modify_fd(link.fd_, EPOLLIN | EPOLLONESHOT, h.address()) ||
                      link.reactor_.add_fd(link.fd_, EPOLLIN | EPOLLONESHOT, h.address());
            ok = waiting;
            return waiting;
        }
        bool await_resume() noexcept {
            waiting = false;
            return ok;
        }
    };

    // Sleeps until the co-processor signals. True does not promise a packet; false: the device is unusable.
    [[nodiscard]] Awaiter wait() noexcept { return Awaiter{*this}; }

    [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }
    [[nodiscard]] uint32_t lost() const noexcept { return reader_.lost(); }
    [[nodiscard]] uint32_t restarts() const noexcept { return restarts_; }

private:
    static constexpr int kMaxDevices = 16;
    static constexpr size_t kMapBytes = 8192;

    [[nodiscard]] static bool before(uint32_t a, uint32_t b) noexcept { return static_cast<int32_t>(a - b) < 0; }

    [[nodiscard]] bool has_packet() const noexcept {
        if (!running()) return false;
        const uint32_t head = shm::detail::load(window_->to_host.head);
        return shm::detail::load(window_->generation) != generation_ || before(head, head_) || before(reader_.last(), head);
    }

    EpollReactor& reactor_;
    int fd_{-1};
    bool mapped_{false};
    shm::Window* window_{nullptr};
    shm::Reader<64> reader_{};
    uint32_t generation_{0};
    uint32_t head_{0};   // `head` at the last look
    uint32_t restarts_{0};
    uint32_t tx_generation_{0};
    uint32_t tx_seq_{0};
};

} // namespace abstractx::reactor

#endif // ABSTRACTX_REACTOR_ASYNC_SHM_LINK_HPP
