// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// S_SPI0 and SPI2, single and dual lane, one interrupt per 64-byte burst; a dual read, and a command with its data, is one burst of any length. Register use follows Linux spi-sun6i.c.
// @impl [SPEC-E902-HAL-01] targets/allwinner_e902/SPECIFICATION.md
#include "hal/spi.hpp"
#include "abstractx/hal/platform.hpp"
#include "abstractx/interrupt_lock.hpp"
#include "hal/clic.hpp"
#include "hal/mmio.hpp"
#include "hal/timer.hpp"
#include "memory_map.h"

namespace hal {
namespace {
constexpr uint32_t GCR = 0x04, TCR = 0x08, IER = 0x10, ISR = 0x14, FCR = 0x18, FSR = 0x1C;
constexpr uint32_t MBC = 0x30, MTC = 0x34, BCC = 0x38, TXD = 0x200, RXD = 0x300;

constexpr uint32_t GCR_EN = 1U << 0, GCR_MASTER = 1U << 1, GCR_TP = 1U << 7, GCR_SRST = 1U << 31;
constexpr uint32_t TCR_CS_MANUAL = 1U << 6, TCR_CS_HIGH = 1U << 7, TCR_DHB = 1U << 8;
constexpr uint32_t TCR_SDM = 1U << 13, TCR_XCH = 1U << 31;   // SDM: normal sampling, up to 24 MHz
constexpr uint32_t ISR_TC = 1U << 12, ISR_RX_READY = 1U << 0;
constexpr uint32_t FCR_RX_LEVEL = 32U;   // RX_READY at half full: 12 us left at 10 MHz dual
constexpr uint32_t FCR_RESET = (1U << 31) | (1U << 15);
constexpr uint32_t BCC_DUAL = 1U << 28;          // bits 23:0: bytes sent single lane; what is received after them is dual
constexpr uint32_t kPb4 = 1U << 4;
} // namespace

bool SpiBus::init() noexcept {
    abstractx::InterruptGuard guard;
    if (ready_) return true;
    (void)setup();   // a failure shows again, and is reported, in the first burst
    if (gic_ != 0) {
        line_ = clic::line_for_gic(gic_);
        clic::route_gic(gic_, true);
    }
    ready_ = irq::attach(line_, +[](void* ctx) { static_cast<SpiBus*>(ctx)->on_irq(); }, this);
    if (ready_) irq::describe(line_, name_, &errors_);
    return ready_;
}

// The soft reset is the only way to end a burst that is stuck: with XCH set the controller ignores writes
// to TCR and to the counters.
bool SpiBus::setup() noexcept {
    mmio::wr32(base_ + GCR, GCR_EN | GCR_MASTER | GCR_TP | GCR_SRST);
    const bool ok = wait_clear(GCR, GCR_SRST);
    mmio::wr32(base_ + GCR, GCR_EN | GCR_MASTER | GCR_TP);
    mmio::wr32(base_ + TCR, TCR_CS_MANUAL | TCR_CS_HIGH | TCR_SDM);
    select(false);
    mmio::wr32(base_ + ISR, 0xFFFFFFFFU);
    mmio::wr32(base_ + IER, ISR_TC);
    return ok;
}

bool SpiBus::wait_clear(uint32_t reg, uint32_t bits) noexcept {
    const uint64_t end = Timer::get_ticks() + kResetUs * static_cast<uint64_t>(Timer::TICKS_PER_US);
    while ((mmio::rd32(base_ + reg) & bits) != 0) {
        if (Timer::get_ticks() >= end) return (mmio::rd32(base_ + reg) & bits) == 0;
    }
    return true;
}

// A byte written before the reset has completed is lost, and the burst then waits for it for ever.
bool SpiBus::reset_fifos() noexcept {
    mmio::wr32(base_ + FCR, FCR_RESET | FCR_RX_LEVEL);
    return wait_clear(FCR, FCR_RESET);
}

void SpiBus::select(bool active) noexcept {
    if (gpio_cs_) {
        const uint32_t v = mmio::rd32(E902_PB_DAT_REG);
        mmio::wr32(E902_PB_DAT_REG, active ? v & ~kPb4 : v | kPb4);
        (void)mmio::rd32(E902_PB_DAT_REG);  // the pin changes before the SPI clock starts
        return;
    }
    const uint32_t v = mmio::rd32(base_ + TCR);
    mmio::wr32(base_ + TCR, active ? v & ~TCR_CS_HIGH : v | TCR_CS_HIGH);
}

bool SpiBus::start(const Phase& p, bool last, Done done) noexcept {
    if (busy_) return false;
    (void)init();   // no interrupt: the deadline ends the transfer
    busy_ = true;
    p_ = p;
    last_ = last;
    done_ = done;
    pos_ = 0;
    // Clock polarity first, then CS, so the first edge is a real one.
    uint32_t tcr = mmio::rd32(base_ + TCR) & ~(3U | TCR_DHB);
    tcr |= p.mode & 3U;
    if (p.rx == nullptr || p.has_cmd) tcr |= TCR_DHB;   // only bytes that are not sent reach the RX FIFO
    mmio::wr32(base_ + TCR, tcr);
    select(true);
    // Per phase, with room for a clock as slow as 1 MHz.
    deadline_ = Timer::get_ticks() + (kTimeoutUs + 8U * static_cast<uint64_t>(p.len)) * Timer::TICKS_PER_US;
    Timer::arm_wake(deadline_);
    if (p.has_cmd) command_burst(); else burst();
    return true;
}

// A read is one burst. A write is two: the A733 does not send dual data after a single-lane byte in one burst (bench,
// 2026-12-24: the FPGA saw no write command). The command takes under 1 us, so it is polled, not an interrupt.
// @impl [SPEC-E902-HAL-01] targets/allwinner_e902/SPECIFICATION.md (7: a command with its data)
void SpiBus::command_burst() noexcept {
    n_ = p_.len;
    const auto n = static_cast<uint32_t>(p_.len);
    const bool sends = p_.tx != nullptr;
    const auto go = [this] { mmio::wr32(base_ + TCR, mmio::rd32(base_ + TCR) | TCR_XCH); };
    mmio::wr32(base_ + ISR, 0xFFFFFFFFU);
    if (!reset_fifos() || (sends && p_.len > kFifo)) {
        deadline_ = Timer::get_ticks();
        Timer::arm_wake(deadline_);
        return;
    }
    mmio::wr8(base_ + TXD, p_.cmd);
    mmio::wr32(base_ + MTC, 1U);
    if (!sends) {
        mmio::wr32(base_ + IER, n > kFifo ? ISR_TC | ISR_RX_READY : ISR_TC);
        mmio::wr32(base_ + MBC, n + 1U);
        mmio::wr32(base_ + BCC, BCC_DUAL | 1U);
        go();
        return;
    }
    mmio::wr32(base_ + IER, 0U);
    mmio::wr32(base_ + MBC, 1U);
    mmio::wr32(base_ + BCC, 1U);
    go();
    while ((mmio::rd32(base_ + ISR) & ISR_TC) == 0) {
        if (Timer::get_ticks() >= deadline_) return;   // check_deadline() reports it
    }
    mmio::wr32(base_ + ISR, 0xFFFFFFFFU);
    mmio::wr32(base_ + IER, ISR_TC);
    mmio::wr32(base_ + MBC, n);
    mmio::wr32(base_ + MTC, n);
    mmio::wr32(base_ + BCC, BCC_DUAL);
    size_t i = 0;
    if ((reinterpret_cast<uintptr_t>(p_.tx) & 3U) == 0) {
        for (; i + 4 <= n; i += 4) mmio::wr32(base_ + TXD, *reinterpret_cast<const uint32_t*>(p_.tx + i));
    }
    for (; i < n; ++i) mmio::wr8(base_ + TXD, p_.tx[i]);
    go();
}

void SpiBus::burst() noexcept {
    const size_t left = p_.len - pos_;
    // @rule TURN-3 TIME-1: a dual read is one burst, without a pause
    n_ = whole() || left < kFifo ? left : kFifo;
    const auto n = static_cast<uint32_t>(n_);
    // A dual read sends nothing; a single-lane read clocks out the fill byte.
    const bool sends = p_.tx != nullptr || !p_.dual;
    mmio::wr32(base_ + ISR, 0xFFFFFFFFU);
    if (!reset_fifos()) {   // send nothing; the main loop reports it, never start() itself
        deadline_ = Timer::get_ticks();
        Timer::arm_wake(deadline_);
        return;
    }
    mmio::wr32(base_ + IER, whole() && n_ > kFifo ? ISR_TC | ISR_RX_READY : ISR_TC);
    mmio::wr32(base_ + MBC, n);
    mmio::wr32(base_ + MTC, sends ? n : 0U);
    mmio::wr32(base_ + BCC, p_.dual ? BCC_DUAL : n);
    if (sends) {
        for (size_t i = 0; i < n_; ++i) {
            mmio::wr8(base_ + TXD, p_.tx != nullptr ? p_.tx[pos_ + i] : p_.fill);
        }
    }
    mmio::wr32(base_ + TCR, mmio::rd32(base_ + TCR) | TCR_XCH);
}

void SpiBus::check_deadline() noexcept {
    if (!busy_) return;
    abstractx::InterruptGuard guard;
    if (!busy_) return;
    if (Timer::get_ticks() >= deadline_) {
        finish(Status::Timeout);
    } else {
        Timer::arm_wake(deadline_);   // the wake is shared: another one may have consumed it
    }
}

void SpiBus::drain() noexcept {
    for (uint32_t have = mmio::rd32(base_ + FSR) & 0xFFU; have != 0 && pos_ < p_.len; --have) {
        p_.rx[pos_++] = mmio::rd8(base_ + RXD);
    }
}

void SpiBus::drain_words() noexcept {
    uint32_t have = mmio::rd32(base_ + FSR) & 0xFFU;
    while (have != 0 && pos_ < p_.len) {
        uint8_t* const at = p_.rx + pos_;
        if ((reinterpret_cast<uintptr_t>(at) & 3U) == 0 && have >= 4U && p_.len - pos_ >= 4U) {
            *reinterpret_cast<uint32_t*>(at) = mmio::rd32(base_ + RXD);
            pos_ += 4;
            have -= 4U;
        } else {
            *at = mmio::rd8(base_ + RXD);
            ++pos_;
            --have;
        }
    }
}

void SpiBus::on_irq() noexcept {
    const uint32_t why = mmio::rd32(base_ + ISR) & mmio::rd32(base_ + IER);
    if (why == 0) return;                                  // shared line: not ours
    if (busy_ && (whole() || p_.has_cmd)) {
        if (p_.has_cmd) {
            if (p_.rx != nullptr) drain_words(); else if ((why & ISR_TC) != 0) pos_ = p_.len;
            if (p_.len - pos_ <= kFifo) mmio::wr32(base_ + IER, ISR_TC);   // the rest fits: one more interrupt, at the end
        } else {
            drain();
        }
        mmio::wr32(base_ + ISR, why);                      // after the drain: RX_READY is a level
        if ((why & ISR_TC) == 0) return;
        mmio::wr32(base_ + IER, ISR_TC);
        finish(pos_ == p_.len ? Status::Ok : Status::BusError);
        return;
    }
    mmio::wr32(base_ + ISR, why);
    if ((why & ISR_TC) == 0 || !busy_) return;             // late, after a timeout
    if (p_.rx != nullptr) {
        if ((mmio::rd32(base_ + FSR) & 0xFFU) < n_) {   // done, but bytes are missing
            finish(Status::BusError);
            return;
        }
        for (size_t i = 0; i < n_; ++i) p_.rx[pos_ + i] = mmio::rd8(base_ + RXD);
    }
    pos_ += n_;
    if (pos_ < p_.len) {
        burst();
    } else {
        finish(Status::Ok);
    }
}

void SpiBus::finish(Status st) noexcept {
    if (st != Status::Ok) {
        errors_ = errors_ + 1U;
        (void)setup();   // a late burst must not reach the next transfer
    }
    if (last_ || st != Status::Ok) select(false);
    busy_ = false;
    const Done cb = done_;
    done_ = {};
    if (cb.is_valid()) cb(st);
    if (!busy_ && idle_.is_valid()) idle_();   // someone waited for the bus
}

static SpiBus g_s_spi0{E902_S_SPI0_BASE, true, 0, 38, "s_spi0"};   // S_SPI: direct line
static SpiBus g_spi2{E902_SPI2_BASE, false, 58, 0, "spi2"};
SpiBus& s_spi0() noexcept { return g_s_spi0; }
SpiBus& spi2() noexcept { return g_spi2; }

} // namespace hal

namespace abstractx::hal {

class E902SpiDriver final : public ISpi {
public:
    E902SpiDriver(::hal::SpiBus& bus, bool dual) noexcept : bus_(bus), dual_(dual) {
        bus_.set_idle_hook(etl::delegate<void()>::create<E902SpiDriver, &E902SpiDriver::on_bus_idle>(*this));
    }

    bool init(const SpiConfig&) override {   // the clock is Linux's ([SPEC-E902-HAL-01] 3)
        return bus_.init();
    }
    void select(bool active) override { bus_.select(active); }

    SpiCapabilities capabilities() const noexcept override {
        SpiCapabilities c{};
        c.fifo_bytes = ::hal::SpiBus::kFifo;
        c.max_segments = 8;
        c.num_cs = 1;
        c.modes = 0x0F;
        c.lanes = static_cast<uint8_t>(spi_lane_bit(SpiLanes::Single) | (dual_ ? spi_lane_bit(SpiLanes::Dual) : 0U));
        c.cs_release_between_segments = true;
        return c;
    }

    void on_bus_idle() noexcept {
        if (waiting_) next();   // the I/O engine had the bus
    }

protected:
    void start_hardware_transfer_from_isr(const SpiRequest& req) noexcept override {
        req_ = req;
        seg_ = 0;
        bytes_ = 0;
        next();
    }

private:
    size_t count() const noexcept { return req_.device != nullptr ? req_.segments.size() : 1U; }

    void next() noexcept {
        ::hal::SpiBus::Phase p{};
        bool release = true;
        std::span<const uint8_t> tx = req_.tx_data;
        std::span<uint8_t> rx = req_.rx_data;
        p.dual = req_.is_dual_spi;
        if (req_.device != nullptr) {
            const SpiSegment& s = req_.segments[seg_];
            tx = s.tx;
            rx = s.rx;
            p.dual = s.lanes == SpiLanes::Dual;
            p.fill = req_.device->fill;
            p.mode = static_cast<uint8_t>(req_.device->mode);
            release = seg_ + 1U == count() || s.release_cs_after;
        } else if (p.dual && (!dual_ || (!tx.empty() && !rx.empty()))) {
            done(SpiStatus::NotSupported);   // dual is half duplex and SPI2 only
            return;
        } else if (!tx.empty() && !rx.empty() && tx.size() != rx.size()) {
            done(SpiStatus::InvalidArgument);
            return;
        }
        p.tx = tx.empty() ? nullptr : tx.data();
        p.rx = rx.empty() ? nullptr : rx.data();
        p.len = tx.empty() ? rx.size() : tx.size();
        if (p.len == 0) {
            done(SpiStatus::InvalidArgument);
            return;
        }
        waiting_ = !bus_.start(p, release, ::hal::SpiBus::Done::create<E902SpiDriver, &E902SpiDriver::on_phase>(*this));
        if (!waiting_) bytes_ += p.len;
    }

    void on_phase(SpiStatus st) noexcept {
        if (st == SpiStatus::Ok && ++seg_ < count()) {
            next();
            return;
        }
        done(st);
    }

    void done(SpiStatus st) noexcept {
        SpiResult r{};
        r.status = st;
        r.transferred_bytes = st == SpiStatus::Ok ? bytes_ : 0U;
        r.segments_done = seg_;
        r.timestamp_us = ::hal::Timer::get_time_us();
        const SpiRequest finished = req_;
        req_ = {};
        push_completion_from_isr(finished, r);
        set_hardware_idle_from_isr();
    }

    ::hal::SpiBus& bus_;
    bool       dual_;
    bool       waiting_{false};
    SpiRequest req_{};
    size_t     seg_{0};
    size_t     bytes_{0};
};

static E902SpiDriver g_imu_spi{::hal::s_spi0(), false};
static E902SpiDriver g_fpga_spi{::hal::spi2(), true};

ISpi& get_spi_driver() noexcept { return g_imu_spi; }
ISpi* get_spi_port(uint8_t bus) noexcept {
    if (bus <= 1) return &g_imu_spi;
    return bus == 2 ? &g_fpga_spi : nullptr;
}

} // namespace abstractx::hal

void hal::spi_deadlines() noexcept {
    g_s_spi0.check_deadline();
    g_spi2.check_deadline();
}
