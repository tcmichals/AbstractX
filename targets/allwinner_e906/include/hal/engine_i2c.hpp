/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The I/O engine's I2C transfers on the 40-pin header bus, for the E906 and E902 back ends.
 */
#pragma once

#include "abstractx/hal/io_engine.hpp"
#include "hal/i2c.hpp"
#include <atomic>

namespace abstractx::target {

// @impl [SPEC-E906-HAL-04] targets/allwinner_e906/SPECIFICATION.md (rule 9: async engine I2C)
class EngineI2c {
public:
    bool init(uint32_t hz) noexcept {
        hal::I2cConfig cfg{};
        cfg.frequency_hz = hz ? hz : 400'000;
        ready_ = hal::get_header_i2c().init(cfg);
        return ready_;
    }

    // Main loop or edge handler; false when every job is in flight. Never waits.
    bool start(const hal::IoTransfer& x) noexcept {
        if (!ready_ && !init(0)) return false;
        I2cJob* j = alloc_i2c_job();
        if (j == nullptr) return false;
        j->done = x.done;
        hal::I2cRequest req{};
        req.slave_addr = x.device;
        req.tx_data = x.tx;                 // engine-owned buffers: live until the completion
        req.rx_data = x.rx;
        req.repeated_start = !x.tx.empty() && !x.rx.empty();
        req.callback = etl::delegate<void(const hal::I2cResult&)>::create<I2cJob, &I2cJob::on_done>(*j);
        if (hal::get_header_i2c().submit_request(req)) return true;
        j->in_use.store(false, std::memory_order_release);
        return false;
    }

private:
    // One in-flight engine I2C transfer per job; the job holds the engine's completion
    // ([SPEC-E906-HAL-04] rule 9). shared: start_transfer (main or edge ISR) claims, the TWI completion
    // releases; atomic in_use.
    struct I2cJob {
        std::atomic<bool> in_use{false};
        etl::delegate<void(const hal::IoResult&)> done{};
        void on_done(const hal::I2cResult& r) noexcept {
            hal::IoResult out{};
            out.ok = r.status == hal::I2cStatus::Ok;
            out.transferred = out.ok ? r.transferred_bytes : 0;
            out.timestamp_ns = r.timestamp_us * 1000ULL;
            auto cb = done;
            done = {};
            in_use.store(false, std::memory_order_release);
            if (cb.is_valid()) cb(out);
        }
    };
    I2cJob* alloc_i2c_job() noexcept {
        for (auto& j : i2c_jobs_) {
            bool expected = false;
            if (j.in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return &j;
        }
        return nullptr;
    }
    I2cJob i2c_jobs_[4]{};
    bool ready_{false};
};

} // namespace abstractx::target
