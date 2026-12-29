// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <atomic>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <etl/delegate.h>

#include "abstractx/executor.hpp"
#include "abstractx/interrupt_lock.hpp"
#include "asp_coro.hpp"
#include "asp_tlp64.hpp"
#include "hal/gpio_irq.hpp"
#include "hal/spi.hpp"
#include "hal/timer.hpp"
#include "tlp_ring.hpp"

// TLPs to and from the FPGA (abstractx-fpga) over SPI2 in dual mode, with INT_REQ.
// @impl [SPEC-E902-FPGA-01] targets/allwinner_e902/SPECIFICATION.md
namespace hal {

inline constexpr uint32_t kFpgaIntPin = gpio_irq::pin('M', 4);   // header pin 37

namespace fpga_wire {
inline constexpr uint8_t kStatus = 0xA0, kWrite = 0xA1, kRead = 0xA2;
inline constexpr size_t  kTlp = 64, kCrcAt = 60;
// @rule TURN-1 (the host drops it)
inline constexpr size_t  kDummy = 1;            // turnaround byte before read data

// @impl [SPEC-TLP-CRC-01] docs/tier2_contracts/TLP_BUS_SPECIFICATION.md
// IEEE 802.3 (zlib.crc32), a byte at a time: with a table of 1 KB.
inline constexpr std::array<uint32_t, 256> kCrcTable = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1U) != 0 ? (c >> 1) ^ 0xEDB88320U : c >> 1;
        t[i] = c;
    }
    return t;
}();
inline uint32_t crc32(const uint8_t* p, size_t n) noexcept {
    uint32_t c = 0xFFFFFFFFU;
    for (const uint8_t* const end = p + n; p != end; ++p) c = (c >> 8) ^ kCrcTable[(c ^ *p) & 0xFFU];
    return ~c;
}
// @impl [SPEC-E902-FPGA-01] targets/allwinner_e902/SPECIFICATION.md (CRC at bytes 60 to 63, little-endian)
inline void seal(uint8_t* f) noexcept {
    const uint32_t c = crc32(f, kCrcAt);
    for (size_t i = 0; i < 4; ++i) f[kCrcAt + i] = static_cast<uint8_t>(c >> (8 * i));
}
inline bool intact(const uint8_t* f) noexcept {
    const uint32_t c = crc32(f, kCrcAt);
    for (size_t i = 0; i < 4; ++i) {
        if (f[kCrcAt + i] != static_cast<uint8_t>(c >> (8 * i))) return false;
    }
    return true;
}
// Status word: 0x64, flags (high nibble: overflow, CRC error, ready, packet waiting), packets waiting, 0x08.
struct Status {
    bool valid{false}, overflow{false}, crc_error{false}, ready{false};   // ready: room for one packet
    uint8_t waiting{0};
};
inline Status status(const uint8_t* s) noexcept {
    const bool ok = s[0] == 0x64 && s[3] == 0x08;
    return {ok, ok && (s[1] & 0x80U) != 0, ok && (s[1] & 0x40U) != 0, ok && (s[1] & 0x20U) != 0, ok ? s[2] : uint8_t{0}};
}
} // namespace fpga_wire

// The SPI interrupt runs the link: the end of one transfer starts the next, without the main loop. Only packets
// that arrived go to a coroutine, run(), which checks the CRC and passes them on.
class FpgaLink {
public:
    using Tlp64 = abstractx::Tlp64;
    using OnTlp = etl::delegate<void(const Tlp64&)>;

    struct Counters {   // shared: written with interrupts masked, except received and bad_crc (run())
        uint32_t sent{0}, received{0};
        uint32_t bus_errors{0};     // SPI transfer failed
        uint32_t not_sent{0};       // dropped: no FPGA
        uint32_t bad_status{0};     // the FPGA did not answer
        uint32_t bad_crc{0};        // from the FPGA
        uint32_t fpga_errors{0};    // status polls in which the FPGA reports a CRC error or an overflow
        uint32_t interrupts{0};
        std::array<uint8_t, 5> raw{};   // the last status read, dummy byte first
    };

    explicit FpgaLink(OnTlp on_tlp) noexcept : on_tlp_(on_tlp) {}

    // Arms INT_REQ; then spawn run(). Main loop: call service() after each step.
    bool init() noexcept {
        // @rule INT-2
        return gpio_irq::arm(kFpgaIntPin, true, [](void* self, uint32_t, uint32_t) {
            auto& l = *static_cast<FpgaLink*>(self);
            l.count_.interrupts = l.count_.interrupts + 1U;
            l.kick();
        }, this);
    }
    bool send(const Tlp64& t) noexcept {
        const bool ok = tx_.push(t);
        kick();
        return ok;
    }
    void poll_status() noexcept { kick(); }                  // reads the status, and any packet waiting
    abstractx::MpscTlpRing<>& tx_ring() noexcept { return tx_; }
    // Every main loop step: starts the link for packets put straight into tx_ring(), for a wake-up that did
    // not fit before, and again kRetryUs after the FPGA did not answer (INT_REQ may be high already: no new edge).
    // @rule INT-6 (tries again)
    void service() noexcept {
        abstractx::InterruptGuard guard;
        if (rx_head_ != rx_tail_) wake();
        if (step_ != Step::Idle) return;
        if (retry_at_ != 0) {
            if (Timer::get_ticks() >= retry_at_) kick(); else Timer::arm_wake(retry_at_);
        } else if (again_ || !tx_.empty()) {
            kick();
        }
    }
    const Counters& counters() const noexcept { return count_; }
    bool alive() const noexcept { return alive_; }           // the last status was valid

    abstractx::coro::Task<void> run() {
        (void)spi2().init();
        kick();   // @rule INT-7: a packet may wait since before the start
        for (;;) {
            co_await Arrived{*this};
            while (rx_tail_ != rx_head_) {
                std::atomic_signal_fence(std::memory_order_acquire);
                const uint8_t* const f = rx_[rx_tail_ % kRxSlots].data;
                // @rule LINK-5
                if (fpga_wire::intact(f)) {
                    Tlp64 in{};
                    std::memcpy(&in.wire, f, fpga_wire::kCrcAt);   // the CRC stays on the wire
                    ++count_.received;
                    on_tlp_(in);
                } else {
                    ++count_.bad_crc;
                }
                std::atomic_signal_fence(std::memory_order_release);
                rx_tail_ = rx_tail_ + 1U;
                if (full_) { full_ = false; kick(); }
            }
        }
    }

private:
    static constexpr uint32_t kTries = 3, kBusyTries = 100, kRetryUs = 10'000, kRxSlots = 8;
    enum class Step : uint8_t { Idle, Status, Read, Write };
    struct alignas(4) Slot {                    // dummy byte first, the packet word aligned behind it
        uint8_t pad[3];
        uint8_t dummy;
        uint8_t data[fpga_wire::kTlp];
    };

    // All below with interrupts masked: from kick(), or at the end of a transfer.
    void start(Step step, const SpiBus::Phase& p) noexcept {
        step_ = step;
        if (!spi2().start(p, true, SpiBus::Done::create<FpgaLink, &FpgaLink::on_done>(*this))) {
            step_ = Step::Idle;                 // someone else has the bus: service() tries again
            again_ = true;
        }
    }
    void read_status() noexcept {
        // @rule INT-3 LINK-1
        again_ = false;
        start(Step::Status, {.rx = &stat_.dummy, .len = fpga_wire::kDummy + 4, .dual = true, .has_cmd = true, .cmd = fpga_wire::kStatus});
    }
    void read_packet() noexcept {
        if (rx_head_ - rx_tail_ == kRxSlots) {  // the packets stay in the FPGA until run() has made room
            full_ = true;
            step_ = Step::Idle;
            return;
        }
        start(Step::Read, {.rx = &rx_[rx_head_ % kRxSlots].dummy, .len = fpga_wire::kDummy + fpga_wire::kTlp, .dual = true,
                           .has_cmd = true, .cmd = fpga_wire::kRead});
    }
    void on_done(SpiBus::Status st) noexcept {
        const bool ok = st == SpiBus::Status::Ok;
        const Step was = step_;
        step_ = Step::Idle;
        if (!ok) ++count_.bus_errors;
        switch (was) {
        case Step::Status: act(ok); return;
        case Step::Read:
            if (ok) {
                std::atomic_signal_fence(std::memory_order_release);
                rx_head_ = rx_head_ + 1U;
                wake();
                if (--waiting_ != 0) { read_packet(); return; }
            }
            read_status();                      // @rule INT-4: INT_REQ may have stayed high
            return;
        case Step::Write:
            if (ok) ++count_.sent;
            // The status before this write said 0 waiting. A packet since then gave an edge, and kick() noted it.
            if (!ok || again_ || !tx_.empty()) read_status();
            return;
        case Step::Idle: return;
        }
    }
    void act(bool ok) noexcept {
        std::memcpy(count_.raw.data(), &stat_.dummy, count_.raw.size());
        const auto s = ok ? fpga_wire::status(stat_.data) : fpga_wire::Status{};
        alive_ = s.valid;
        if (!s.valid) {
            ++count_.bad_status;
            if (++bad_ < kTries) { read_status(); return; }
            bad_ = 0;
            while (tx_.pop(out_)) ++count_.not_sent;    // no FPGA: do not let them pile up
            retry_at_ = Timer::get_ticks() + static_cast<uint64_t>(kRetryUs) * Timer::TICKS_PER_US;
            return;
        }
        bad_ = 0;
        if (s.overflow || s.crc_error) ++count_.fpga_errors;
        if (s.waiting != 0) {
            busy_ = 0;
            waiting_ = s.waiting;
            read_packet();
        } else if (!s.ready && !tx_.empty()) {
            // @rule LINK-2
            if (++busy_ < kBusyTries) read_status(); else busy_ = 0;   // service() starts again
        } else if (s.ready && tx_.pop(out_)) {
            busy_ = 0;
            fpga_wire::seal(reinterpret_cast<uint8_t*>(&out_.wire));
            start(Step::Write, {.tx = reinterpret_cast<const uint8_t*>(&out_.wire), .len = fpga_wire::kTlp, .dual = true,
                                .has_cmd = true, .cmd = fpga_wire::kWrite});
        } else if (again_) {
            read_status();
        }                                       // @rule INT-4: else idle, after a status with 0 waiting
    }
    void kick() noexcept {                      // any context
        abstractx::InterruptGuard guard;
        if (step_ == Step::Idle && !full_) {
            retry_at_ = 0;
            read_status();
        } else {
            again_ = true;
        }
    }

    // Waits until packets have arrived.
    struct Arrived {
        FpgaLink& l;
        bool await_ready() const noexcept { return false; }
        bool await_suspend(std::coroutine_handle<> h) noexcept {
            abstractx::InterruptGuard guard;
            if (l.rx_head_ != l.rx_tail_) return false;
            l.waiter_ = h;
            return true;
        }
        void await_resume() noexcept {}
    };
    // @rule INT-6: a wake-up that does not fit stays, service() repeats it
    void wake() noexcept { if (waiter_ && abstractx::post_from_isr(waiter_)) waiter_ = nullptr; }

    OnTlp on_tlp_;
    abstractx::MpscTlpRing<> tx_{};             // taken from with interrupts masked only
    // shared: all below, main loop with interrupts masked and the SPI interrupt
    std::array<Slot, kRxSlots> rx_{};
    volatile uint32_t rx_head_{0}, rx_tail_{0}; // head: SPI interrupt; tail: run()
    Slot stat_{};
    alignas(4) Tlp64 out_{};
    Counters count_{};
    Step step_{Step::Idle};
    uint8_t waiting_{0};                        // packets the last status promised, not read yet
    uint32_t bad_{0}, busy_{0};
    bool alive_{false};
    bool again_{false};                         // kicked while busy: one more status before the link sleeps
    volatile bool full_{false};                 // stopped, no free slot
    std::coroutine_handle<> waiter_{nullptr};
    uint64_t retry_at_{0};                      // 0: none
};

} // namespace hal
