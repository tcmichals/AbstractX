// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-SHM-01] targets/linux/SPECIFICATION.md#spec-shm-01
//
// The E902's end of the shared-memory link to Linux. RPMsg is not involved: the data is in SRAM A2 and
// message box channel 2 wakes Linux (remoteproc and RPMsg use channel 1).
#pragma once

#include "abstractx/shm_tlp_ring.hpp"
#include "hal/msgbox.hpp"
#include "memory_map.h"

namespace hal {

class FlightShm {
public:
    // Call once, after abstractx::init(). `generation` differs from start to start (a running counter).
    void init(uint32_t generation) noexcept {
        namespace d = abstractx::shm::detail;
        auto& w = window();
        d::store(w.magic, 0u);
        d::barrier();
        auto* const words = reinterpret_cast<uint32_t*>(E902_FLIGHT_SHM_BASE);
        for (size_t i = 0; i < sizeof(w) / sizeof(uint32_t); ++i) d::store(words[i], 0u);
        writer_.reset();
        reader_.start_at(0u);
        d::store(w.generation, generation | 1u);
        d::barrier();
        d::store(w.magic, abstractx::shm::Window::kMagic);
        d::barrier();
        (void)MsgBox::send(MsgBox::Channel::Channel2, 1u);
    }

    // Never waits. A full FIFO already holds wake-ups Linux has not taken.
    void send(const abstractx::Tlp64& tlp) noexcept {
        writer_.put(tlp);
        (void)MsgBox::send(MsgBox::Channel::Channel2, 1u);
    }

    // The next packet from Linux; false: there is none. Linux does not wake this core: call it regularly.
    [[nodiscard]] bool receive(abstractx::Tlp64& tlp) noexcept {
        if (reader_.get(tlp)) return true;
        (void)reader_.rejoin();                 // Linux wrote while init() cleared the memory: the next packet is taken
        return false;
    }
    [[nodiscard]] uint32_t lost() const noexcept { return reader_.lost(); }

private:
    static abstractx::shm::Window& window() noexcept {
        return *reinterpret_cast<abstractx::shm::Window*>(E902_FLIGHT_SHM_BASE);
    }
    abstractx::shm::Writer<64> writer_{window().to_host};
    abstractx::shm::Reader<32> reader_{window().to_remote};
};

} // namespace hal
