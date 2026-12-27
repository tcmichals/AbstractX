/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Trace packets to a file or the network on a second thread ([SPEC-TRACE-11])
 */
#ifndef TARGETS_LINUX_TRACE_WRITER_HPP
#define TARGETS_LINUX_TRACE_WRITER_HPP

#include "abstractx/trace/frame_ring.hpp"
#include "abstractx/trace/tracer.hpp"
#include <atomic>
#include <chrono>
#include <pthread.h>
#include <sched.h>
#include <thread>

namespace abstractx::hal {

using Clock = std::chrono::steady_clock;

// @impl [SPEC-TRACE-11] docs/DESIGN_SPECIFICATION.md
class TraceWriter final : public trace::ITraceTransport {
public:
    ~TraceWriter() override { stop(); }

    bool start(void (*write)(const uint8_t*, size_t), uint64_t cores) noexcept {
        write_ = write;
        stop_.store(false, std::memory_order_relaxed);
        try {
            thread_ = std::thread([this, cores] { run(cores); });
        } catch (...) {
            return false;
        }
        return true;
    }

    // Writes what is left, then ends the thread.
    void stop() noexcept {
        if (!thread_.joinable()) return;
        stop_.store(true, std::memory_order_release);
        thread_.join();
    }

    bool drain(uint32_t timeout_ms) noexcept {
        const auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
        while (thread_.joinable() && ring_.size() != 0) {
            if (Clock::now() >= until) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }

    std::span<uint8_t> acquire(size_t max_bytes) noexcept override {
        const std::span<uint8_t> slot = ring_.acquire();
        return slot.first(slot.size() < max_bytes ? slot.size() : max_bytes);
    }
    void commit(std::span<uint8_t> buffer, size_t used) noexcept override { (void)ring_.commit(buffer, used); }

private:
    // Looks every 5 ms instead of being woken: a wake-up would be a system call of the producer.
    static constexpr auto kLook = std::chrono::milliseconds(5);
    static constexpr size_t kSlots = 2048;   // 2 MB: about three seconds at 700 packets a second

    void run(uint64_t cores) noexcept {
        (void)pthread_setname_np(pthread_self(), "trace_writer");
        if (cores != 0) {
            cpu_set_t set;
            CPU_ZERO(&set);
            for (unsigned c = 0; c < 64; ++c) {
                if ((cores >> c) & 1U) CPU_SET(c, &set);
            }
            (void)pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
        }
        for (;;) {
            const bool last = stop_.load(std::memory_order_acquire);   // read first: nothing is published after it
            for (auto packet = ring_.peek(); !packet.empty(); packet = ring_.peek()) {
                write_(packet.data(), packet.size());
                ring_.release();
            }
            if (last) return;
            std::this_thread::sleep_for(kLook);
        }
    }

    trace::FrameRing<1024, kSlots> ring_{};
    void (*write_)(const uint8_t*, size_t){nullptr};   // set before the thread starts
    // shared: stop() sets, the writer thread reads; std::atomic
    std::atomic<bool> stop_{false};
    std::thread thread_{};
};

} // namespace abstractx::hal

#endif // TARGETS_LINUX_TRACE_WRITER_HPP
