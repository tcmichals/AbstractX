// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <etl/delegate.h>

#include "abstractx/executor.hpp"
#include "abstractx/hal/platform.hpp"
#include "abstractx/hal/spi.hpp"
#include "abstractx/interrupt_lock.hpp"
#include "asp_coro.hpp"
#include "asp_tlp64.hpp"
#include "hal/gpio_irq.hpp"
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

// IEEE 802.3 (zlib.crc32), four bits at a time.
inline uint32_t crc32(const uint8_t* p, size_t n) noexcept {
    constexpr uint32_t t[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
                                0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    uint32_t c = 0xFFFFFFFFU;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        c = (c >> 4) ^ t[c & 15U];
        c = (c >> 4) ^ t[c & 15U];
    }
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

class FpgaLink {
public:
    using Tlp64 = abstractx::Tlp64;
    using OnTlp = etl::delegate<void(const Tlp64&)>;

    struct Counters {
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
        if (retry_at_ != 0) {
            if (Timer::get_ticks() >= retry_at_) kick(); else Timer::arm_wake(retry_at_);
        } else if (work_ || !tx_.empty()) {
            kick();
        }
    }
    const Counters& counters() const noexcept { return count_; }
    bool alive() const noexcept { return alive_; }           // the last status was valid

    abstractx::coro::Task<void> run() {
        auto& spi = *abstractx::hal::get_spi_port(2);
        (void)spi.init({});
        for (;;) {
            co_await Work{*this};
            retry_at_ = 0;
            // The FPGA holds one packet while an answer waits to be read, and drops the next: read first, then
            // send, and only when it is ready. The status, not the pin, says when it is empty: a pin in
            // interrupt mode cannot be read.
            uint32_t bad = 0, busy = 0;
            for (;;) {
                // @rule INT-3 LINK-1
                cmd_ = fpga_wire::kStatus;
                const auto r = co_await spi.write_then_read_async(kDev, std::span<const uint8_t>{&cmd_, 1},
                    std::span<uint8_t>{buf_.data(), fpga_wire::kDummy + 4}, Lanes::Dual);
                if (r.status != abstractx::hal::SpiStatus::Ok) ++count_.bus_errors;
                std::memcpy(count_.raw.data(), buf_.data(), count_.raw.size());
                const auto s = r.status == abstractx::hal::SpiStatus::Ok ? fpga_wire::status(buf_.data() + fpga_wire::kDummy)
                                                                         : fpga_wire::Status{};
                alive_ = s.valid;
                Tlp64 t{};
                if (!s.valid) {
                    ++count_.bad_status;
                    if (++bad < kTries) continue;
                    while (tx_.pop(t)) ++count_.not_sent;    // no FPGA: do not let them pile up
                    retry_at_ = Timer::get_ticks() + static_cast<uint64_t>(kRetryUs) * Timer::TICKS_PER_US;
                    break;
                }
                bad = 0;
                if (s.overflow || s.crc_error) ++count_.fpga_errors;
                if (s.waiting != 0) {
                    busy = 0;
                    co_await receive(spi);
                } else if (!s.ready) {
                    // @rule LINK-2
                    if (++busy >= kBusyTries) break;         // service() starts again if there is more to send
                } else if (tx_.pop(t)) {
                    busy = 0;
                    std::memcpy(buf_.data(), &t.wire, fpga_wire::kTlp);
                    fpga_wire::seal(buf_.data());
                    cmd_ = fpga_wire::kWrite;
                    const std::array segs{Seg::write(std::span<const uint8_t>{&cmd_, 1}),
                                          Seg::write(std::span<const uint8_t>{buf_.data(), fpga_wire::kTlp}, Lanes::Dual)};
                    const auto w = co_await spi.transfer_async(kDev, segs);
                    if (w.status == abstractx::hal::SpiStatus::Ok) ++count_.sent; else ++count_.bus_errors;
                } else {
                    break;      // @rule INT-4: only here, after a status with 0 waiting
                }
            }
        }
    }

private:
    static constexpr uint32_t kTries = 3, kBusyTries = 100, kRetryUs = 10'000;

    abstractx::coro::Task<void> receive(abstractx::hal::ISpi& spi) {
        cmd_ = fpga_wire::kRead;
        const auto d = co_await spi.write_then_read_async(kDev, std::span<const uint8_t>{&cmd_, 1},
            std::span<uint8_t>{buf_.data(), fpga_wire::kDummy + fpga_wire::kTlp}, Lanes::Dual);
        if (d.status != abstractx::hal::SpiStatus::Ok) { ++count_.bus_errors; co_return; }
        const uint8_t* f = buf_.data() + fpga_wire::kDummy;
        // @rule LINK-5
        if (!fpga_wire::intact(f)) { ++count_.bad_crc; co_return; }
        Tlp64 in{};
        std::memcpy(&in.wire, f, fpga_wire::kCrcAt);   // the CRC stays on the wire
        ++count_.received;
        on_tlp_(in);
    }

    using Seg = abstractx::hal::SpiSegment;
    using Lanes = abstractx::hal::SpiLanes;
    static constexpr abstractx::hal::SpiDevice kDev{.max_hz = 10'000'000};

    // Waits until kick() was called since the last wait.
    struct Work {
        FpgaLink& l;
        bool await_ready() const noexcept { return false; }
        bool await_suspend(std::coroutine_handle<> h) noexcept {
            abstractx::InterruptGuard guard;
            if (l.work_) { l.work_ = false; return false; }
            l.waiter_ = h;
            return true;
        }
        void await_resume() noexcept {}
    };
    // @rule INT-6
    void kick() noexcept {   // any context
        abstractx::InterruptGuard guard;
        if (waiter_ && abstractx::post_from_isr(waiter_)) {
            waiter_ = nullptr;
            work_ = false;
        } else {
            work_ = true;   // running now, or no room for the wake-up: service() tries again
        }
    }

    OnTlp on_tlp_;
    abstractx::MpscTlpRing<> tx_{};
    std::array<uint8_t, fpga_wire::kDummy + fpga_wire::kTlp> buf_{};
    uint8_t cmd_{0};
    Counters count_{};
    bool alive_{false};
    std::coroutine_handle<> waiter_{nullptr};   // shared: guarded by InterruptGuard
    // @rule INT-7
    bool work_{true};                           // shared: as waiter_; true: a packet may wait since before the start
    uint64_t retry_at_{0};                      // main loop only; 0: none
};

} // namespace hal
