# AbstractX XuanTie E902 Target Specification (`targets/allwinner_e902`)

Allwinner A733 co-processor, Radxa Cubie A7Z v2. Loaded by Linux remoteproc.

Pins, clocks and resets are **not** set by this firmware. The remoteproc node of the cubie-a5e overlay
`project-cubie-a5e/dts-overlay/allwinner/cubie-a7z-flight-e902.dtso` holds them while it runs, and that
file is their only source. Register facts come from cubie-a5e and its kernel tree.

**Status: built and host-tested only. Nothing in this target has run on a board.**

---

### `[SPEC-E902-ARCH-01]` Core and shared code
* **Requirement**: RV32EMC, 16 integer registers, no FPU, no A extension, 200 MHz, machine mode. Built with
  `-march=rv32emc_zicsr_zifencei -mabi=ilp32e`.
* **Requirement**: this target follows the E906. The platform, idle, timer, interrupt dispatch, GPIO edge,
  message box, RPMsg, trace, UART, DMA and I2C sources in `targets/allwinner_e906` are compiled for this core, never
  copied, and their `[SPEC-E906-*]` requirements hold here. What differs between the chips is in
  `targets/allwinner_e906/include/hal/soc.hpp`. This directory holds only what cannot be shared: startup and
  trap entry (register file), atomics, linker script, SPI, port table.
* **Atomics**: the compiler calls `__atomic_*`; `src/atomics.c` implements them for 1, 2 and 4 bytes with
  interrupts masked. That is atomic on this single core, never against Linux: memory shared with Linux uses
  plain aligned loads and stores plus fences.
* **memcpy and memset**: `src/mem.c`, by 32-bit words where both sides allow it; the C library's copy byte by byte, and
  every sample is copied several times (`inav_e902` at 4 kHz: 36 % busy before, 22 % after, Cubie A7Z 2026-12-23).
* **Not used**: `mcountinhibit` and `mcounteren`, which the open E902 core source does not have. This chip has no
  cache: `mhcr` stays 0 after writing bit 0 and `mcor` traps (Cubie A7Z, 2026-12-23). In CLIC mode `mip` reads 0,
  so startup has nothing to clear.
* **Method**: `Analysis`
* **Verified by**: `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e902/bsp/startup.S`, `targets/allwinner_e902/src/atomics.c`, `targets/allwinner_e902/src/mem.c`, `targets/allwinner_e902/src/crash.cpp`

### `[SPEC-E902-MEM-01]` Memory map
* **Requirement**: SRAM A2, as the E902 sees it (host address = E902 address - `0x40000000` + `0x40000`):

  | E902 | Host | Size | Use |
  |---|---|---|---|
  | `0x40000000` | `0x00040000` | 16 KB | never used: the E902 does not run code there (board, 2026-11-10) |
  | `0x40004000` | `0x00044000` | 128 KB | firmware, data, stack, trace0 |
  | `0x40024000` | `0x00064000` | 56 KB | Linux RPMsg pool (vrings, buffers; the first 32 KB are used) |
  | `0x40032000` | `0x00072000` | 8 KB | flight data for Linux ([SPEC-SHM-01]); an older overlay counts it to the pool, which does no harm |

  Every load segment and the stack must fit the 128 KB window; the build fails otherwise. No heap.
  **No DRAM is used at all**, for the firmware or for RPMsg, so there is no cache maintenance on either side.
  The overlay must reserve the pool at `0x64000`: with an overlay that reserves `0x54000`, Linux would write
  into the upper half of the firmware window.
* **Verified by**: `e902-build-layout`, `host-tests`
* **Implementation Target**: `targets/allwinner_e902/bsp/e902_sram.ld`, `tools/check_e906_layout.py`

### `[SPEC-E902-IRQ-01]` Interrupt lines
* **Requirement**: the same T-Head CLIC, dispatcher, core timer and `wfi` idle as the E906
  (`[SPEC-E906-IRQ-01]` to `[SPEC-E906-IRQ-06]`). Nothing is polled; a deadline is served by a timer wake.
* **Requirement (timer clock)**: `mtime` counts `RISCV_24M_CLK_REG` (`0x07010210`), off after reset and, despite its
  name, fed by the **26 MHz** crystal. Linux remoteproc must hold it (overlay clock `timer`); without it `mtime`
  stands still and the first delay never ends. `soc::kTimerMHz` is 26 here, 24 on the T527.
* **Lines** (A733 user manual table 12-2; none measured on a board):

  | Source | GIC | Line | Route |
  |---|---|---|---|
  | Core timer | - | 7 | direct, as on the E906 |
  | Port M (data ready, PM3) | - | 28 | direct (`GPIOM_NS`) |
  | S_SPI (IMU) | - | 38 | direct |
  | Message box | - | 39 | direct (`CPUS_MBOX_READ`) |
  | DMAC0, channels 8-15 | - | 50, 51 | direct (`DMAC0_CPUS_NS`, `DMAC0_CPUS_S`), [SPEC-E902-HAL-04] |
  | UART4 (GPS) | 38 | 54 | `INTC_CONFIG_REG0` bit 6 |
  | TWI7 (compass) | 50 | 56 | `INTC_CONFIG_REG0` bit 18 |
  | SPI2 (FPGA) | 58 | 57 | `INTC_CONFIG_REG0` bit 26 |

  The router is at `0x02056010`; GIC IRQ `g` is bit `(g-32) % 32` and arrives on line `54 + (g-32)/8`.
* **From the vendor device tree**: UART4 = GIC 38, TWI7 = GIC 50.
* **From the E902 user manual**: CLIC `0xE0800000` (fixed in hardware), `mtimecmp` `0xE0004000`, `mtime` `0xE000BFF8`.
* **Inferred**: only the bit order inside a router byte. `e902_bringup_app` counts every line and prints the core
  cycles per timer second: about 200000 kcycles if the crystal is 26 MHz.
* **Verified by**: `host-tests` (`sim/test_e906_timer_irq.cpp`, built for both chips), `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e906/include/hal/soc.hpp`, `targets/allwinner_e906/include/hal/clic.hpp`, `targets/allwinner_e906/include/hal/timer.hpp`

### `[SPEC-E902-IRQ-02]` Data-ready edge on PM3
* **Requirement**: PM3 (pin number 387) is an edge interrupt through `hal::gpio_irq` ([SPEC-E906-IRQ-07]); the
  handler starts the IMU read. R_PIO keeps the older bank layout: mux at `+0x30 * bank`, edge registers at
  `+0x200 + 0x20 * bank`, port M = bank 1.
* **Requirement**: Linux must not take port M interrupts. Mainline `pinctrl-sunxi.c` acknowledges and masks every
  edge nobody in Linux requested, so each data-ready pulse would be cleared or switched off under the firmware.
  The cubie-linux A7A branch keeps a bank's interrupt off in Linux until a Linux driver requests a pin of that
  bank. Do not run this firmware on a kernel without that change.
* **Requirement**: `arm()` samples the bank's pins at 24 MHz (`PM_INT_DEB` bit 0 = 1, prescale 0). The reset value
  samples at 32 kHz, every 30 us, and the IMU's data-ready pulse is 8 us: on the A7Z (2026-12-23) the pin had 1,008
  pulses per second and the interrupt saw none.
* **Requirement**: the first `arm()` of a program switches off every pin of port M and clears their edges. The port has
  one interrupt line, and remoteproc resets neither the port nor the IMU: a pin left on by the program before keeps
  pulsing, nobody clears it, and the new program never leaves the interrupt. On the A7Z (2026-12-30) `fpga_link_app`,
  which uses PM4 only, hung in its start after a program that had used PM3.
* **Requirement**: as a check, the firmware sets a cleared enable bit again on each loop pass and counts it
  (`hal::drdy_rearms()`). The count must stay 0.
* **Verified by**: `host-tests` (`sim/test_e902_gpio_irq.cpp`), `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e906/src/gpio_irq.cpp`, `targets/allwinner_e902/src/io_processor.cpp`

### `[SPEC-E902-HAL-01]` SPI, single and dual
* **Requirement**: one driver for two controllers.

  | Port | Controller | Device | Chip select |
  |---|---|---|---|
  | 0 and 1 | S_SPI0 `0x07092000` | IMU | GPIO PB4, active low |
  | 2 | SPI2 `0x02542000` | FPGA | controller CS0 |

  1. Writes and single-lane reads are cut into bursts of at most 64 bytes (the FIFO), chip select held, one
     interrupt per burst, so they can neither overrun nor underrun whatever the interrupt latency is.
     A dual read is **one burst of any length**: over 64 bytes the driver empties the FIFO while the burst runs, at
     half full (12 us before it is full at 10 MHz). With a pause inside a 65-byte read, 30 % of the packets lost the
     first bit pair after the pause (bench, 2026-12-24; likely both ends driving IO0 in the pause). In one burst:
     40,000 packets, none damaged.
  2. `SpiLanes::Dual` sets `SPI_BCC` bit 28 (Linux `SUN6I_BURST_CTL_CNT_DRM`). Dual is half duplex, one
     direction per segment: the caller sends a single- or dual-lane command, then reads. Only port 2 has it.
  3. The bus clock is the module clock Linux set in the overlay (10 MHz). `init()` does not change it, and a
     device that asks for more runs at 10 MHz.
  4. A segment not finished 5 ms + 8 us per byte after its start ends the transaction with `Timeout` and releases CS.
     The controller gets a soft reset (`SPI_GCR` bit 31) and its setup again: while `XCH` is set it ignores
     writes to its control and count registers, and only a soft reset clears `XCH` (A733 user manual 18.8.8).
  5. The I/O engine and coroutines share port 0: a busy bus drops an engine transfer (counted) and delays a
     coroutine's.
  6. After a FIFO reset the driver waits until the reset bits in `SPI_FCR` read 0 before it writes a byte
     (they clear "when completing reset operation"). Both waits are bounded at 20 us; a FIFO reset
     that does not end sends nothing and ends the transfer with `Timeout`.
  7. A phase with `has_cmd` sends a single-lane command byte before its dual data, with one interrupt at the end. A read is one burst: `SPI_BCC` bits
     23:0 = 1 and bit 28. For a write the A733 does not do that (bench, 2026-12-24: the FPGA saw no write command, and counted no error), so the
     command is a burst of its own, polled for under 1 us, and the data (at most 64 bytes) follows. The FIFO is filled and emptied 4 bytes at a time.
     A read of 65 bytes gives one interrupt more, at 32 bytes.
* **Known risk**: PB4 shares the port B data register with Linux, and both sides read-modify-write it. No
  Linux driver may drive another port B GPIO while this firmware runs. The A733 manual lists `PB_DAT_SET`
  (`0x0114`) and `PB_DAT_CLR` (`0x0118`), which would remove the risk on this side; the firmware does not
  use them yet (not checked on a board). An earlier version of this text said they do not exist.
* **Register layout**: checked against the A733 user manual, 18.8. On a Cubie A7Z (2026-12-23) both
  ports completed every single-lane and dual-read transfer for 230 s. SPI2 with a Tang Nano 20K, 2026-12-24, 10 MHz:
  20,001 write and read-back round trips, twice, no error.
* **Verified by**: `host-tests`
* **Buffer sizes** (A733 user manual V1.00, 18.8.1 and `SPI_FSR`): transmit 64-byte FIFO plus a 4-byte buffer; receive
  64-byte FIFO plus a 128-byte buffer, so up to 192 received bytes can wait. The driver uses 64 both ways: a
  single-lane read also sends 64 fill bytes. Whether a dual read could leave the second 128 bytes to that buffer was not tried.
* **No DMA, on purpose**: the IMU burst (15 bytes) and one TLP (64 bytes) fit the FIFO, so DMA saves little. For longer
  transfers it is not implemented (at 10 MHz one interrupt per 64 bytes is one per 51 us single, 26 us dual).
* **Implementation Target**: `targets/allwinner_e902/src/spi.cpp`

### `[SPEC-E902-FPGA-01]` Packet link to the FPGA
* **Requirement**: `hal::FpgaLink` owns SPI2 and empties the FPGA's queue as `abstractx-fpga` [SPEC-TLP-INT-01] says: after its start, each send request,
  `INT_REQ` edge or `poll_status()` it reads the FPGA's status (`0xA0`); the TLPs waiting are read first (`0xA2`); a TLP is sent (`0xA1`)
  only when the status says ready. Without this check 186 of 216 overlapping reads were lost on the bench (2026-12-24); with it, none that reached the FPGA. `INT_REQ` is PM4, header pin 37, rising edge.
* **Requirement**: the command byte is single lane, the rest dual. The first byte of a read is a dummy byte (`abstractx-fpga` `[SPEC-TLP-TURN-01]`),
  so the two ends never drive IO0 together. In a read the SPI2 interrupt must be served within 12.8 us of the FIFO being half full. CRC32 is little-endian at bytes 60 to 63; a bad packet is counted and dropped.
* **Requirement**: the rules between the two chips are `abstractx-fpga` [SPEC-TLP-LINK-01], [SPEC-TLP-DSPI-01] and [SPEC-TLP-TIME-01]; this driver keeps them.
* **Requirement**: the SPI interrupt runs the link: the end of one transfer starts the next. Only a TLP that arrived wakes the coroutine `run()`, which
  checks its CRC and passes it on. Up to 8 can wait for `run()`; more stay in the FPGA.
* **Rationale**: with a coroutine for every transfer, one write and read-back took 459 us and 15 SPI interrupts, and the E902 was 89 % busy with it
  (`tools/profile_report.py`, Cubie A7Z, 2026-12-24). Now it takes 230 us and 8 interrupts, 80 % busy; about 90 us of it is SCLK.
* **Requirement**: with no valid status three times running, the TLPs still to be sent are dropped and counted (`not_sent`), and the link looks again
  every 10 ms: an answer may be waiting with `INT_REQ` already high. A wake-up that does not fit in the queue of coroutines is repeated by `service()`.
* **Requirement**: applications share it: one link object, `send()` from tasks, or `tx_ring()` for TLPs from Linux.
* **Verified by**: `host-tests` (`sim/test_fpga_link_wire.cpp`: frame bytes; `sim/test_e902_fpga_cosim.cpp`: this code and `spi.cpp` against the FPGA's RTL at the pins, skipped without `abstractx-fpga`), `e902-build-layout`. On a Cubie A7Z, 2026-12-24: [SPEC-E902-APP-02].
* **Implementation Target**: `targets/allwinner_e902/include/hal/fpga_link.hpp`, `targets/allwinner_e902/include/hal/fpga_wire.hpp`

### `[SPEC-E902-HAL-02]` UART4 (GPS)
* **Requirement**: the E906 UART driver on UART4 `0x02504000`, 8N1, 24 MHz input clock, DMA request port 18
  (A733 user manual table 13-2), DMA request enable at `+0x8C` (18.10.9.17; `+0xB4` on the T527).
* **Requirement (receive by interrupt)**: the driver receives by interrupt (FIFO half full, or idle for 4
  characters) into the receive ring, and sends from its transmit ring. This is the port's default.
* **Why not DMA**: the DMAC writes to SRAM only in full 64-byte packages, the size of a ring buffer, and keeps the
  rest inside. Measured on the A7Z (2026-12-23): the UART's FIFO was empty, and a u-blox answer of 10 bytes
  reached SRAM only when later data filled the package, 0.5 to 1.6 s later. The UART's DMA timeout bit (`+0x8C`
  bit 2) does not change that. The T527 writes the last bytes at the end of a frame.
* **Requirement (DMA on request)**: `set_dma(true)` receives by circular DMA as on the E906 ([SPEC-E906-HAL-02])
  when [SPEC-E902-HAL-04] hands out a channel. It suits a stream that never pauses. A write larger than the FIFO
  is then sent by DMA.
* **Requirement (FIFO)**: the port table gives 64 B. The manual gives UART1-6 256 B (section 18.10.1); 64 is
  safe for sending whichever is true, and the DMA path waits for the receive level to fall below half of the
  port table's value, which is below the trigger level in both cases.
* **Verified by**: `host-tests` (`sim/test_e902_uart_dma.cpp`), `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e906/src/uart.cpp`, `targets/allwinner_e906/include/hal/ports.hpp`

### `[SPEC-E902-HAL-04]` DMA (DMAC0)
* **Requirement**: the E906 DMA driver ([SPEC-E906-HAL-01]) on DMAC0 `0x04601000` (A733 user manual 13.1),
  channels 8 to 15. What differs from the T527 is in `soc.hpp`:
  1. Interrupt enable and pending are one register pair per channel (`0x134 + N*0x40`, `0x138 + N*0x40`;
     bit 0 half, 1 package, 2 queue end, 3 timeout), not two shared registers.
  2. The E902 sees SRAM A2 at `0x40000000`; the DMAC needs the bus address (`- 0x3FFC0000`, so `0x40004000`
     is `0x00044000`).
  3. Interrupt lines 50 (`DMAC0_CPUS_NS`) and 51 (`DMAC0_CPUS_S`); the handler is attached to both.
  4. Channels 8 to 15 are routed to the E902 and away from Linux (`0x34` bits 8-15 cleared, `0x38` = `0xFF00`),
     the same registers as on the T527.
* **Requirement (clocks)**: Linux remoteproc holds the bus gate, MBUS gate and reset (overlay clocks `dma-bus`,
  `dma-mbus`, reset `dma`). The firmware never sets them. Before it touches the DMAC it reads the clock
  controller (`0x02002704` bits 0 and 16, `0x020025E4` bit 0); if any is off it writes no DMAC register and
  hands out no channel.
* **Requirement (self-test)**: nobody has run this DMAC from the E902, so a channel is handed out only after
  it has passed a test, once, when it is first asked for:
  1. 32 bytes are copied inside SRAM A2 on that channel, with only the queue-end interrupt enabled.
  2. Pass: the queue-end bit is pending and the bytes arrived within 500 us; line 50 or 51 is pending; and the
     line is no longer pending within 50 us of the channel's bit being cleared. Once a channel has passed,
     the line checks are left out for a later channel while a running channel holds a line pending; before
     that, a line that is already pending fails the test.
  3. A channel that fails is not tried again. Lines 50 and 51 are enabled after the first pass, never before.
  The test runs with interrupts masked. A failing channel costs up to 0.55 ms (4.4 ms once, at start, on a
  board where no channel works); a passing one has not been measured. Each wait also ends after 2000 polls,
  so a timer whose clock is off cannot hold the firmware in the test.
* **Requirement (memory port)**: the memory side of every descriptor is the SRAM port (0), which the manual
  routes over the AHB master port to SRAM and I/O (table 13-1). The DRAM port (1), which the T527 path uses,
  goes over MBUS and is never tried here: an SRAM address sent that way could land in Linux memory.
* **Rationale**: the manual does not say whether DMAC0 reaches SRAM A2, which line a channel raises, or
  whether channels are held back as 8 to 10 are on the T527. A wrong guess must cost only the DMA, not the GPS.
* **Not checked on a board**: everything in this section.
* **Verified by**: `host-tests` (`sim/test_e902_uart_dma.cpp`), `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e906/src/dma.cpp`, `targets/allwinner_e906/src/dma_selftest.cpp`, `targets/allwinner_e906/include/hal/dma.hpp`, `targets/allwinner_e906/include/hal/soc.hpp`, `targets/allwinner_e902/src/ports.cpp`

### `[SPEC-E902-IPC-01]` Message box and RPMsg
* **Requirement**: the E906 drivers ([SPEC-E906-IPC-02], [SPEC-E906-IRQ-04]). The E902 receives in
  `0x07094000` and sends to `0x03004000`, port 0 both ways; there is no DSP port. The one host window is the
  pool in SRAM A2.
* **Verified by**: `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e906/src/msgbox.cpp`, `targets/allwinner_e906/src/rpmsg.cpp`

### `[SPEC-E902-HAL-03]` TWI7 (compass)
* **Requirement**: the E906 I2C driver ([SPEC-E906-HAL-04]: interrupt per bus step, deadline, bus recovery) on
  TWI7 `0x02517000`, header pins 3 (PJ23 SDA) and 5 (PJ22 SCK), mux function 6, 24 MHz input clock. An
  application reaches it as bus 1, the header bus on the A5E too; I2C bridge requests from Linux use it.
* **Constraint**: the bus recovery drives PJ22 and PJ23 by read-modify-write of port J's data register.
  No Linux driver may drive a port J GPIO while this firmware runs. The manual lists `PJ_DAT_SET` (`0x0514`)
  and `PJ_DAT_CLR` (`0x0518`); not used yet (not checked on a board).
* **Verified by**: `host-tests` (`sim/test_e906_twi.cpp`, built for both chips), `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e906/src/i2c.cpp`, `targets/allwinner_e906/include/hal/engine_i2c.hpp`, `targets/allwinner_e902/src/ports.cpp`
