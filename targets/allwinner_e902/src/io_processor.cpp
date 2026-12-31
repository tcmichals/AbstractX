// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// I/O engine back end: SPI transfers started by the data-ready edge interrupt.
// @impl [SPEC-E902-IRQ-02] targets/allwinner_e902/SPECIFICATION.md
#include "hal/io_processor.hpp"
#include "abstractx/hal/io_engine.hpp"
#include "hal/engine_i2c.hpp"
#include "hal/spi.hpp"
#include "hal/timer.hpp"
#include "hal/uart.hpp"

namespace abstractx::target {

// @impl [SPEC-TGT-07] targets/SPECIFICATION.md (this target owns the bus)
class E902IoBackend final : public hal::IIoBackend {
public:
    void attach(hal::IoEngine& e) noexcept { engine_ = &e; }

    bool init_channel(const hal::AutoChannelConfig& ch) noexcept override {
        if (ch.trigger_mode == hal::TriggerMode::Timer) return false;
        if (ch.bus_type == hal::BusType::I2c) return i2c_.init(ch.bus_speed_hz);
        if (ch.bus_type != hal::BusType::Spi || (ch.bus_index != 0 && ch.bus_index != 2)) return false;
        ::hal::SpiBus* b = bus(ch.bus_index);
        if (!b || !b->init()) return false;
        if (ch.trigger_mode != hal::TriggerMode::GpioEdge) return true;
        armed_ = ::hal::gpio_irq::arm(ch.trigger_pin, ch.trigger_rising, &E902IoBackend::on_edge, this);
        pin_ = ch.trigger_pin;
        return armed_;
    }

    // Main loop or edge handler; the completion comes from the SPI interrupt.
    bool start_transfer(const hal::IoTransfer& x) noexcept override {
        if (x.bus == hal::BusType::I2c) return i2c_.start(x);
        if (x.bus != hal::BusType::Spi || (x.bus_index != 0 && x.bus_index != 2) || x.device != 0 || x.rx.empty()) return false;
        abstractx::InterruptGuard guard;
        ::hal::SpiBus* b = bus(x.bus_index);
        if (!b) return false;
        if (b->busy()) {
            busy_drops_ = busy_drops_ + 1U;
            return false;
        }
        Job& j = jobs_[x.bus_index == 2 ? 1 : 0];
        j = Job{x.done, x.rx.size(), ::hal::Timer::get_time_ns()};
        const ::hal::SpiBus::Phase p{.tx = x.tx.empty() ? nullptr : x.tx.data(), .rx = x.rx.data(), .len = x.rx.size()};
        return b->start(p, true, ::hal::SpiBus::Done::create<Job, &Job::finish>(j));
    }

    size_t serial_xfer(uint8_t, uint32_t baud_hz, std::span<const uint8_t> tx, std::span<uint8_t> rx) noexcept override {
        auto& uart = hal::get_e906_uart3();
        if (baud_hz != 0 && baud_hz != baud_) {
            baud_ = baud_hz;
            uart.init(baud_hz);
        }
        if (!tx.empty()) (void)uart.queue_tx(tx);
        return rx.empty() ? 0U : uart.read(rx);
    }

    void idle_wait() noexcept override { __asm__ volatile("wfi"); }
    uint64_t now_ns() noexcept override { return ::hal::Timer::get_time_ns(); }
    void on_stop() noexcept override {
        if (armed_) ::hal::gpio_irq::disarm(pin_);
        armed_ = false;
    }

    void guard() noexcept {
        if (armed_ && ::hal::gpio_irq::rearm_if_masked(pin_)) ++rearms_;
    }
    uint32_t busy_drops() const noexcept { return busy_drops_; }
    uint32_t rearms() const noexcept { return rearms_; }

private:
    struct Job {   // shared: filled with interrupts masked, read by the SPI interrupt
        etl::delegate<void(const hal::IoResult&)> done{};
        size_t   len{0};
        uint64_t t0_ns{0};
        void finish(hal::SpiStatus st) noexcept {
            hal::IoResult r{};
            r.ok = st == hal::SpiStatus::Ok;
            r.transferred = r.ok ? len : 0U;
            r.timestamp_ns = t0_ns;
            const auto cb = done;
            done = {};
            if (cb.is_valid()) cb(r);
        }
    };

    static ::hal::SpiBus* bus(uint8_t index) noexcept {
        if (index == 0) return &::hal::s_spi0();
        if (index == 2) return &::hal::spi2();
        return nullptr;
    }
    static void on_edge(void* ctx, uint32_t gpio, uint32_t) noexcept {   // interrupt context: starts a read only
        auto& self = *static_cast<E902IoBackend*>(ctx);
        if (self.engine_ != nullptr) self.engine_->on_trigger(gpio, ::hal::Timer::get_time_ns());
    }

    hal::IoEngine* engine_{nullptr};
    Job      jobs_[2]{};
    EngineI2c i2c_{};
    bool     armed_{false};
    uint32_t pin_{0};
    uint32_t baud_{0};
    uint32_t rearms_{0};
    volatile uint32_t busy_drops_{0};   // shared: written with interrupts masked, any reads
};

struct E902IoProcessor {
    E902IoBackend backend{};
    hal::IoEngine engine{backend};
    E902IoProcessor() noexcept { backend.attach(engine); }
};
static E902IoProcessor g_io;

} // namespace abstractx::target

abstractx::hal::IIoProcessor& abstractx::hal::get_target_io_processor() noexcept { return target::g_io.engine; }
void hal::drdy_guard() noexcept { abstractx::target::g_io.backend.guard(); }
uint32_t hal::drdy_rearms() noexcept { return abstractx::target::g_io.backend.rearms(); }
uint32_t hal::auto_busy_drops() noexcept { return abstractx::target::g_io.backend.busy_drops(); }
