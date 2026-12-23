/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The shared UART and DMA drivers built for the A733 (E902), against a register model of DMAC0
 * and of the 8250. One scenario per run (argv[1]), because the DMA driver tests a channel once.
 * The model copies memory-to-memory descriptors itself (the self-test); UART data is played by hand.
 * Not covered: interrupt-mode receive (the plain-memory 8250 cannot drop RFL on an RBR read), and
 * anything about the real chip.
 *
 * @verifies [SPEC-E902-HAL-04] DmaController init allocate_channel handle_irq dma_self_test
 * @verifies [SPEC-E902-HAL-02] E906Uart init set_dma dma_sync write
 */
#undef NDEBUG

#include "hal/uart.hpp"
#include "hal/driver_wait.hpp"
#include "hal/timer.hpp"
#include "asp_coro.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

using abstractx::hal::E906Uart;
using abstractx::hal::UartBuffers;
using ::hal::DmaController;

alignas(64) unsigned char g_fake_dma_regs[0x800];

// SRAM A2 is 0x40000000 to the E902 and 0x00040000 on the bus; peripherals are the same on both.
static_assert(DmaController::pa(uintptr_t{0x40004000U}) == 0x00044000U);
static_assert(DmaController::pa(uintptr_t{0x40033FFFU}) == 0x00073FFFU);
static_assert(DmaController::pa(uintptr_t{0x40034000U}) == 0x40034000U);
static_assert(DmaController::pa(uintptr_t{0x02504000U}) == 0x02504000U);

// ---------------------------------------------------------------------------
// DMAC0 model
// ---------------------------------------------------------------------------
namespace {

constexpr uint32_t kMark = 0x80000000U;   // set by the model in a pending register; any driver write clears it

struct Model {
    bool clocked = true;
    bool copies = true;          // memory-to-memory descriptors are carried out
    uint16_t dead = 0;           // channels that never copy
    uint32_t line = 50;          // line raised by an enabled pending bit; 0 = none
    bool line_sticks = false;    // the line stays up after the bit is cleared
    bool timer_runs = true;
    // observed
    uint32_t copies_done = 0;
    uint32_t mem_ports_seen = 0; // bit per memory port used by a descriptor
    uint32_t pend[16] = {};      // latched bits (W1C)
} g_m;

uint64_t g_ticks = 1000;
uint64_t g_wake = 0;
uint32_t g_get_ticks_calls = 0;
int g_attached_uart = 0;
uint32_t g_attached_line = 0;
::hal::irq::Handler g_attached_fn = nullptr;

volatile uint32_t& dreg(size_t off) { return *reinterpret_cast<volatile uint32_t*>(g_fake_dma_regs + off); }
size_t chan(uint8_t ch, size_t off) { return 0x100U + ch * 0x40U + off; }
constexpr size_t kEn = 0x00, kDesc = 0x08, kCurDst = 0x14, kPkg = 0x30, kIrqEn = 0x34, kIrqPend = 0x38;

// A 32-bit DMAC address back to a host pointer: this binary's statics share their upper bits.
template <typename T>
T* host(uint32_t bus) {
    const uintptr_t high = reinterpret_cast<uintptr_t>(g_fake_dma_regs) & ~static_cast<uintptr_t>(0xFFFFFFFFU);
    return reinterpret_cast<T*>(high | bus);
}

void model_step() {
    bool level = false;
    for (uint8_t ch = 0; ch < 16; ++ch) {
        // W1C: a driver write removed the marker
        uint32_t mem = dreg(chan(ch, kIrqPend));
        if (!(mem & kMark)) {
            g_m.pend[ch] &= ~mem;
        }
        if ((dreg(chan(ch, kEn)) & 1U) && dreg(chan(ch, kDesc)) != 0) {
            const auto* lli = host<::hal::DmaLli>(dreg(chan(ch, kDesc)));
            const bool mem2mem = ((lli->cfg >> 8) & 1U) == 0 && ((lli->cfg >> 24) & 1U) == 0;
            if (mem2mem) {
                const uint32_t sp = lli->cfg & 0x3FU, dp = (lli->cfg >> 16) & 0x3FU;
                g_m.mem_ports_seen |= (1U << sp) | (1U << dp);
                if (g_m.copies && !((g_m.dead >> ch) & 1U) && sp == 0 && dp == 0) {
                    std::memcpy(host<uint8_t>(lli->dst), host<uint8_t>(lli->src), lli->len);
                    g_m.pend[ch] |= 0x7U;   // half, package and queue end all latch
                    ++g_m.copies_done;
                }
                dreg(chan(ch, kEn)) = 0;    // the queue ended (or the channel is dead): one try per enable
            }
        }
        dreg(chan(ch, kIrqPend)) = g_m.pend[ch] | kMark;
        const bool routed = (dreg(0x38) >> ch) & 1U;
        if (routed && (g_m.pend[ch] & dreg(chan(ch, kIrqEn)) & 0xFU)) level = true;
    }
    if (g_m.line != 0) {
        if (level || !g_m.line_sticks) {
            ::hal::clic::ctl(g_m.line)[0] = level ? 1 : 0;
        }
    }
}

void raise(uint8_t ch, uint32_t bits) {
    model_step();   // take in the driver's writes first
    g_m.pend[ch] |= bits;
    model_step();
}

}  // namespace

// ---------------------------------------------------------------------------
// Fakes for the target services the drivers call
// ---------------------------------------------------------------------------
namespace hal {
uint64_t Timer::get_ticks() noexcept {
    ++g_get_ticks_calls;
    if (g_m.timer_runs) g_ticks += TICKS_PER_US;
    model_step();
    return g_ticks;
}
uint64_t Timer::get_time_us() noexcept { return g_ticks / TICKS_PER_US; }
void Timer::arm_wake(uint64_t t) noexcept { g_wake = t; }
void Timer::delay_us(uint32_t us) noexcept { g_ticks += us * TICKS_PER_US; }
void Ccu::enable_module(BusModule) noexcept {}
bool soc::dma_clocked() noexcept { return g_m.clocked; }
namespace irq {
bool attach(uint32_t line, Handler fn, void*) noexcept {
    if (line == soc::kLineDmaAlt) {
        g_attached_line = line;
        g_attached_fn = fn;
    } else {
        ++g_attached_uart;
    }
    clic::enable(line);
    return true;
}
void describe(uint32_t, const char*, const volatile uint32_t*) noexcept {}
}  // namespace irq
}  // namespace hal

namespace abstractx::hal {
void platform_idle_wait() noexcept {}
}

// ---------------------------------------------------------------------------
// 8250 register block and the driver under test
// ---------------------------------------------------------------------------
namespace {

constexpr size_t kRbr = 0x00 / 4, kIer = 0x04 / 4, kIir = 0x08 / 4, kRfl = 0x84 / 4, kDmaReqEn = 0x8C / 4;

alignas(4) uint32_t regs[0x40];
// The A733 header UART's values (hal/ports.hpp): GIC 38, DMA request port 18, 64 B.
const ::hal::ports::UartPort kPort{reinterpret_cast<uintptr_t>(regs), 38, ::hal::Ccu::BusModule::Uart4, 18,
                                   {0, 0, 0}, {0, 0, 0}, 64, "uart-test"};

alignas(4) uint8_t dma_rx[UartBuffers::kDmaRingBytes];
::hal::DmaLli rx_lli[UartBuffers::kDmaNumBufs];
alignas(4) uint8_t tx_dma[UartBuffers::kTxDmaBytes];
::hal::DmaLli tx_lli;
uint8_t rx_mem[UartBuffers::kRxBytes];
uint8_t tx_mem[UartBuffers::kTxBytes];

E906Uart dut{kPort, UartBuffers{dma_rx, rx_lli, tx_dma, &tx_lli, rx_mem, tx_mem}};

bool lines_enabled() { return ::hal::clic::enabled(50) || ::hal::clic::enabled(51); }

// No channel: nothing left enabled in the DMAC, no line on, and the UART receives by interrupt.
void check_fallback() {
    CHECK(!dut.dma_active());
    CHECK(!dut.capabilities().rx_dma && !dut.capabilities().tx_dma);
    CHECK(!lines_enabled());
    for (uint8_t ch = 8; ch < 16; ++ch) {
        CHECK((dreg(chan(ch, kEn)) & 1U) == 0);
        CHECK((dreg(chan(ch, kIrqEn)) & 0xFU) == 0);
    }
    CHECK(regs[kIir] == 0x87 && regs[kDmaReqEn] == 0x00);   // FIFO on, DMA mode 0
    CHECK(regs[kIer] == (0x01 | 0x04));                     // RX data + line status interrupts
    CHECK(dut.attached());
}

// The receive path with a working channel: 100 frames of 37 bytes, 3.6 times round the 1024 B ring.
void play_receive(uint8_t ch) {
    CHECK(dut.dma_active() && dut.capabilities().rx_dma);
    CHECK(regs[kIir] == 0x8F && regs[kDmaReqEn] == 0x07);
    CHECK((dreg(chan(ch, kEn)) & 1U) == 1);
    CHECK((dreg(chan(ch, kIrqEn)) & 0xFU) == ::hal::DMA_IRQ_PKG);
    CHECK(dreg(chan(ch, kDesc)) == DmaController::pa(&rx_lli[0]));
    // source: UART4's request port, I/O mode; destination: the SRAM port, linear
    CHECK((rx_lli[0].cfg & 0x3FU) == 18 && ((rx_lli[0].cfg >> 8) & 1U) == 1);
    CHECK(((rx_lli[0].cfg >> 16) & 0x3FU) == 0 && ((rx_lli[0].cfg >> 24) & 1U) == 0);
    CHECK(rx_lli[15].p_lli_next == DmaController::pa(&rx_lli[0]));   // circular

    const uint32_t base = DmaController::pa(dma_rx);
    uint32_t written = 0;
    uint8_t next = 0, expect = 0;
    for (int f = 0; f < 100; ++f) {
        for (int i = 0; i < 37; ++i) {
            dma_rx[written % UartBuffers::kDmaRingBytes] = next++;
            ++written;
            if (written % UartBuffers::kDmaBufBytes == 0) {   // a buffer is full: package interrupt
                dreg(chan(ch, kPkg)) = written / UartBuffers::kDmaBufBytes;
                dreg(chan(ch, kCurDst)) = base + (written % UartBuffers::kDmaRingBytes);
                raise(ch, 0x3);   // half + package; only package is enabled
                CHECK(::hal::clic::pending(g_m.line));
                DmaController::handle_irq();
                model_step();
                CHECK(g_m.pend[ch] == 0);                     // acknowledged in the channel's own register
                CHECK(!::hal::clic::pending(g_m.line));
                CHECK((dreg(chan(ch, kEn)) & 1U) == 1);       // a ring keeps running
            }
        }
        dreg(chan(ch, kPkg)) = written / UartBuffers::kDmaBufBytes;
        dreg(chan(ch, kCurDst)) = base + (written % UartBuffers::kDmaRingBytes);
        regs[kRfl] = 0;
        regs[kIir] = 0x0C;   // receive timeout: end of frame
        dut.on_irq();
        regs[kIir] = 0x01;
        uint8_t buf[64];
        const size_t n = dut.read(buf);
        CHECK(n == 37);
        for (size_t i = 0; i < n; ++i) CHECK(buf[i] == expect++);
    }
    CHECK(written > 3 * UartBuffers::kDmaRingBytes);
    CHECK(dut.rx_dropped() == 0);
}

uint8_t g_tx_ch = 0;
int g_tx_chunks = 0;

// A write larger than the FIFO goes out by DMA on a second channel that passed its own test.
void play_transmit(uint8_t rx_ch, uint8_t tx_ch, bool via_alt_handler) {
    g_tx_ch = tx_ch;
    ::hal::set_driver_wait_hook(+[](uint64_t) noexcept {
        g_ticks += ::hal::Timer::TICKS_PER_US;
        const uint8_t ch = g_tx_ch;
        if (!(dreg(chan(ch, kEn)) & 1U)) return;
        // source: the SRAM port, linear; destination: UART4's request port, I/O mode
        CHECK((tx_lli.cfg & 0x3FU) == 0 && ((tx_lli.cfg >> 8) & 1U) == 0);
        CHECK(((tx_lli.cfg >> 16) & 0x3FU) == 18 && ((tx_lli.cfg >> 24) & 1U) == 1);
        CHECK(dreg(chan(ch, kDesc)) == DmaController::pa(&tx_lli));
        CHECK((dreg(chan(ch, kIrqEn)) & 0xFU) == ::hal::DMA_IRQ_QUEUE);

        raise(ch, 0x1);   // half only: latched, not enabled
        raise(12, 0x7);   // a channel nobody was given: its enable is 0
        DmaController::handle_irq();
        model_step();
        CHECK((dreg(chan(ch, kEn)) & 1U) == 1);   // not completed on a bit that is not enabled
        CHECK(g_m.pend[12] == 0x7);               // not this firmware's to acknowledge
        g_m.pend[12] = 0;

        raise(ch, 0x6);   // package + queue end
        CHECK(::hal::clic::pending(g_m.line));
        g_attached_fn(nullptr);                   // the handler attached to the second line runs the same code
        model_step();
        CHECK((dreg(chan(ch, kEn)) & 1U) == 0);   // one-shot: stopped
        CHECK(g_m.pend[ch] == 0);
        ++g_tx_chunks;
    });
    (void)via_alt_handler;
    std::array<uint8_t, 300> big{};
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i);
    CHECK(dut.write(big) == 300);
    CHECK(g_tx_chunks == 2);                      // 256 + 44
    CHECK(std::memcmp(tx_dma, big.data() + 256, 44) == 0);
    CHECK((dreg(chan(rx_ch, kEn)) & 1U) == 1);    // receive ring untouched
}

void start(uint32_t baud = 115200) {
    regs[kIir] = 0x01;
    dut.init(baud);
}

}  // namespace

int main(int argc, char** argv) {
    const char* scn = argc > 1 ? argv[1] : "";
    auto is = [&](const char* s) { return std::strcmp(scn, s) == 0; };
    ::hal::set_driver_wait_hook(+[](uint64_t) noexcept { g_ticks += ::hal::Timer::TICKS_PER_US; });

    if (is("port_default")) {
        // The A733's own port: receive by interrupt, no DMA channel tested or taken.
        ::hal::ports::UartPort port = ::hal::ports::kHeaderUart;
        port.base = reinterpret_cast<uintptr_t>(regs);
        static E906Uart own{port, UartBuffers{dma_rx, rx_lli, tx_dma, &tx_lli, rx_mem, tx_mem}};
        regs[kIir] = 0x01;
        own.init(115200);
        CHECK(!own.dma_active() && !own.capabilities().rx_dma && g_m.copies_done == 0 && !lines_enabled());
        CHECK(regs[kIir] == 0x87 && regs[kDmaReqEn] == 0x00 && regs[kIer] == (0x01 | 0x04));
        CHECK(own.set_dma(true) && own.dma_active());   // still there for a stream without pauses
    } else if (is("clocks_off")) {
        // No DMA clocks in the device tree: not one DMAC register is written, GPS by interrupt.
        g_m.clocked = false;
        std::memset(g_fake_dma_regs, 0xA5, sizeof(g_fake_dma_regs));
        start();
        CHECK(!dut.dma_active() && !lines_enabled());
        CHECK(!dut.set_dma(true));
        dut.stop();
        for (unsigned char b : g_fake_dma_regs) CHECK(b == 0xA5);
        CHECK(regs[kIir] == 0x87 && regs[kDmaReqEn] == 0x00);
        // Linux turns the clocks on later: the next request for DMA finds a working channel.
        std::memset(g_fake_dma_regs, 0, sizeof(g_fake_dma_regs));
        g_m.clocked = true;
        start();
        CHECK(dut.dma_active());
    } else if (is("ok") || is("line51")) {
        if (is("line51")) g_m.line = 51;
        start();
        CHECK(g_m.copies_done == 1 && g_m.mem_ports_seen == 1U);   // one test copy, SRAM port only
        CHECK(::hal::clic::enabled(50) && ::hal::clic::enabled(51));
        CHECK(g_attached_line == 51 && g_attached_fn != nullptr);
        CHECK((dreg(0x34) & 0xFF00U) == 0 && dreg(0x38) == 0xFF00U);   // channels 8..15: E902 only
        play_receive(8);
        play_transmit(8, 9, true);
        CHECK(g_m.copies_done == 2);                               // channel 9 was tested when first asked for
        start();                                                   // init again: no new test, same channel
        CHECK(g_m.copies_done == 2 && dut.dma_active());
        CHECK((dreg(chan(8, kEn)) & 1U) == 1);
    } else if (is("first_dead")) {
        g_m.dead = 1U << 8;                                        // channel 8 held back, as 8..10 are on the T527
        start();
        CHECK((dreg(chan(8, kEn)) & 1U) == 0 && (dreg(chan(8, kIrqEn)) & 0xFU) == 0);
        play_receive(9);
        g_m.dead = 0;
        play_transmit(9, 10, false);                               // 8 failed once: never tried again
        CHECK((dreg(chan(8, kEn)) & 1U) == 0);
    } else if (is("no_copy") || is("no_line") || is("line_sticks") || is("timer_stopped")) {
        if (is("no_copy")) g_m.copies = false;                     // the DMAC cannot reach SRAM A2
        if (is("no_line")) g_m.line = 0;                           // data arrives, no interrupt line
        if (is("line_sticks")) g_m.line_sticks = true;             // the line would be taken for ever
        if (is("timer_stopped")) { g_m.copies = false; g_m.timer_runs = false; }
        const uint64_t t0 = g_ticks;
        const uint32_t c0 = g_get_ticks_calls;
        start();
        if (is("line_sticks")) ::hal::clic::ctl(50)[0] = 0;        // (model state; the line was never enabled)
        check_fallback();
        CHECK(g_m.mem_ports_seen == 1U);                           // the DRAM port is never tried
        // every channel tried once, each within its bound; a stopped timer ends on the poll count
        CHECK(g_ticks - t0 < 8ULL * 700 * ::hal::Timer::TICKS_PER_US);
        CHECK(g_get_ticks_calls - c0 < 8U * 2U * 2100U);
        const uint32_t c1 = g_get_ticks_calls;
        CHECK(!dut.set_dma(true));                                 // failed channels are not tried again
        CHECK(g_get_ticks_calls == c1);
        check_fallback();
    } else {
        std::fprintf(stderr, "unknown scenario '%s'\n", scn);
        return 2;
    }
    std::printf("test_e902_uart_dma %s: ok\n", scn);
    return 0;
}
