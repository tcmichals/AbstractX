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
  message box, RPMsg, trace, UART and I2C sources in `targets/allwinner_e906` are compiled for this core, never
  copied, and their `[SPEC-E906-*]` requirements hold here. What differs between the chips is in
  `targets/allwinner_e906/include/hal/soc.hpp`. This directory holds only what cannot be shared: startup and
  trap entry (register file), atomics, linker script, SPI, port table.
* **Atomics**: the compiler calls `__atomic_*`; `src/atomics.c` implements them for 1, 2 and 4 bytes with
  interrupts masked. That is atomic on this single core, never against Linux: memory shared with Linux uses
  plain aligned loads and stores plus fences.
* **Not used**: `mcountinhibit` and `mcounteren`, which the open E902 core source does not have, and the optional
  instruction cache (`mhcr` bit 0, off after reset; speed only). There is no data cache. In CLIC mode `mip` reads 0,
  so startup has nothing to clear.
* **Method**: `Analysis`
* **Verified by**: `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e902/bsp/startup.S`, `targets/allwinner_e902/src/atomics.c`, `targets/allwinner_e902/src/crash.cpp`

### `[SPEC-E902-MEM-01]` Memory map
* **Requirement**: SRAM A2, as the E902 sees it (host address = E902 address - `0x40000000` + `0x40000`):

  | E902 | Host | Size | Use |
  |---|---|---|---|
  | `0x40000000` | `0x00040000` | 16 KB | never used: the E902 does not run code there (board, 2026-11-10) |
  | `0x40004000` | `0x00044000` | 128 KB | firmware, data, stack, trace0 |
  | `0x40024000` | `0x00064000` | 64 KB | Linux RPMsg pool (vrings, buffers) |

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
* **Requirement**: as a check, the firmware sets a cleared enable bit again on each loop pass and counts it
  (`hal::drdy_rearms()`). The count must stay 0.
* **Verified by**: `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e906/src/gpio_irq.cpp`, `targets/allwinner_e902/src/io_processor.cpp`

### `[SPEC-E902-HAL-01]` SPI, single and dual
* **Requirement**: one driver for two controllers.

  | Port | Controller | Device | Chip select |
  |---|---|---|---|
  | 0 and 1 | S_SPI0 `0x07092000` | IMU | GPIO PB4, active low |
  | 2 | SPI2 `0x02542000` | FPGA | controller CS0 |

  1. A transfer is cut into bursts of at most 64 bytes (the FIFO), chip select held, one interrupt per
     burst, so it can neither overrun nor underrun whatever the interrupt latency is.
  2. `SpiLanes::Dual` sets `SPI_BCC` bit 28 (Linux `SUN6I_BURST_CTL_CNT_DRM`). Dual is half duplex, one
     direction per segment: the caller sends a single- or dual-lane command, then reads. Only port 2 has it.
  3. The bus clock is the module clock Linux set in the overlay (10 MHz). `init()` does not change it, and a
     device that asks for more runs at 10 MHz.
  4. A segment not finished 5 ms + 8 us per byte after its start ends the transaction with `Timeout`, resets the FIFOs and releases CS.
  5. The I/O engine and coroutines share port 0: a busy bus drops an engine transfer (counted) and delays a
     coroutine's.
* **Known risk**: PB4 shares the port B data register with Linux, which has no set/clear registers. Both sides
  read-modify-write it. No Linux driver may drive another port B GPIO while this firmware runs.
* **Assumption**: the A733 controller has the register layout of the A523 (`spi-sun6i.c`); not checked on silicon.
* **Verified by**: `host-tests`
* **Not implemented yet**: DMA (at 10 MHz one interrupt per 64 bytes is one per 51 us single, 26 us dual)
* **Implementation Target**: `targets/allwinner_e902/src/spi.cpp`

### `[SPEC-E902-HAL-02]` UART4 (GPS)
* **Requirement**: the E906 UART driver on UART4 `0x02504000`, 8N1, 24 MHz input clock. This target hands out
  no DMA channel, so the driver receives by interrupt (FIFO half full, or idle for 4 characters) into the same
  receive ring its DMA path uses.
* **Verified by**: `e902-build-layout`
* **Not implemented yet**: DMA
* **Implementation Target**: `targets/allwinner_e906/src/uart.cpp`, `targets/allwinner_e902/src/ports.cpp`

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
* **Constraint**: the bus recovery drives PJ22 and PJ23 through port J's data register, which has no set/clear.
  No Linux driver may drive a port J GPIO while this firmware runs.
* **Verified by**: `host-tests` (`sim/test_e906_twi.cpp`, built for both chips), `e902-build-layout`
* **Implementation Target**: `targets/allwinner_e906/src/i2c.cpp`, `targets/allwinner_e906/include/hal/engine_i2c.hpp`, `targets/allwinner_e902/src/ports.cpp`
