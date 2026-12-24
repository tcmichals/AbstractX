/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX Allwinner XuanTie E906 I2C / TWI driver: one driver, one object per controller.
 */

#include "hal/i2c.hpp"
#include "hal/ccu.hpp"
#include "hal/clic.hpp"
#include "hal/timer.hpp"
#include "hal/driver_wait.hpp"
#include "abstractx/hal/platform.hpp"
#include "abstractx/interrupt_lock.hpp"

// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md
// @impl [SPEC-E906-HAL-01] targets/allwinner_e906/SPECIFICATION.md (FIFO only until TWI DMA is measured)
// @impl [SPEC-E906-IRQ-02] targets/allwinner_e906/SPECIFICATION.md

namespace abstractx::hal {

namespace {

constexpr uint32_t kData = 0x08;
constexpr uint32_t kCntr = 0x0C;
constexpr uint32_t kStat = 0x10;
constexpr uint32_t kCcr  = 0x14;
constexpr uint32_t kSrst = 0x18;

constexpr uint32_t kIntEn  = 1U << 7;
constexpr uint32_t kBusEn  = 1U << 6;
constexpr uint32_t kMSta   = 1U << 5;
constexpr uint32_t kMStp   = 1U << 4;
constexpr uint32_t kIntFlg = 1U << 3;  // cleared by writing 1
constexpr uint32_t kAAck   = 1U << 2;

// CCR = (M << 3) | N, f = 24 MHz / (10 * (M + 1) * 2^N)
constexpr uint32_t kCcr400k = (2U << 3) | 1U;
constexpr uint32_t kCcr100k = (5U << 3) | 2U;

#if defined(TARGET_ALLWINNER_E902)
E906I2c g_header{::hal::ports::kTwi7};
#else
E906I2c g_twi0{::hal::ports::kTwi0};
E906I2c g_header{::hal::ports::kTwi1};
#endif

} // namespace

E906I2c& get_header_i2c() noexcept { return g_header; }
#if defined(TARGET_ALLWINNER_E902)
// @impl [SPEC-E902-HAL-03] targets/allwinner_e902/SPECIFICATION.md
void poll_i2c_timeouts() noexcept { g_header.poll_timeout(); }
II2c& get_i2c_driver() noexcept { return g_header; }
#else
E906I2c& get_e906_i2c() noexcept { return g_twi0; }
E906I2c& get_e906_twi1() noexcept { return g_header; }
// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md (async deadline, rule 8)
void poll_i2c_timeouts() noexcept {
    g_twi0.poll_timeout();
    g_header.poll_timeout();
}

II2c& get_i2c_driver() noexcept { return g_twi0; }
II2c& get_i2c() noexcept { return g_twi0; }
#endif

// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md (pins of this port only, shared line)
bool E906I2c::init(const I2cConfig& config) {
    reg(kCntr) = 0;  // interrupt off; the CLIC line is shared with the other TWI, leave it enabled
    ::hal::Ccu::enable_module(port_.clock);
    recover_bus();  // [SPEC-E906-HAL-04] a device may still hold SDA low; sets the pins, resets the controller
    set_frequency(config.frequency_hz ? config.frequency_hz : 400'000U);
    reg(kCntr) = kBusEn;
    state_ = State::Idle;

    const uint32_t line = ::hal::clic::line_for_gic(port_.gic);
    ::hal::clic::route_gic(port_.gic, true);
    if (!attached_) {
        attached_ = ::hal::irq::attach(line,
            +[](void* ctx) noexcept { static_cast<E906I2c*>(ctx)->on_irq(); }, this);
        ::hal::irq::describe(line, port_.name, &timeouts_);
    }
    return attached_;
}

bool E906I2c::set_frequency(uint32_t frequency_hz) {
    ccr_ = frequency_hz >= 400'000U ? kCcr400k : kCcr100k;
    reg(kCcr) = ccr_;
    return true;
}

// Release a bus a device holds: SDA low after a transfer was cut mid-byte. Pins as GPIO, 9 open-drain SCL
// clocks (~100 kHz) with SDA released, a STOP, a look at SDA (at most 3 rounds), then the TWI function back
// and a controller soft reset. All 9 clocks always: SDA also reads high at every 1 bit the device still has
// to send, and a STOP there is lost when the next bit is 0. SDA high at the 9th clock is the NACK that makes
// the device let go. One pin change per call, so the event loop can do it without waiting.
// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md (I2C bus recovery)
uint32_t E906I2c::recovery_step() noexcept {
    enum : uint8_t { kBegin = 1, kClocks = 2, kStop = kClocks + 18, kCheck = kStop + 4, kReset, kEnable };
    constexpr uint32_t kHalfBitUs = 5;
    const bool has_pins = port_.pins.cfg != 0 && port_.pins.mask != 0;  // else not routed by this target
    const uint8_t step = recovery_step_;

    if (has_pins && step < kReset) {
        auto& cfg = *reinterpret_cast<volatile uint32_t*>(port_.pins.cfg);
        const auto [dat_reg, scl] = ::hal::ports::pin_data(port_.pins);
        auto& dat = *reinterpret_cast<volatile uint32_t*>(dat_reg);
        const uint32_t field = static_cast<uint32_t>(__builtin_ctz(port_.pins.mask));  // SCL field, SDA next
        const uint32_t sda_bit = 1U << (scl + 1U), scl_bit = 1U << scl;
        // Low = output driving 0; released = input, the pull-up raises it.
        auto drive = [&](bool scl_low, bool sda_low) noexcept {
            if (scl_low) dat = dat & ~scl_bit;
            if (sda_low) dat = dat & ~sda_bit;
            cfg = (cfg & ~port_.pins.mask) | (scl_low ? 1U << field : 0U) | (sda_low ? 1U << (field + 4U) : 0U);
        };
        if (step == kBegin) {
            drive(false, false);
            recovery_round_ = 0;
            recovery_step_ = kCheck;
        } else if (step < kStop) {
            drive(((step - kClocks) & 1U) == 0, false);
            recovery_step_ = static_cast<uint8_t>(step + 1U);
        } else if (step < kCheck) {
            // STOP: SDA low -> high while SCL is high
            const uint32_t n = step - kStop;
            drive(n < 2U, n == 1U || n == 2U);
            recovery_step_ = static_cast<uint8_t>(step + 1U);
        } else if (!(dat & sda_bit) && recovery_round_ < 3U) {
            if (recovery_round_++ == 0) recoveries_ = recoveries_ + 1;
            recovery_step_ = kClocks;
            return 0;
        } else {
            recovery_step_ = kReset;
            return 0;
        }
        return kHalfBitUs;
    }
    if (step != kEnable) {
        if (has_pins) {
            auto& cfg = *reinterpret_cast<volatile uint32_t*>(port_.pins.cfg);
            cfg = (cfg & ~port_.pins.mask) | port_.pins.func;
        }
        reg(kCntr) = 0;
        reg(kSrst) = 1;  // soft reset, self-clearing
        recovery_step_ = kEnable;
        return 20;
    }
    if (ccr_ != 0) reg(kCcr) = ccr_;
    reg(kCntr) = kBusEn;
    state_ = State::Idle;
    recovery_step_ = 0;
    return 0;
}

// The whole recovery at once, for init() and synchronous transfers. Bounded: < 400 us.
void E906I2c::recover_bus() noexcept {
    recovery_step_ = 1;
    while (recovery_step_ != 0) {
        const uint32_t us = recovery_step();
        if (us != 0) ::hal::Timer::delay_us(us);
    }
}

I2cCapabilities E906I2c::capabilities() const noexcept {
    I2cCapabilities caps{};
    caps.max_hz = 400'000;
    caps.max_msgs = 2;  // write, read, or write then read (repeated START)
    caps.zero_length_write = true;
    return caps;
}

void E906I2c::cmd(uint32_t bits) noexcept { reg(kCntr) = kBusEn | kIntEn | kIntFlg | bits; }

void E906I2c::start(uint8_t addr, std::span<const uint8_t> tx, std::span<uint8_t> rx) noexcept {
    addr_ = addr;
    tx_ = tx;
    rx_ = rx;
    tx_idx_ = 0;
    rx_idx_ = 0;
    read_phase_ = tx.empty() && !rx.empty();
    status_ = I2cStatus::Ok;
    state_ = State::Busy;
    cmd(kMSta);
}

__attribute__((noinline)) void E906I2c::finish(I2cStatus status) noexcept {
    reg(kCntr) = kBusEn | kMStp | kIntFlg;  // STOP, no further interrupt
    status_ = status;
    state_ = status == I2cStatus::Ok ? State::Done : State::Error;
    if (async_) {
        async_ = false;
        complete_async(status, tx_idx_ + rx_idx_);
    }
}

void E906I2c::complete_async(I2cStatus status, size_t bytes) noexcept {
    I2cResult res{};
    res.status = status;
    res.transferred_bytes = bytes;
    res.msgs_done = status == I2cStatus::Ok ? static_cast<uint8_t>(active_req_.msgs.size()) : 0;
    res.timestamp_us = ::hal::Timer::get_time_us();
    push_completion_from_isr(active_req_, res);
    set_hardware_idle_from_isr();
}

void E906I2c::after_tx() noexcept {
    if (tx_idx_ < tx_.size()) {
        reg(kData) = tx_[tx_idx_++];
        cmd(0);
    } else if (!rx_.empty() && !read_phase_) {
        read_phase_ = true;
        cmd(kMSta);  // repeated START for the read
    } else {
        finish(I2cStatus::Ok);
    }
}

// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md (INT_FLG write-1-to-clear, errors end with STOP)
void E906I2c::on_irq() noexcept {
    if (!(reg(kCntr) & kIntFlg)) {
        return;  // the other TWI on the shared line
    }
    const uint32_t stat = reg(kStat) & 0xFFU;
    if (state_ != State::Busy) {
        reg(kCntr) = kBusEn | kIntFlg;  // stray flag: clear, interrupt off
        return;
    }
    switch (stat) {
        case 0x08:  // START sent
        case 0x10:  // repeated START sent
            reg(kData) = (static_cast<uint32_t>(addr_) << 1) | (read_phase_ ? 1U : 0U);
            cmd(0);
            break;
        case 0x18:  // SLA+W ACK
        case 0x28:  // data byte ACK
            after_tx();
            break;
        case 0x40:  // SLA+R ACK
            cmd(rx_.size() > 1 ? kAAck : 0);
            break;
        case 0x50:  // data received, ACK sent
            if (rx_idx_ < rx_.size()) rx_[rx_idx_++] = static_cast<uint8_t>(reg(kData));
            cmd((rx_.size() - rx_idx_) > 1 ? kAAck : 0);
            break;
        case 0x58:  // last byte received, NACK sent
            if (rx_idx_ < rx_.size()) rx_[rx_idx_++] = static_cast<uint8_t>(reg(kData));
            finish(I2cStatus::Ok);
            break;
        case 0x20:
        case 0x48:
            finish(I2cStatus::NackAddress);
            break;
        case 0x30:
            finish(I2cStatus::NackData);
            break;
        case 0x38:
            finish(I2cStatus::ArbitrationLost);
            break;
        default:
            finish(I2cStatus::BusError);
            break;
    }
}

// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md (bounded wait through the hook)
I2cStatus E906I2c::transfer_sync(uint8_t addr, std::span<const uint8_t> tx,
                                 std::span<uint8_t> rx) noexcept {
    if (start_waiting_) return I2cStatus::QueueFull;  // an async transfer waits for the recovery
    if (state_ == State::Busy) {
        if (async_) return I2cStatus::QueueFull;
        finish(I2cStatus::Cancelled);  // a previous call was interrupted (Ctrl-C): abort it
    }
    if (recovery_step_ != 0) recover_bus();  // [SPEC-E906-HAL-04] after a timeout
    const uint64_t stop_deadline = ::hal::Timer::get_ticks() + 200ULL * ::hal::Timer::TICKS_PER_US;
    while (((reg(kCntr) & kMStp) || (reg(kStat) & 0xFFU) != 0xF8U) && ::hal::Timer::get_ticks() < stop_deadline) {
        ::hal::Timer::delay_us(1);
    }
    if ((reg(kCntr) & kMStp) || (reg(kStat) & 0xFFU) != 0xF8U) {
        recover_bus();
    }
    ::hal::Timer::delay_us(5);
    start(addr, tx, rx);

    const uint64_t deadline = ::hal::Timer::get_ticks() + kTimeoutMs * ::hal::Timer::TICKS_PER_MS;
    while (state_ == State::Busy) {
        if (::hal::Timer::get_ticks() >= deadline) {
            finish(I2cStatus::Timeout);
            timeouts_ = timeouts_ + 1;
            recovery_step_ = 1;  // by the next transfer or by poll_timeout(), whichever comes first
            return I2cStatus::Timeout;
        }
        ::hal::driver_wait(deadline);
    }
    const uint64_t stop_deadline_end = ::hal::Timer::get_ticks() + 200ULL * ::hal::Timer::TICKS_PER_US;
    while ((reg(kCntr) & kMStp) && ::hal::Timer::get_ticks() < stop_deadline_end) {
        ::hal::Timer::delay_us(1);
    }
    ::hal::Timer::delay_us(5);
    return status_;
}

bool E906I2c::write_read_sync(uint8_t slave_addr, std::span<const uint8_t> tx_data,
                              std::span<uint8_t> rx_data) {
    return transfer_sync(slave_addr, tx_data, rx_data) == I2cStatus::Ok;
}

bool E906I2c::write_sync(uint8_t slave_addr, std::span<const uint8_t> tx_data) {
    return transfer_sync(slave_addr, tx_data, {}) == I2cStatus::Ok;
}

bool E906I2c::read_sync(uint8_t slave_addr, std::span<uint8_t> rx_data) {
    return transfer_sync(slave_addr, {}, rx_data) == I2cStatus::Ok;
}

void E906I2c::start_hardware_transfer_from_isr(const I2cRequest& req) noexcept {
    active_req_ = req;
    if (recovery_step_ != 0) {  // poll_timeout() starts it when the bus is free, well within 1 ms
        start_waiting_ = true;
        return;
    }
    start_async();
}

void E906I2c::start_async() noexcept {
    const I2cRequest& req = active_req_;
    if (state_ == State::Busy) {  // a synchronous transfer owns the bus: refuse, leave it running
        complete_async(I2cStatus::QueueFull, 0);
        return;
    }
    std::span<const uint8_t> tx = req.tx_data;
    std::span<uint8_t> rx = req.rx_data;
    uint8_t addr = req.slave_addr;
    if (!req.msgs.empty() || req.recover_bus) {
        const auto& m = req.msgs;
        addr = static_cast<uint8_t>(req.address & 0x7FU);
        if (m.size() == 1 && m[0].is_read()) {
            tx = {};
            rx = m[0].rx;
        } else if (m.size() == 1) {
            tx = m[0].tx;
            rx = {};
        } else if (m.size() == 2 && !m[0].is_read() && m[1].is_read()) {
            tx = m[0].tx;
            rx = m[1].rx;
        } else {
            complete_async(I2cStatus::NotSupported, 0);
            return;
        }
    }
    async_ = true;
    const uint32_t us = req.timeout_us ? req.timeout_us : kI2cDefaultTimeoutUs;
    deadline_ = ::hal::Timer::get_ticks() + static_cast<uint64_t>(us) * ::hal::Timer::TICKS_PER_US;
    ::hal::Timer::arm_wake(deadline_);  // wake a sleeping loop to run poll_timeout()
    start(addr, tx, rx);
}

// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md (async deadline, rule 8)
__attribute__((noinline)) void E906I2c::poll_timeout() noexcept {
    if (!async_ && recovery_step_ == 0) return;  // cheap check; re-checked under the guard
    abstractx::InterruptGuard guard;  // the completion interrupt cannot finish it at the same time
    if (recovery_step_ != 0) {  // @impl [SPEC-E906-HAL-04] (I2C bus recovery, one step per call)
        const uint64_t now = ::hal::Timer::get_ticks();
        if (now >= recovery_next_) {
            recovery_next_ = now + static_cast<uint64_t>(recovery_step()) * ::hal::Timer::TICKS_PER_US;
        }
        if (recovery_step_ != 0) {
            ::hal::Timer::arm_wake(recovery_next_);
        } else if (start_waiting_) {
            start_waiting_ = false;
            start_async();
        }
        return;
    }
    if (!async_ || state_ != State::Busy) return;
    if (::hal::Timer::get_ticks() < deadline_) {
        ::hal::Timer::arm_wake(deadline_);  // the alarm is shared: an earlier deadline may have used it up
    } else {
        timeouts_ = timeouts_ + 1;
        recovery_step_ = 1;  // before finish(): the next queued transfer has to wait for it
        recovery_next_ = ::hal::Timer::get_ticks() + 20ULL * ::hal::Timer::TICKS_PER_US;  // a STOP may still end
        finish(I2cStatus::Timeout);
        ::hal::Timer::arm_wake(recovery_next_);
    }
}

} // namespace abstractx::hal
