/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Linux Target: I/O processor back end.
 * The shared IoEngine ([SPEC-ARCH-13]) decodes TLPs; this file maps its transfers onto the
 * spidev / i2c-dev worker threads, its triggers onto gpiod events in an epoll reactor, and
 * its host notification onto an eventfd.
 */

#include "hal/ports.hpp"
#include "abstractx/hal/io_engine.hpp"
#include "epoll_reactor.hpp"
#include "eventfd.hpp"
#include "spi_worker.hpp"
#include "i2c_worker.hpp"
#include "gpio_gpiod.hpp"
#include "linux_io.hpp"

#include <array>
#include <atomic>
#include <cstdio>

namespace abstractx::target {

// @impl [SPEC-ARCH-13] [SPEC-LINUX-SPI-01] targets/linux/SPECIFICATION.md#spec-linux-spi-01
class LinuxIoBackend final : public hal::IIoBackend {
public:
    static constexpr size_t MAX_EVENTS = 16;

    LinuxIoBackend() noexcept : rx_doorbell_(true), wake_eventfd_(true) {
        for (auto& j : jobs_) j.owner = this;
        if (reactor_.is_valid()) {
            reactor_.add_fd_u64(wake_eventfd_.fd(), EPOLLIN, FD_TAG_WAKE);
        }
    }

    void attach(hal::IoEngine& engine) noexcept { engine_ = &engine; }

    void set_gpiochip(const char* path) noexcept { gpiochip_ = (path && path[0]) ? path : "/dev/gpiochip0"; }

    // @impl [SPEC-LINUX-GPIO-01] targets/linux/SPECIFICATION.md
    bool init_channel(const hal::AutoChannelConfig& ch) noexcept override {
        // The worker before the trigger: creating its thread takes milliseconds under mlockall(),
        // and edges that arrive meanwhile are lost samples (Cubie A7Z, 2026-12-23).
        if (!ensure_worker(ch.bus_type, ch.bus_index, static_cast<uint8_t>(ch.cs_pin), ch.bus_speed_hz)) return false;
        if (ch.trigger_mode == hal::TriggerMode::GpioEdge) {
            InterruptGuard lock;
            reading_.wait(true, std::memory_order_acquire);   // never close a line that is being read
            size_t idx = num_triggers_;
            for (size_t i = 0; i < num_triggers_; ++i) {
                if (triggers_[i].channel_id == ch.channel_id) {
                    idx = i;
                    break;
                }
            }
            if (idx >= hal::IoEngine::kMaxChannels) return false;
            auto& t = triggers_[idx];
            const int old_fd = t.monitor.get_fd();
            if (old_fd >= 0) reactor_.remove_fd(old_fd);
            t.monitor.close();
            t.channel_id = ch.channel_id;
            t.pin = ch.trigger_pin;
            if (!t.monitor.open_pin_interrupt(gpiochip_, ch.trigger_pin, ch.trigger_rising, !ch.trigger_rising)) {
                return false;   // a real chip refused the line: never fall back to simulation
            }
            const int fd = t.monitor.get_fd();
            if (fd >= 0) reactor_.add_fd_u64(fd, EPOLLIN | EPOLLET, FD_TAG_TRIGGER_BASE + idx);
            if (idx == num_triggers_) ++num_triggers_;
        }
        return true;
    }

    bool trigger_simulated(uint32_t pin) const noexcept {
        InterruptGuard lock;
        for (size_t i = 0; i < num_triggers_; ++i) {
            if (triggers_[i].pin == pin) return triggers_[i].monitor.is_simulated();
        }
        return false;
    }

    bool simulate_edge(uint32_t pin) noexcept {
        InterruptGuard lock;
        for (size_t i = 0; i < num_triggers_; ++i) {
            if (triggers_[i].pin == pin && triggers_[i].monitor.is_simulated()) {
                triggers_[i].monitor.trigger_simulated_edge();
                return true;
            }
        }
        return false;
    }

    // Bridge transfers may arrive before any channel uses the bus: start workers on demand.
    // The job slot keeps the done delegate; the worker calls back into it on its thread.
    bool start_transfer(const hal::IoTransfer& x) noexcept override {
        if (!ensure_worker(x.bus, x.bus_index, x.device, 10'000'000)) return false;
        Job* j = alloc_job();
        if (!j) return false;
        j->done = x.done;
        bool ok = false;
        if (x.bus == hal::BusType::Spi) {
            hal::SpiRequest req{};
            req.tx_data = x.tx;
            req.rx_data = x.rx;
            req.callback = etl::delegate<void(const hal::SpiResult&)>::create<Job, &Job::spi_done>(*j);
            ok = spi_.submit(req);
        } else if (x.bus == hal::BusType::I2c) {
            hal::I2cRequest req{};
            req.slave_addr = x.device;
            req.tx_data = x.tx;
            req.rx_data = x.rx;
            req.repeated_start = !x.tx.empty() && !x.rx.empty();
            req.callback = etl::delegate<void(const hal::I2cResult&)>::create<Job, &Job::i2c_done>(*j);
            ok = i2c_.submit(req);
        }
        if (!ok) j->in_use.store(false, std::memory_order_release);
        return ok;
    }

    void notify_host() noexcept override {
        rx_doorbell_.notify(1);
        wake_eventfd_.notify(1);
        // @impl [SPEC-ARCH-15] docs/DESIGN_SPECIFICATION.md (results are in a ring, not a posted handle)
        abstractx::wake();
    }

    int poll_events(int timeout_ms) noexcept override {
        if (!reactor_.is_valid()) return 0;
        std::array<struct epoll_event, MAX_EVENTS> events{};
        const int count = reactor_.wait(events, timeout_ms);
        for (int i = 0; i < count; ++i) {
            const uint64_t tag = events[static_cast<size_t>(i)].data.u64;
            if (tag == FD_TAG_WAKE) {
                wake_eventfd_.drain();
            } else {
                serve_trigger(tag);
            }
        }
        return count > 0 ? count : 0;
    }

    void idle_wait() noexcept override { (void)poll_events(100); }

    void on_open() noexcept override {
        InterruptGuard lock;
        stopped_ = false;
    }

    // Triggers first, then the workers. stopped_ keeps an edge or a completion that is still being
    // served on another thread from starting a worker again while this one joins it.
    void on_stop() noexcept override {
        {
            InterruptGuard lock;
            stopped_ = true;
            reading_.wait(true, std::memory_order_acquire);
            for (size_t i = 0; i < num_triggers_; ++i) {
                const int fd = triggers_[i].monitor.get_fd();
                if (fd >= 0) reactor_.remove_fd(fd);
                triggers_[i].monitor.close();
            }
            num_triggers_ = 0;
        }
        wake_eventfd_.notify(1);
        spi_.stop();   // joins its thread, which may need the lock: not under it
        i2c_.stop();
    }

    EventFd& rx_doorbell() noexcept { return rx_doorbell_; }

private:
    // Reads the line's events without the InterruptLock ([SPEC-ARCH-01]: no read under it) and starts the
    // transfers with it. reading_ keeps the trigger open during the read; it is set under the lock and
    // cleared without it, so configure() and on_stop() may wait for it with the lock held.
    // One thread pumps the engine (step() or run()).
    // @impl [SPEC-ARCH-01] docs/DESIGN_SPECIFICATION.md#spec-arch-01 (no read under the lock)
    void serve_trigger(uint64_t tag) noexcept {
        Trigger* t = nullptr;
        {
            InterruptGuard lock;
            if (tag < FD_TAG_TRIGGER_BASE || tag >= FD_TAG_TRIGGER_BASE + num_triggers_) return;
            t = &triggers_[tag - FD_TAG_TRIGGER_BASE];
            reading_.store(true, std::memory_order_release);
        }
        t->monitor.read_events();
        reading_.store(false, std::memory_order_release);
        reading_.notify_all();
        InterruptGuard lock;
        const uint32_t pin = t->pin;
        t->monitor.deliver([this, pin](unsigned int, uint64_t ts_ns) {
            if (engine_) engine_->on_trigger(pin, ts_ns);
        });
    }

    // The bus worker runs, or false after on_stop(). Checked and started under one lock.
    // @impl [SPEC-ARCH-13] docs/DESIGN_SPECIFICATION.md (4: no transfer starts after stop)
    bool ensure_worker(hal::BusType bus, uint8_t index, uint8_t cs, uint32_t hz) noexcept {
        InterruptGuard lock;
        if (stopped_) return false;
        if (bus == hal::BusType::Spi) {
            if (!spi_.is_running()) start_spi(index, cs, hz);
        } else if (bus == hal::BusType::I2c) {
            if (!i2c_.is_running()) i2c_.start(::hal::ports::kI2c1Dev);
        }
        return true;
    }

    // /dev/spidev<bus>.<cs> ([SPEC-LINUX-GPIO-01]); spidev_path_ outlives the worker's open().
    void start_spi(uint8_t bus, uint8_t cs, uint32_t hz) noexcept {
        std::snprintf(spidev_path_, sizeof(spidev_path_), "/dev/spidev%u.%u",
                      static_cast<unsigned>(bus), static_cast<unsigned>(cs));
        spi_.start(spidev_path_, hz ? hz : 10'000'000, 3);
    }

    struct Job {
        LinuxIoBackend* owner{nullptr};
        std::atomic<bool> in_use{false};
        etl::delegate<void(const hal::IoResult&)> done{};

        void spi_done(const hal::SpiResult& r) noexcept {
            hal::IoResult out{};
            out.ok = r.status == hal::SpiStatus::Ok;
            out.transferred = r.transferred_bytes;
            out.duration_us = static_cast<uint32_t>(r.bus_duration_us);
            out.timestamp_ns = r.timestamp_us * 1000ULL;
            finish(out);
        }
        void i2c_done(const hal::I2cResult& r) noexcept {
            hal::IoResult out{};
            out.ok = r.status == hal::I2cStatus::Ok;
            out.transferred = r.transferred_bytes;
            finish(out);
        }
        void finish(const hal::IoResult& out) noexcept {
            auto cb = done;
            in_use.store(false, std::memory_order_release);
            if (cb.is_valid()) cb(out);
        }
    };

    Job* alloc_job() noexcept {
        for (auto& j : jobs_) {
            bool expected = false;
            if (j.in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return &j;
        }
        return nullptr;
    }

    struct Trigger {
        uint8_t channel_id{0};
        uint32_t pin{0};
        GpiodV2Monitor monitor{};
    };

    static constexpr uint64_t FD_TAG_WAKE         = 2;
    static constexpr uint64_t FD_TAG_TRIGGER_BASE = 10;

    hal::IoEngine* engine_{nullptr};
    const char* gpiochip_{"/dev/gpiochip0"};
    char spidev_path_[32]{};
    EpollReactor reactor_{};
    EventFd rx_doorbell_;
    EventFd wake_eventfd_;
    SpiWorker spi_{};
    I2cWorker i2c_{};
    std::array<Trigger, hal::IoEngine::kMaxChannels> triggers_{};
    size_t num_triggers_{0};
    bool stopped_{false};   // under InterruptGuard
    std::atomic<bool> reading_{false};  // shared: set under InterruptGuard, cleared without it; atomic
    std::array<Job, hal::IoEngine::kMaxChannels + hal::IoEngine::kBridgeSlots> jobs_{};
};

struct LinuxIoProcessor {
    LinuxIoBackend backend{};
    hal::IoEngine engine{backend};
    LinuxIoProcessor() noexcept { backend.attach(engine); }
};

static LinuxIoProcessor g_linux_io;

void set_linux_gpiochip(const char* path) noexcept { g_linux_io.backend.set_gpiochip(path); }
bool linux_trigger_simulated(uint32_t pin) noexcept { return g_linux_io.backend.trigger_simulated(pin); }
bool linux_simulate_edge(uint32_t pin) noexcept { return g_linux_io.backend.simulate_edge(pin); }

} // namespace abstractx::target

namespace abstractx::hal {

IIoProcessor& get_target_io_processor() noexcept {
    return target::g_linux_io.engine;
}

} // namespace abstractx::hal
