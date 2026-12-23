/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Where a data-ready sample spends its time on a Linux bus thread, step by step, as a histogram per
 * step. Off by default; -DABX_STEP_PROFILE=1 turns it on, as for the runtime's step().
 * @impl [SPEC-LINUX-PROF-01] targets/linux/SPECIFICATION.md
 */
#ifndef ABSTRACTX_TARGET_BUS_PROFILE_HPP
#define ABSTRACTX_TARGET_BUS_PROFILE_HPP

#ifndef ABX_STEP_PROFILE
#define ABX_STEP_PROFILE 0
#endif

#include <array>
#include <cstddef>
#include <cstdint>
#include <time.h>

namespace abstractx::target {

// Wake: edge until its thread runs. ReadEdge: fetch the edge. Start: until the transfer call.
// Transfer: the ioctl. Publish: build the packet and push it. Notify: wake the consumer.
enum class BusPhase : uint8_t { Wake, ReadEdge, Start, Transfer, Publish, Notify, Count };

inline constexpr std::array<const char*, static_cast<size_t>(BusPhase::Count)> kBusPhaseName{
    "wake", "read edge", "start", "transfer", "publish", "notify"};

// Written by one thread (the bus worker that owns it); read it after that thread has stopped.
class BusProfile {
public:
    static constexpr size_t kBins = 4096;      // of 250 ns: 1 ms, the last one takes the rest
    static constexpr uint64_t kBinNs = 250;

    static uint64_t now_ns() noexcept {
        timespec ts{};
        (void)::clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<uint64_t>(ts.tv_sec) * 1'000'000'000U + static_cast<uint64_t>(ts.tv_nsec);
    }

    void begin(uint64_t now) noexcept { last_ = now; edge_ = false; }

    // The sample's edge is known: everything from here on belongs to it.
    void edge(uint64_t edge_ns) noexcept {
        add(BusPhase::Wake, last_ > edge_ns ? last_ - edge_ns : 0U);
        edge_ = true;
    }

    void mark(BusPhase phase) noexcept {
        if (!edge_) return;                    // a request without an edge is not a sample
        const uint64_t now = now_ns();
        add(phase, now - last_);
        last_ = now;
        if (phase == BusPhase::Notify) edge_ = false;
    }

    uint32_t count(BusPhase phase) const noexcept { return count_[index(phase)]; }

    // Upper edge, in ns, of the bin that holds the given share (per 1000) of the samples.
    uint64_t at(BusPhase phase, uint32_t per_mille) const noexcept {
        const auto& h = bins_[index(phase)];
        const uint64_t want = (static_cast<uint64_t>(count(phase)) * per_mille + 999U) / 1000U;
        uint64_t seen = 0;
        for (size_t i = 0; i < kBins; ++i) {
            seen += h[i];
            if (seen >= want && seen != 0) return (i + 1U) * kBinNs;
        }
        return 0;
    }

private:
    static constexpr size_t index(BusPhase p) noexcept { return static_cast<size_t>(p); }
    void add(BusPhase phase, uint64_t ns) noexcept {
        const uint64_t bin = ns / kBinNs;
        ++bins_[index(phase)][bin < kBins ? static_cast<size_t>(bin) : kBins - 1U];
        ++count_[index(phase)];
    }

    uint64_t last_{0};
    bool edge_{false};
    std::array<uint32_t, static_cast<size_t>(BusPhase::Count)> count_{};
    std::array<std::array<uint32_t, kBins>, static_cast<size_t>(BusPhase::Count)> bins_{};
};

#if ABX_STEP_PROFILE
inline BusProfile g_spi_profile;                              // written by the SPI thread only
inline thread_local BusProfile* t_bus_profile{nullptr};       // set on the thread that is profiled
inline void bus_begin() noexcept { if (t_bus_profile) t_bus_profile->begin(BusProfile::now_ns()); }
inline void bus_edge(uint64_t ns) noexcept { if (t_bus_profile) t_bus_profile->edge(ns); }
inline void bus_mark(BusPhase p) noexcept { if (t_bus_profile) t_bus_profile->mark(p); }
#else
inline void bus_begin() noexcept {}
inline void bus_edge(uint64_t) noexcept {}
inline void bus_mark(BusPhase) noexcept {}
#endif

} // namespace abstractx::target

#endif // ABSTRACTX_TARGET_BUS_PROFILE_HPP
