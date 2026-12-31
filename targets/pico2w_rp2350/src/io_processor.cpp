/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Raspberry Pi Pico 2 W (RP2350): I/O processor back end, on the application's core.
 * The shared IoEngine ([SPEC-ARCH-13]) decodes TLPs; this file maps its transfers onto the
 * shared PicoSpi DMA request queue and PicoI2c, its triggers onto GPIO edge interrupts, with no
 * doorbell: the dispatcher runs on the same core ([SPEC-PICO-CORE-01]).
 */

#include "abstractx/hal/io_engine.hpp"
#include "abstractx_pico.hpp"

#ifdef PICO_ON_DEVICE
#include "pico/stdlib.h"
#include "pico/time.h"
#include "hardware/gpio.h"
#include "hardware/structs/sio.h"
#endif

#include <array>
#include <atomic>

namespace abstractx::target {

// @impl [SPEC-ARCH-13] docs/DESIGN_SPECIFICATION.md
// @impl [SPEC-TGT-07] targets/SPECIFICATION.md (this target owns the bus)
class PicoIoBackend final : public hal::IIoBackend {
public:
    PicoIoBackend() noexcept {
        for (auto& j : jobs_) j.owner = this;
    }

    void attach(hal::IoEngine& engine) noexcept {
        engine_ = &engine;
        active_ = this;
    }

    // @impl [SPEC-PICO-HAL-02] targets/pico2w_rp2350/SPECIFICATION.md
    bool init_channel(const hal::AutoChannelConfig& ch) noexcept override {
        if (ch.trigger_mode == hal::TriggerMode::Timer) return false;
        if (ch.bus_type == hal::BusType::Spi && ch.cs_pin != 0) return false;   // only GP13 (CS0) is wired
        if (ch.trigger_mode == hal::TriggerMode::GpioEdge) {
            // Through PicoGpio's table: the SDK keeps one GPIO callback per core.
            auto& gpio = hal::get_gpio();
            gpio.configure_pin(ch.trigger_pin, hal::PinMode::Input, hal::PinPull::None);
            const auto edge = ch.trigger_rising ? hal::EdgeTrigger::Rising : hal::EdgeTrigger::Falling;
            if (!gpio.configure_interrupt(ch.trigger_pin, edge, &PicoIoBackend::on_gpio_edge, this)) return false;
        }
        if (ch.bus_type == hal::BusType::Spi) {
            hal::SpiConfig cfg{};
            cfg.frequency_hz = ch.bus_speed_hz ? ch.bus_speed_hz : 10'000'000;
            cfg.mode = hal::SpiMode::Mode3;
            if (!spi_.init(cfg)) return false;
            spi_ready_ = true;
        } else if (ch.bus_type == hal::BusType::I2c) {
            hal::I2cConfig cfg{};
            cfg.frequency_hz = ch.bus_speed_hz ? ch.bus_speed_hz : 400'000;
            hal::get_pico_i2c().init(cfg);
            i2c_ready_ = true;
        }
        return true;
    }

    // SPI: queued on the PicoSpi DMA driver, completed from the DMA ISR.
    // I2C: queued on get_pico_i2c(), completed from I2C0_IRQ ([SPEC-PICO-HAL-01]).
    bool start_transfer(const hal::IoTransfer& x) noexcept override {
        if (x.bus == hal::BusType::Spi) {
            if (!spi_ready_) {
                hal::SpiConfig cfg{};
                cfg.frequency_hz = 10'000'000;
                cfg.mode = hal::SpiMode::Mode3;
                spi_.init(cfg);
                spi_ready_ = true;
            }
            Job* j = alloc_job();
            if (!j) return false;
            j->done = x.done;
            hal::SpiRequest req{};
            req.tx_data = x.tx;
            req.rx_data = x.rx;
            req.callback = etl::delegate<void(const hal::SpiResult&)>::create<Job, &Job::spi_done>(*j);
            if (!spi_.submit_request(req)) {
                j->in_use.store(false, std::memory_order_release);
                return false;
            }
            return true;
        }
        if (x.bus == hal::BusType::I2c) {
            if (!i2c_ready_) {
                hal::I2cConfig cfg{};
                cfg.frequency_hz = 400'000;
                hal::get_pico_i2c().init(cfg);
                i2c_ready_ = true;
            }
            Job* j = alloc_job();
            if (!j) return false;
            j->done = x.done;
            hal::I2cRequest req{};
            req.slave_addr = x.device;
            req.tx_data = x.tx;
            req.rx_data = x.rx;
            req.is_read = !x.rx.empty();
            req.repeated_start = !x.tx.empty() && !x.rx.empty();
            req.callback = etl::delegate<void(const hal::I2cResult&)>::create<Job, &Job::i2c_done>(*j);
            if (!hal::get_pico_i2c().submit_request(req)) {
                j->in_use.store(false, std::memory_order_release);
                return false;
            }
            return true;
        }
        return false;
    }

    bool gpio(const asp_tlp_gpio_req_header_t& req, uint8_t& level) noexcept override {
        const uint32_t bits = req.mask ? req.mask : (1U << req.pin);   // pin < 32 checked by the engine
#if ABSTRACTX_PICO_WIFI
        // GPIO 23, 24, 25 and 29 are the CYW43's power, data, chip select and clock: Core 0 owns them.
        constexpr uint32_t kCyw43Pins = (1U << 23) | (1U << 24) | (1U << 25) | (1U << 29);
        if ((bits & kCyw43Pins) != 0U || ((kCyw43Pins >> req.pin) & 1U) != 0U) return false;
#endif
        switch (req.cmd) {
        case ASP_GPIO_CMD_CONFIG:
            hal::get_gpio().configure_pin(req.pin, static_cast<hal::PinMode>(req.mode),
                                          static_cast<hal::PinPull>(req.pull_edge));
            return true;
#ifdef PICO_ON_DEVICE
        case ASP_GPIO_CMD_SET: sio_hw->gpio_set = bits; return true;
        case ASP_GPIO_CMD_CLR: sio_hw->gpio_clr = bits; return true;
        case ASP_GPIO_CMD_XOR: sio_hw->gpio_togl = bits; return true;
#else
        case ASP_GPIO_CMD_SET:
        case ASP_GPIO_CMD_CLR:
        case ASP_GPIO_CMD_XOR: (void)bits; return true;
#endif
        case ASP_GPIO_CMD_WRITE:
            hal::get_gpio().write_pin(req.pin, req.value != 0);
            return true;
        case ASP_GPIO_CMD_READ:
            level = hal::get_gpio().read_pin(req.pin) ? 1 : 0;
            return true;
        default:
            return false;
        }
    }

    // Virtual BAR: the onboard LED, on boards that have it on an RP2350 pin. The Pico 2 W has it on
    // the CYW43 (Core 0 shows the link state on it); its GPIO 25 is the CYW43's chip select.
    // @impl [SPEC-PICO-HAL-02] targets/pico2w_rp2350/SPECIFICATION.md
#ifdef PICO_DEFAULT_LED_PIN
    static constexpr int kLedPin = PICO_DEFAULT_LED_PIN;
#else
    static constexpr int kLedPin = -1;
#endif
    static bool is_led(uint32_t addr) noexcept {
        return kLedPin >= 0 && addr >= bar::LedBase && addr < bar::LedBase + 0x1000;
    }
    uint32_t read_reg(uint32_t addr) noexcept override {
        return is_led(addr) && hal::get_gpio().read_pin(static_cast<uint32_t>(kLedPin)) ? 1U : 0U;
    }
    void write_reg(uint32_t addr, uint32_t value) noexcept override {
        if (is_led(addr)) hal::get_gpio().write_pin(static_cast<uint32_t>(kLedPin), value != 0);
    }

    // Completions and the dispatcher share Core 1; the interrupt itself wakes wfe.
    // @impl [SPEC-PICO-CORE-01] targets/pico2w_rp2350/SPECIFICATION.md
    void notify_host() noexcept override {}

    void idle_wait() noexcept override {
#ifdef PICO_ON_DEVICE
        __asm__ volatile("wfe");
#endif
    }

    uint64_t now_ns() noexcept override {
#ifdef PICO_ON_DEVICE
        return time_us_64() * 1000ULL;
#else
        return 0;
#endif
    }

private:
    struct Job {
        PicoIoBackend* owner{nullptr};
        std::atomic<bool> in_use{false};
        etl::delegate<void(const hal::IoResult&)> done{};

        void spi_done(const hal::SpiResult& r) noexcept {
            hal::IoResult out{};
            out.ok = r.status == hal::SpiStatus::Ok;
            out.transferred = r.transferred_bytes;
            out.timestamp_ns = r.timestamp_us * 1000ULL;
            finish(out);
        }

        void i2c_done(const hal::I2cResult& r) noexcept {
            hal::IoResult out{};
            out.ok = r.status == hal::I2cStatus::Ok;
            out.transferred = r.transferred_bytes;
            out.timestamp_ns = r.timestamp_us * 1000ULL;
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

    // GPIO interrupt context: only starts the transfer, never resumes.
    static void on_gpio_edge(uint32_t pin, void* ctx) {
        auto* self = static_cast<PicoIoBackend*>(ctx);
        if (self && self->engine_) self->engine_->on_trigger(pin, self->now_ns());
    }

    hal::IoEngine* engine_{nullptr};
    // @impl [SPEC-PICO-HAL-02] targets/pico2w_rp2350/SPECIFICATION.md (shared SPI1 driver, never a second PicoSpi)
    hal::PicoSpi& spi_{hal::get_pico_spi()};
    bool spi_ready_{false};
    bool i2c_ready_{false};
    std::array<Job, hal::IoEngine::kMaxChannels + hal::IoEngine::kBridgeSlots> jobs_{};
    static inline PicoIoBackend* active_{nullptr};
};

struct PicoIoProcessor {
    PicoIoBackend backend{};
    hal::IoEngine engine{backend};
    PicoIoProcessor() noexcept { backend.attach(engine); }
};

static PicoIoProcessor g_pico_io;

} // namespace abstractx::target

namespace abstractx::hal {

IIoProcessor& get_target_io_processor() noexcept {
    return target::g_pico_io.engine;
}

} // namespace abstractx::hal
