// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-SHM-01] targets/linux/SPECIFICATION.md#spec-shm-01
//
// 64-byte TLPs through memory that two processors share: one writer, one reader, no lock and no message.
// Aligned 32-bit accesses only, so it works on memory mapped uncached. The writer never waits: a reader
// that is too slow finds its slot written over, and counts what it lost.

#ifndef ABSTRACTX_SHM_TLP_RING_HPP
#define ABSTRACTX_SHM_TLP_RING_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "asp_tlp64.hpp"

namespace abstractx::shm {

namespace detail {
#if defined(__riscv)
// The co-processor core has no atomic instructions, and an aligned word access is one bus access there.
inline uint32_t load(const uint32_t& w) noexcept { return *static_cast<const volatile uint32_t*>(&w); }
inline void store(uint32_t& w, uint32_t v) noexcept { *static_cast<volatile uint32_t*>(&w) = v; }
inline void barrier() noexcept { std::atomic_thread_fence(std::memory_order_seq_cst); }
#else
// Every access is ordered with the ones around it, which is all barrier() would add.
inline uint32_t load(const uint32_t& w) noexcept { return __atomic_load_n(&w, __ATOMIC_ACQUIRE); }
inline void store(uint32_t& w, uint32_t v) noexcept { __atomic_store_n(&w, v, __ATOMIC_RELEASE); }
inline void barrier() noexcept {}
#endif
constexpr uint32_t after(uint32_t seq) noexcept { return seq == 0xFFFFFFFFu ? 1u : seq + 1u; }   // 0 = empty
} // namespace detail

inline constexpr size_t kTlpWords = sizeof(asp_tlp64_t) / sizeof(uint32_t);

struct Slot {
    uint32_t data[kTlpWords];
    uint32_t check;   // xor of data and seq
    uint32_t seq;     // packet number from 1, written last; 0 = empty or being written
};

template <size_t N>
struct Ring {
    static_assert(N >= 4 && (N & (N - 1)) == 0, "a power of two");
    uint32_t head;    // number of the newest packet
    uint32_t reserved;
    Slot slots[N];
};

template <size_t N>
class Writer {
public:
    explicit Writer(Ring<N>& ring) noexcept : ring_(ring) {}

    void put(const Tlp64& tlp) noexcept {
        uint32_t w[kTlpWords];
        std::memcpy(w, &tlp.wire, sizeof(w));
        seq_ = detail::after(seq_);
        Slot& s = ring_.slots[seq_ % N];
        detail::store(s.seq, 0u);
        detail::barrier();
        uint32_t check = seq_;
        for (size_t i = 0; i < kTlpWords; ++i) {
            detail::store(s.data[i], w[i]);
            check ^= w[i];
        }
        detail::store(s.check, check);
        detail::barrier();
        detail::store(s.seq, seq_);
        detail::store(ring_.head, seq_);
        detail::barrier();
    }

    void reset() noexcept { seq_ = 0u; }
    // Goes on behind packet number `seq`: a writer that starts again while its reader runs must not begin at 1.
    void start_at(uint32_t seq) noexcept { seq_ = seq; }

private:
    Ring<N>& ring_;
    uint32_t seq_{0};
};

template <size_t N>
class Reader {
public:
    Reader() noexcept = default;
    explicit Reader(const Ring<N>& ring) noexcept : ring_(&ring) {}

    // The next packet, in order. False: there is none.
    [[nodiscard]] bool get(Tlp64& tlp) noexcept {
        for (size_t tries = 0; tries < N; ++tries) {
            const uint32_t want = detail::after(seq_);
            const Slot& s = ring_->slots[want % N];
            const uint32_t before = detail::load(s.seq);
            if (before != want) {
                if (before == 0u || static_cast<int32_t>(before - want) < 0) return false;
                skip_to_recent();
                continue;
            }
            detail::barrier();
            uint32_t w[kTlpWords];
            uint32_t check = want;
            for (size_t i = 0; i < kTlpWords; ++i) {
                w[i] = detail::load(s.data[i]);
                check ^= w[i];
            }
            const uint32_t stored = detail::load(s.check);
            detail::barrier();
            if (detail::load(s.seq) != want) continue;   // written over while it was copied: look again
            seq_ = want;
            if (check != stored) {
                ++lost_;
                continue;
            }
            std::memcpy(&tlp.wire, w, sizeof(w));
            return true;
        }
        return false;
    }

    // After get() found nothing: if the writer's numbers are more than a ring away from the last packet taken (it wrote
    // while this side cleared the memory), go on from `head`. True: done so. [SPEC-SHM-01]
    bool rejoin() noexcept {
        const uint32_t head = detail::load(ring_->head);
        // Signed: a packet can be taken after its number is written and before head is, so head may be one behind.
        if (head == 0u || static_cast<int32_t>(head - seq_) <= static_cast<int32_t>(N)) return false;
        seq_ = head;
        ++rejoined_;
        return true;
    }
    void start_at(uint32_t seq) noexcept { seq_ = seq; }
    [[nodiscard]] uint32_t rejoined() const noexcept { return rejoined_; }
    [[nodiscard]] uint32_t last() const noexcept { return seq_; }
    [[nodiscard]] uint32_t lost() const noexcept { return lost_; }

private:
    // Half a ring behind the newest, so the writer does not catch up again at once
    void skip_to_recent() noexcept {
        const uint32_t to = detail::load(ring_->head) - static_cast<uint32_t>(N / 2u);
        const auto gap = static_cast<int32_t>(to - seq_);
        if (gap <= 0) return;
        lost_ += static_cast<uint32_t>(gap);
        seq_ = to;
    }

    const Ring<N>* ring_{nullptr};
    uint32_t seq_{0};
    uint32_t lost_{0};
    uint32_t rejoined_{0};
};

// The memory both sides map. The co-processor owns it: the loader may clear it at every start, so the
// co-processor writes `magic` last, and `generation` tells one start from the next.
struct Window {
    static constexpr uint32_t kMagic = 0x31504C54u;   // "TLP1"
    uint32_t magic;
    uint32_t generation;
    uint32_t reserved[6];
    Ring<64> to_host;
    Ring<32> to_remote;
};
static_assert(sizeof(Slot) == 72 && sizeof(Window) <= 8192);

} // namespace abstractx::shm

#endif // ABSTRACTX_SHM_TLP_RING_HPP
