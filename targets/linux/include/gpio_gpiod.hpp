/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Target: libgpiod v2 Edge Detection & Event Wrapper
 */

#ifndef ABSTRACTX_TARGET_GPIO_GPIOD_HPP
#define ABSTRACTX_TARGET_GPIO_GPIOD_HPP

// ABSTRACTX_HAS_LIBGPIOD_V2 comes from the build (pkg-config libgpiod >= 2, [SPEC-LINUX-GPIO-01]):
// the v2 header defines its constants as enum values, so it cannot be detected here.
#if defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2
#include <gpiod.h>
#endif

#if !(defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2)
struct gpiod_chip;
struct gpiod_line_request;
struct gpiod_edge_event_buffer;
#endif

#include <cstdint>
#include <ctime>
#include <fcntl.h>
#include <functional>
#include <atomic>
#include "eventfd.hpp"

namespace abstractx::target {

class GpiodV2Monitor {
public:
    GpiodV2Monitor() noexcept = default;

    ~GpiodV2Monitor() noexcept {
        close();
    }

    // @impl [SPEC-LINUX-GPIO-01] targets/linux/SPECIFICATION.md
    // false: the chip exists but the line could not be requested. Simulation only without
    // libgpiod or without the chip.
    bool open_pin_interrupt(const char* chip_path, unsigned int line_offset, bool rising = true, bool falling = false) noexcept {
        close();
        line_offset_ = line_offset;

#if defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2
        if (!chip_path || chip_path[0] == '\0') {
            chip_path = "/dev/gpiochip0";
        }

        chip_ = ::gpiod_chip_open(chip_path);
        if (!chip_) {
            sim_eventfd_ = EventFd(true);
            return true;
        }

        struct gpiod_line_settings* settings = ::gpiod_line_settings_new();
        if (!settings) return false;

        ::gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT);
        
        enum gpiod_line_edge edge = GPIOD_LINE_EDGE_NONE;
        if (rising && falling) {
            edge = GPIOD_LINE_EDGE_BOTH;
        } else if (rising) {
            edge = GPIOD_LINE_EDGE_RISING;
        } else if (falling) {
            edge = GPIOD_LINE_EDGE_FALLING;
        }
        ::gpiod_line_settings_set_edge_detection(settings, edge);

        struct gpiod_line_config* line_cfg = ::gpiod_line_config_new();
        if (!line_cfg) {
            ::gpiod_line_settings_free(settings);
            return false;
        }

        unsigned int offsets[1] = {line_offset};
        ::gpiod_line_config_add_line_settings(line_cfg, offsets, 1, settings);
        ::gpiod_line_settings_free(settings);

        struct gpiod_request_config* req_cfg = ::gpiod_request_config_new();
        if (!req_cfg) {
            ::gpiod_line_config_free(line_cfg);
            return false;
        }
        ::gpiod_request_config_set_consumer(req_cfg, "AbstractX_DRDY");

        request_ = ::gpiod_chip_request_lines(chip_, req_cfg, line_cfg);
        ::gpiod_request_config_free(req_cfg);
        ::gpiod_line_config_free(line_cfg);

        if (!request_) {
            ::gpiod_chip_close(chip_);
            chip_ = nullptr;
            return false;
        }

        // A wake-up for an edge that is already gone must not block the reader.
        const int fd = ::gpiod_line_request_get_fd(request_);
        (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        event_buf_ = ::gpiod_edge_event_buffer_new(16);
        return true;
#else
        (void)chip_path; (void)line_offset; (void)rising; (void)falling;
        sim_eventfd_ = EventFd(true);
        return true;
#endif
    }

    void close() noexcept {
        unread_ = 0;
#if defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2
        if (event_buf_) {
            ::gpiod_edge_event_buffer_free(event_buf_);
            event_buf_ = nullptr;
        }
        if (request_) {
            ::gpiod_line_request_release(request_);
            request_ = nullptr;
        }
        if (chip_) {
            ::gpiod_chip_close(chip_);
            chip_ = nullptr;
        }
#endif
    }

    int get_fd() const noexcept {
#if defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2
        if (request_) {
            return ::gpiod_line_request_get_fd(request_);
        }
#endif
        return sim_eventfd_.fd();
    }

    bool is_simulated() const noexcept {
        return (request_ == nullptr);
    }

    // Two steps ([SPEC-ARCH-01]): the read is a system call and may sleep, so it runs without the
    // InterruptLock; deliver() then runs under it. The caller keeps close() away during the read.
    void read_events() noexcept {
#if defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2
        if (request_ && event_buf_) {
            const int count = ::gpiod_line_request_read_edge_events(request_, event_buf_, 16);
            unread_ = count > 0 ? static_cast<uint64_t>(count) : 0U;
            return;
        }
#endif
        unread_ = sim_eventfd_.is_valid() ? sim_eventfd_.drain() : 0U;
    }

    template <typename Callback>
    void deliver(Callback&& cb) noexcept {
        const uint64_t count = unread_;
        unread_ = 0;
#if defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2
        if (request_ && event_buf_) {
            for (uint64_t i = 0; i < count; ++i) {
                struct gpiod_edge_event* ev = ::gpiod_edge_event_buffer_get_event(event_buf_, static_cast<unsigned long>(i));
                if (ev) {
                    cb(::gpiod_edge_event_get_line_offset(ev), ::gpiod_edge_event_get_timestamp_ns(ev));
                }
            }
            return;
        }
#endif
        // One trigger per simulated edge, stamped on the same clock as gpiod events.
        for (uint64_t i = 0; i < count; ++i) cb(line_offset_, monotonic_ns());
    }

    // Both steps, for a caller that holds no lock.
    template <typename Callback>
    int process_events(Callback&& cb) noexcept {
        read_events();
        const int count = static_cast<int>(unread_);
        deliver(cb);
        return count;
    }

    void trigger_simulated_edge() noexcept {
        if (sim_eventfd_.is_valid()) {
            sim_eventfd_.notify(1);
        }
    }

private:
    static uint64_t monotonic_ns() noexcept {
        struct timespec ts{};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<uint64_t>(ts.tv_sec) * 1'000'000'000ULL + static_cast<uint64_t>(ts.tv_nsec);
    }

    unsigned int                    line_offset_{0};
#if defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2
    struct gpiod_chip*              chip_{nullptr};
#endif
    struct gpiod_line_request*      request_{nullptr};
#if defined(ABSTRACTX_HAS_LIBGPIOD_V2) && ABSTRACTX_HAS_LIBGPIOD_V2
    struct gpiod_edge_event_buffer* event_buf_{nullptr};
#endif
    EventFd                         sim_eventfd_{};
    uint64_t                        unread_{0};   // events read, not delivered yet

};

} // namespace abstractx::target

#endif // ABSTRACTX_TARGET_GPIO_GPIOD_HPP
