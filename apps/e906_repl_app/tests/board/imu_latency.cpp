// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @impl [SPEC-IMULAT-01] apps/imu_latency_app/SPECIFICATION.md
// imu_latency e902|ring|linux|fifo|engine|direct <1|4|8 kHz> <cpu> <seconds> [tuned]   (root; SCHED_FIFO 80)
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <dirent.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/rpmsg.h>
#include <linux/spi/spidev.h>
#include <poll.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "abstractx/abstractx.hpp"
#include "a733_regs.hpp"
#include "bus_profile.hpp"
#include "linux_io.hpp"
#include "ring.hpp"
#include "sample.hpp"

namespace {

constexpr const char* kChip = "/dev/gpiochip1";   // r_pio: PL 0..31, PM 32..
constexpr uint32_t kDrdy = 32 + 3;                // PM3
constexpr const char* kSpi = "/dev/spidev0.0";

struct Rec { uint64_t edge, read, here; };

constexpr size_t kMax = 100'000;
struct Samples {
    Rec at[kMax];
    size_t n;
    size_t size() const noexcept { return n; }
    void push_back(const Rec& r) noexcept { if (n < kMax) at[n++] = r; }
};
Samples g_samples;
double g_gap[kMax], g_core[kMax], g_here[kMax], g_sorted[kMax];

uint64_t counter() noexcept {
    uint64_t v = 0;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
    return v;
}
uint64_t mono_ns() noexcept {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1'000'000'000ULL + static_cast<uint64_t>(t.tv_nsec);
}
uint64_t to_counter(uint64_t ns) noexcept {
    const uint64_t c = counter();
    return c - (mono_ns() - ns) * imulat::kTicksPerUs / 1000U;
}

void realtime(int cpu) {
    cpu_set_t s;
    CPU_ZERO(&s);
    CPU_SET(static_cast<size_t>(cpu), &s);
    sched_setaffinity(0, sizeof(s), &s);
    const sched_param p{.sched_priority = 80};
    if (sched_setscheduler(0, SCHED_FIFO, &p) != 0) std::perror("SCHED_FIFO");
    mlockall(MCL_CURRENT | MCL_FUTURE);
}

int fail(const char* what) { std::perror(what); return 1; }

struct Path { char s[300]; };

bool rpmsg_dev(Path& out) {
    bool found = false;
    DIR* d = opendir("/sys/class/rpmsg");
    if (d == nullptr) return false;
    while (const dirent* e = readdir(d)) {
        Path p{};
        char name[32]{};
        std::snprintf(p.s, sizeof(p.s), "/sys/class/rpmsg/%s/name", e->d_name);
        const int f = open(p.s, O_RDONLY);
        if (f < 0) continue;
        if (read(f, name, sizeof(name) - 1) > 0 && std::strncmp(name, "abstractx-tlp", 13) == 0) {
            std::snprintf(out.s, sizeof(out.s), "/dev/%s", e->d_name);
            found = true;
        }
        close(f);
    }
    closedir(d);
    return found;
}

int from_e902(Samples& out, size_t want, uint64_t end) {
    Path dev{};
    bool found = rpmsg_dev(dev);
    if (!found) {
        const int c = open("/dev/rpmsg_ctrl0", O_RDWR);
        rpmsg_endpoint_info i{"abstractx-tlp", 1024, 1024};
        if (c < 0 || ioctl(c, RPMSG_CREATE_EPT_IOCTL, &i) != 0) return fail("rpmsg_ctrl0");
        close(c);
        for (int n = 0; n < 100 && !found; ++n) { usleep(10000); found = rpmsg_dev(dev); }
        usleep(100000);
    }
    const int f = open(dev.s, O_RDWR | O_NONBLOCK);
    if (f < 0) return fail(dev.s);
    uint64_t hello = 0;
    alignas(8) uint8_t b[512];
    const uint64_t skip = mono_ns() + 500'000'000ULL;
    while (out.size() < want && mono_ns() < end) {
        if (mono_ns() >= hello) { (void)!write(f, "helo", 4); hello = mono_ns() + 1'000'000'000ULL; }
        pollfd p{f, POLLIN, 0};
        poll(&p, 1, 100);
        for (ssize_t n = 0; (n = read(f, b, sizeof(b))) > 0;) {
            const uint64_t here = counter();
            if (mono_ns() < skip) continue;
            for (ssize_t o = 0; o + 64 <= n; o += 64) {
                asp_tlp64_t t;
                std::memcpy(&t, b + o, sizeof(t));
                Rec r{0, 0, here};
                std::memcpy(&r.edge, t.payload + imulat::kEdgeAt, 8);
                std::memcpy(&r.read, t.payload + imulat::kReadAt, 8);
                if (out.size() < want) out.push_back(r);
            }
        }
    }
    ioctl(f, RPMSG_DESTROY_EPT_IOCTL);
    close(f);
    return 0;
}

// @impl [SPEC-IMULAT-02] apps/imu_latency_app/SPECIFICATION.md
int from_ring(Samples& out, size_t want, uint64_t end) {
    const int f = open("/dev/mem", O_RDONLY | O_SYNC);
    if (f < 0) return fail("/dev/mem");
    void* m = mmap(nullptr, 4096, PROT_READ, MAP_SHARED, f, abstractx::target::a733::kSampleRing);
    close(f);
    if (m == MAP_FAILED) return fail("mmap");
    const auto* ring = static_cast<const imulat::Slot*>(m);
    uint32_t next = 0;
    for (uint32_t i = 0; i < imulat::kSlots; ++i) next = std::max(next, uint32_t{ring[i].seq});
    if (next == 0) { std::printf("the ring is empty\n"); return 1; }
    ++next;
    uint32_t lost = 0, torn = 0, w[imulat::kDataWords];
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    while (out.size() < want && mono_ns() < end) {
        for (;;) {
            const auto r = imulat::ring_get(ring, next, w);
            if (r == imulat::RingRead::Empty) break;
            const uint64_t here = counter();
            ++next;
            if (r == imulat::RingRead::Overrun) { ++lost; continue; }
            if (r == imulat::RingRead::Torn) { ++torn; continue; }
            Rec v{0, 0, here};
            std::memcpy(&v.edge, &w[0], 8);
            std::memcpy(&v.read, &w[2], 8);
            out.push_back(v);
        }
        t.tv_nsec += 20'000;
        if (t.tv_nsec >= 1'000'000'000) { t.tv_nsec -= 1'000'000'000; ++t.tv_sec; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr);
    }
    timespec cpu{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu);
    std::printf("  written over %u, torn %u, this thread used %.2f s of CPU\n", lost, torn,
                static_cast<double>(cpu.tv_sec) + static_cast<double>(cpu.tv_nsec) / 1e9);
    return 0;
}

bool spi_xfer(int f, const uint8_t* tx, uint8_t* rx, uint32_t n) {
    spi_ioc_transfer x{};
    x.tx_buf = reinterpret_cast<uintptr_t>(tx);
    x.rx_buf = reinterpret_cast<uintptr_t>(rx);
    x.len = n;
    x.speed_hz = 10'000'000;
    return ioctl(f, SPI_IOC_MESSAGE(1), &x) == static_cast<int>(n);
}

// Same registers as AbstractX's driver ([SPEC-IMU-01]).
bool imu_init(int f, uint8_t odr) {
    const uint8_t w[][2] = {{0x14, 0x03}, {0x63, 0x20}, {0x64, static_cast<uint8_t>(odr <= 4 ? 0x60 : 0x00)}, {0x65, 0x08},
                            {0x4F, odr}, {0x50, odr}, {0x4E, 0x0F}};
    uint8_t rx[2]{};
    const uint8_t who[2] = {0x75 | 0x80, 0};
    for (int n = 0; !spi_xfer(f, who, rx, 2) || rx[1] != 0x47; ++n) {   // 00 now and then after a pause (A7Z)
        std::printf("  WHO_AM_I %02x\n", rx[1]);
        if (n == 5) return false;
        usleep(1000);
    }
    for (const auto& r : w) {
        const uint8_t rd[2] = {static_cast<uint8_t>(r[0] | 0x80), 0};
        if (!spi_xfer(f, r, rx, 2) || !spi_xfer(f, rd, rx, 2) || rx[1] != r[1]) { std::printf("register %02x\n", r[0]); return false; }
        usleep(1000);
    }
    usleep(50000);
    return true;
}

// Port M is sampled at 32 kHz after reset and misses the 8 us pulse: PM_INT_DEB bit 0 = 24 MHz ([SPEC-E906-IRQ-07]).
bool fast_edges() {
    const int f = open("/dev/mem", O_RDWR | O_SYNC);
    if (f < 0) return false;
    void* m = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, abstractx::target::a733::kRPioPage);
    close(f);
    if (m == MAP_FAILED) return false;
    auto* r = reinterpret_cast<volatile uint32_t*>(static_cast<uint8_t*>(m) + abstractx::target::a733::kPmIntDeb);
    *r = *r | 1U;
    const bool ok = (*r & 1U) != 0;
    munmap(m, 4096);
    return ok;
}

// "tuned": the SPI and data-ready interrupts run on this core, above every other interrupt thread.
constexpr int kIrqCpu = 6;
bool g_tuned = false;

int write_text(const char* path, const char* text) {
    const int f = open(path, O_WRONLY);
    if (f < 0) return -1;
    const auto n = write(f, text, std::strlen(text));
    close(f);
    return n > 0 ? 0 : -1;
}

// Call it when the GPIO line is requested: its interrupt thread is then the newest one.
void tune_irqs() {
    if (!g_tuned) return;
    int newest = 0, moved = 0;
    const auto raise = [&](int tid) {
        const sched_param p{.sched_priority = 85};
        cpu_set_t c;
        CPU_ZERO(&c);
        CPU_SET(kIrqCpu, &c);
        if (sched_setscheduler(tid, SCHED_FIFO, &p) != 0) std::perror("interrupt thread priority");
        if (sched_setaffinity(tid, sizeof(c), &c) == 0) ++moved;
        else std::perror("interrupt thread core");
    };
    DIR* d = opendir("/proc");
    if (d == nullptr) return;
    while (const dirent* e = readdir(d)) {
        const int tid = std::atoi(e->d_name);
        if (tid <= 0) continue;
        char path[64], name[32]{};
        std::snprintf(path, sizeof(path), "/proc/%d/comm", tid);
        const int f = open(path, O_RDONLY);
        if (f < 0) continue;
        const auto n = read(f, name, sizeof(name) - 1);
        close(f);
        if (n <= 0 || std::strncmp(name, "irq/", 4) != 0) continue;
        newest = std::max(newest, tid);
        if (std::strstr(name, "spi") == nullptr) continue;
        std::snprintf(path, sizeof(path), "/proc/irq/%d/smp_affinity_list", std::atoi(name + 4));
        char cpu[8];
        std::snprintf(cpu, sizeof(cpu), "%d", kIrqCpu);
        if (write_text(path, cpu) != 0) std::perror(path);
        raise(tid);
    }
    closedir(d);
    raise(newest);
    std::printf("  tuned: %d interrupt threads on core %d\n", moved, kIrqCpu);
}

// Step times from AbstractX's own profiler ([SPEC-LINUX-PROF-01]), built with -DABX_STEP_PROFILE=1.
void show_steps() {
#if ABX_STEP_PROFILE
    using namespace abstractx::target;
    for (size_t i = 0; i < kBusPhaseName.size(); ++i) {
        const auto p = static_cast<BusPhase>(i);
        if (g_spi_profile.count(p) == 0) continue;
        std::printf("  step %-10s median %6.2f  99%% %6.2f us\n", kBusPhaseName[i],
                    static_cast<double>(g_spi_profile.at(p, 500)) / 1000.0, static_cast<double>(g_spi_profile.at(p, 990)) / 1000.0);
    }
#endif
}

int by_linux(Samples& out, size_t want, uint64_t end) {
    const int spi = open(kSpi, O_RDWR), chip = open(kChip, O_RDWR);
    if (spi < 0 || chip < 0) return fail("open");
    gpio_v2_line_request q{};
    q.offsets[0] = kDrdy;
    q.num_lines = 1;
    q.event_buffer_size = 64;
    q.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_RISING;
    if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &q) != 0) return fail("line");
    tune_irqs();
    if (!fast_edges()) return fail("PM_INT_DEB");
    const uint8_t tx[15] = {0x1D | 0x80};
    uint8_t rx[15];
    uint32_t seq = 0, skipped = 0, bad = 0;
    gpio_v2_line_event ev[64];
    pollfd p{q.fd, POLLIN, 0};
    using namespace abstractx::target;
#if ABX_STEP_PROFILE
    t_bus_profile = &g_spi_profile;
#endif
    while (out.size() < want && mono_ns() < end) {
        if (poll(&p, 1, 500) <= 0) { std::printf("no edge\n"); break; }
        bus_begin();
        const ssize_t n = read(q.fd, ev, sizeof(ev)) / static_cast<ssize_t>(sizeof(ev[0]));
        if (n <= 0) continue;
        const auto& e = ev[n - 1];   // the newest edge: the sensor holds only that sample
        if (seq != 0) skipped += e.line_seqno - seq - 1;
        seq = e.line_seqno;
        bus_edge(e.timestamp_ns);
        bus_mark(BusPhase::ReadEdge);
        bus_mark(BusPhase::Start);
        if (!spi_xfer(spi, tx, rx, sizeof(tx))) ++bad;
        bus_mark(BusPhase::Transfer);
        const uint64_t here = counter();
        out.push_back({to_counter(e.timestamp_ns), here, here});
    }
    std::printf("  edges seen but not read %u, failed reads %u\n", skipped, bad);
    return 0;
}

bool imu_write(int f, uint8_t reg, uint8_t value) {
    const uint8_t tx[2] = {reg, value};
    uint8_t rx[2];
    return spi_xfer(f, tx, rx, 2);
}

// Woken by the edge, but the samples come from the sensor's own 2 KB FIFO: a stall delays them, it loses none.
// Lost samples show as a jump of the sensor's 1 us time stamp.
int by_fifo(Samples& out, size_t want, uint64_t end, int khz) {
    constexpr size_t kPacket = 16, kMaxPackets = 8;
    const int spi = open(kSpi, O_RDWR), chip = open(kChip, O_RDWR);
    if (spi < 0 || chip < 0) return fail("open");
    // INTF_CONFIG0: count in records, big endian. FIFO_CONFIG1: accel, gyro, temperature, time stamp. FIFO_CONFIG: stream.
    if (!imu_write(spi, 0x4C, 0x70) || !imu_write(spi, 0x5F, 0x0F) || !imu_write(spi, 0x16, 0x40)) return fail("fifo");
    gpio_v2_line_request q{};
    q.offsets[0] = kDrdy;
    q.num_lines = 1;
    q.event_buffer_size = 64;
    q.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_RISING;
    if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &q) != 0) return fail("line");
    tune_irqs();
    if (!fast_edges()) return fail("PM_INT_DEB");
    (void)imu_write(spi, 0x4B, 0x02);   // SIGNAL_PATH_RESET: empty the FIFO
    const uint32_t period = 1000U / static_cast<uint32_t>(khz);
    static uint8_t tx[3 + kPacket * kMaxPackets], rx[sizeof(tx)];
    tx[0] = 0x2E | 0x80;                 // FIFO_COUNT, then FIFO_DATA in the same burst
    gpio_v2_line_event ev[64];
    pollfd p{q.fd, POLLIN, 0};
    uint64_t edge = 0;
    uint32_t lost = 0, bad = 0, most = 0;
    uint16_t last = 0;
    bool first = true;
    while (out.size() < want && mono_ns() < end) {
        if (poll(&p, 1, 2) > 0) {        // no edge in 2 ms: look anyway
            const ssize_t n = read(q.fd, ev, sizeof(ev)) / static_cast<ssize_t>(sizeof(ev[0]));
            if (n > 0) edge = to_counter(ev[n - 1].timestamp_ns);
        }
        if (edge == 0) continue;
        size_t packets = 1;              // the usual case: one short transfer
        for (;;) {
            if (!spi_xfer(spi, tx, rx, static_cast<uint32_t>(3 + kPacket * packets))) { ++bad; break; }
            const uint64_t here = counter();
            const uint32_t held = (static_cast<uint32_t>(rx[1]) << 8) | rx[2];
            most = std::max(most, held);
            const size_t got = std::min<size_t>(held, packets);
            for (size_t i = 0; i < got; ++i) {
                const uint8_t* b = rx + 3 + kPacket * i;
                if ((b[0] & 0x80U) != 0) { ++bad; continue; }
                const auto t = static_cast<uint16_t>((b[14] << 8) | b[15]);
                const uint32_t step = static_cast<uint16_t>(t - last);
                if (!first && step > period + period / 2) lost += (step + period / 2) / period - 1;
                first = false;
                last = t;
                // The newest held sample belongs to the newest edge, the others are one period older each.
                const uint64_t age = (held - 1 - i) * period * imulat::kTicksPerUs;
                out.push_back({edge - age, here, here});
            }
            if (held <= packets) break;
            packets = std::min<size_t>(held - packets, kMaxPackets);
        }
    }
    (void)imu_write(spi, 0x16, 0x00);
    std::printf("  lost by the sensor's time stamps %u, bad packets %u, most held in the sensor %u\n", lost, bad, most);
    return 0;
}

// `direct`: the sample is used on the SPI thread, in the engine's notification, not handed to this thread.
abstractx::MpscTlpRing<> g_ring;
Samples* g_direct = nullptr;
std::atomic<size_t> g_count{0};
size_t g_want = 0;

void use_on_bus_thread() {
    abstractx::Tlp64 t{};
    while (g_ring.pop(t)) {
        const uint64_t here = counter();
        if (g_direct->size() < g_want) g_direct->push_back({to_counter(t.wire.timestamp_ns), here, here});
        g_count.store(g_direct->size(), std::memory_order_release);
    }
}

int by_engine(Samples& out, size_t want, uint64_t end, bool direct) {
    auto& ring = g_ring;
    static const auto ch = imulat::channel(kDrdy, 0);
    abstractx::target::set_linux_gpiochip(kChip);
    abstractx::hal::IoProcessorSetup s{};
    s.channels = std::span<const abstractx::hal::AutoChannelConfig>(&ch, 1);
    s.ingress_rx_ring = &ring;
    if (direct) {
        g_direct = &out;
        g_want = want;
        s.on_rx_pushed = etl::delegate<void()>::create<&use_on_bus_thread>();
    }
    auto& io = abstractx::hal::get_target_io_processor();
    if (!io.configure(s) || !io.start()) return fail("engine");
    tune_irqs();
    if (!fast_edges()) return fail("PM_INT_DEB");
    abstractx::Tlp64 t{};
    while (direct && g_count.load(std::memory_order_acquire) < want && mono_ns() < end) {
        const timespec ms{0, 1'000'000};
        nanosleep(&ms, nullptr);
    }
    while (!direct && out.size() < want && mono_ns() < end) {
        io.step(100);
        while (out.size() < want && ring.pop(t)) {
            const uint64_t here = counter();
            out.push_back({to_counter(t.wire.timestamp_ns), here, here});
        }
    }
    io.stop();
    return 0;
}

void show(const char* name, std::span<double> v) {
    if (v.empty()) return;
    std::sort(v.begin(), v.end());
    std::printf("  %-28s median %7.1f  99.9%% %7.1f  max %7.1f us\n", name, v[v.size() / 2], v[v.size() * 999 / 1000], v[v.size() - 1]);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 5 && argc != 6) return 2;
    g_tuned = argc == 6 && std::strcmp(argv[5], "tuned") == 0;
    // Two realtime readers at once are not a measurement, and the board hung after such a run (2026-12-23).
    const int lock = open("/run/imu_latency.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) { std::printf("another imu_latency is running\n"); return 3; }
    const char* mode = argv[1];
    const bool e902 = std::strcmp(mode, "e902") == 0, plain = std::strcmp(mode, "linux") == 0,
               ring = std::strcmp(mode, "ring") == 0,
               fifo = std::strcmp(mode, "fifo") == 0;
    const int khz = std::atoi(argv[2]), secs = std::atoi(argv[4]);
    const uint8_t odr = khz == 8 ? 3 : khz == 4 ? 4 : 6;
    const size_t want = std::min(kMax, static_cast<size_t>(secs) * 1000U * static_cast<size_t>(khz));
    Samples& v = g_samples;
    if (!e902 && !ring) {
        const int f = open(kSpi, O_RDWR);
        if (f < 0 || !imu_init(f, odr)) return fail("imu");
        close(f);
    }
    realtime(std::atoi(argv[3]));
    const uint64_t end = mono_ns() + static_cast<uint64_t>(secs + 2) * uint64_t{1'000'000'000};
    const int rc = e902 ? from_e902(v, want, end) : ring ? from_ring(v, want, end) : plain ? by_linux(v, want, end)
                 : fifo ? by_fifo(v, want, end, khz) : by_engine(v, want, end, std::strcmp(mode, "direct") == 0);
    const sched_param p{};
    sched_setscheduler(0, SCHED_OTHER, &p);
    if (rc != 0 || v.size() < 100) { std::printf("%s: only %zu samples\n", mode, v.size()); return 1; }
    const auto us = [](uint64_t to, uint64_t from) { return static_cast<double>(static_cast<int64_t>(to - from)) / imulat::kTicksPerUs; };
    for (size_t i = 0; i < v.n; ++i) {
        if (i != 0) g_gap[i - 1] = us(v.at[i].edge, v.at[i - 1].edge);
        g_core[i] = us(v.at[i].read, v.at[i].edge);
        g_here[i] = us(v.at[i].here, v.at[i].edge);
    }
    const std::span<double> gap{g_gap, v.n - 1}, core{g_core, v.n}, here{g_here, v.n}, sorted{g_sorted, v.n - 1};
    std::copy(gap.begin(), gap.end(), sorted.begin());
    std::sort(sorted.begin(), sorted.end());
    const double period = sorted[sorted.size() / 2];
    size_t missed = 0, late = 0;
    for (const double g : gap) if (g > 1.5 * period) missed += static_cast<size_t>(g / period + 0.5) - 1;
    for (const double h : here) late += h > period;
    std::printf("%s %d kHz: %zu samples, period %.1f us, missed %zu, later than one period %zu\n", mode, khz, v.size(), period, missed, late);
    show("edge to edge", gap);
    if (e902 || ring) show("edge -> data in the E902", core);
    show("edge -> data in Linux thread", here);
    show_steps();
    return 0;
}
