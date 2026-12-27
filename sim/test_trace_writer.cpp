/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * @verifies [SPEC-TRACE-11] docs/DESIGN_SPECIFICATION.md
 */
#undef NDEBUG
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sched.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "abstractx/abstractx.hpp"
#include "abstractx/trace/event_trace.hpp"
#include "abstractx/trace/runtime_stats.hpp"
#include "abstractx/trace/trace_dispatcher.hpp"

using namespace abstractx;

namespace {
std::atomic<bool> g_stuck{false}, g_inside{false};
std::vector<uint32_t> g_written;      // writer thread; read here only after a drain
std::thread::id g_writer_id;
int g_writer_cores = 0;

// A storage that stops for as long as the test wants.
void slow_storage(const uint8_t* data, size_t len) {
    g_inside.store(true);
    while (g_stuck.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    uint32_t n = 0;
    assert(len == sizeof(n));
    std::memcpy(&n, data, len);
    g_written.push_back(n);
    g_writer_id = std::this_thread::get_id();
    cpu_set_t set;
    assert(sched_getaffinity(0, sizeof(set), &set) == 0);
    g_writer_cores = CPU_COUNT(&set);
}

// Storage stands still: the producer gets through all its packets anyway, and nothing accepted is lost or mixed up.
void storage_stops() {
    cpu_set_t all;
    assert(sched_getaffinity(0, sizeof(all), &all) == 0);
    unsigned core = 0;
    while (!CPU_ISSET(core, &all)) ++core;
    trace::ITraceTransport* t = hal::platform_trace_writer(slow_storage, uint64_t{1} << core);
    assert(t != nullptr);
    g_stuck.store(true);
    std::vector<uint32_t> accepted;
    uint32_t refused = 0;
    for (uint32_t i = 0; i < 5000; ++i) {
        const auto slot = t->acquire(1024);
        if (slot.empty()) { ++refused; continue; }
        std::memcpy(slot.data(), &i, sizeof(i));
        t->commit(slot, sizeof(i));
        accepted.push_back(i);
    }
    // This line is only reached while storage is stopped if the producer never waited for it.
    assert(g_stuck.load() && refused > 0 && accepted.size() + refused == 5000);
    while (!g_inside.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    assert(!hal::platform_trace_writer_drain(50));       // says that it is not all written
    g_stuck.store(false);
    assert(hal::platform_trace_writer_drain(10'000));
    (void)hal::platform_trace_writer(nullptr, 0);        // ends the thread
    assert(g_written == accepted);
    assert(g_writer_id != std::this_thread::get_id() && g_writer_cores == 1);
    std::printf("storage stopped: %zu kept, %u refused and known\n", accepted.size(), refused);
}

// Through init(): the file is whole after trace_finish(), packet by packet.
void whole_file() {
    const std::string path = "/tmp/abx_writer_" + std::to_string(::getpid()) + ".ctf";
    Config c;
    c.trace.sink_type = TraceSinkType::File;
    c.trace.sink_target = path.c_str();
    c.trace.writer_thread = true;
    c.trace.status_period_ms = 3'600'000;   // no regular report during the test: the last one comes from trace_finish()
    assert(init(c));
    constexpr uint32_t kSpans = 3000, kFirst = 0x77000000;
    for (uint32_t i = 0; i < kSpans; ++i) {
        events::span(events::kResume, kFirst + i, i, 1);
        if (i % 50 == 0) (void)step();
    }
    assert(trace_finish(5000));
    std::FILE* f = std::fopen(path.c_str(), "rb");
    assert(f != nullptr);
    size_t packets = 0, bytes = 0;
    std::vector<bool> seen(kSpans);
    uint32_t reported_steps = 0;
    trace::CtfPacketHeader h{};
    while (std::fread(&h, sizeof(h), 1, f) == 1) {
        assert(h.magic == 0xC1FC1FC1u && h.packet_size_bits % 8 == 0 && h.packet_size_bits / 8 >= sizeof(h));
        assert(h.events_discarded == 0);
        std::vector<uint8_t> body(h.packet_size_bits / 8 - sizeof(h));
        assert(std::fread(body.data(), 1, body.size(), f) == body.size());
        if (h.stream_id == events::kTimelineStream) {
            events::TimelineHeader t{};
            std::memcpy(&t, body.data(), sizeof(t));
            assert(t.dropped == 0 && body.size() == sizeof(t) + t.n * sizeof(events::TimelineEvent));
            for (size_t i = 0; i < t.n; ++i) {
                events::TimelineEvent e{};
                std::memcpy(&e, body.data() + sizeof(t) + i * sizeof(e), sizeof(e));
                if (e.id >= kFirst && e.id < kFirst + kSpans) seen[e.id - kFirst] = true;
            }
        }
        if (h.stream_id == stats::kStreamId) {
            stats::RuntimeStatsHeader s{};
            std::memcpy(&s, body.data(), sizeof(s));
            reported_steps = s.steps;
        }
        ++packets;
        bytes += h.packet_size_bits / 8;
    }
    for (uint32_t i = 0; i < kSpans; ++i) assert(seen[i]);      // the last ones too: they waited for a full packet
    assert(stats::g_state.steps > 0 && reported_steps == stats::g_state.steps);      // counters up to the end
    assert(std::fseek(f, 0, SEEK_END) == 0 && static_cast<size_t>(std::ftell(f)) == bytes && packets > 0);
    (void)std::fclose(f);
    (void)std::remove(path.c_str());
    std::printf("file: %zu packets, %zu bytes\n", packets, bytes);
}

// Storage that refuses everything (/dev/full), and a file that can not be opened: trace_finish() says so, step() goes on.
void storage_refuses() {
    for (const char* where : {"/dev/full", "/nowhere/trace.ctf"}) {
        trace::FileTraceSink sink;
        assert(sink.open(where) == (where[1] == 'd') && !sink.failed() == (where[1] == 'd'));
        const std::vector<uint8_t> data(100'000);
        sink.write(data.data(), data.size());
        sink.flush();
        assert(sink.failed());
        Config c{};
        c.trace.sink_type = TraceSinkType::File;
        c.trace.sink_target = where;
        c.trace.writer_thread = true;
        c.trace.status_period_ms = 1;
        assert(init(c));
        for (int i = 0; i < 100; ++i) (void)step();
        assert(!trace_finish(2'000));
    }
    std::puts("storage that refuses: reported");
}
}  // namespace

int main() {
    storage_stops();
    whole_file();
    storage_refuses();
    return 0;
}
