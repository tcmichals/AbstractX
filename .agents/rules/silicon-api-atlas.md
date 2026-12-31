# Rule: AbstractX Multi-Target Silicon & API Atlas (Zero-Lookup Reference)

This rule provides an instant, authoritative reference for the AbstractX C++20 core API and the hardware memory maps, registers, clocks, pinmuxes, and IRQ vectors across all supported silicon platforms. AI agents MUST use these pre-compiled constants directly without performing repetitive search commands.

---

## 1. AbstractX C++20 Core API Reference

| API Primitive | Signature / Usage | Role & Behavioral Contract |
| :--- | :--- | :--- |
| `abstractx::init(config)` | `bool init(const Config& config = {}) noexcept` | Initializes platform clocks, pinmux, and dispatcher. Called once at boot. |
| `abstractx::step()` | `uint64_t step() noexcept` | Paces the event loop: drains `Dispatcher::process()`, steps reactors, flushes trace; returns next deadline (`kNow`, us, or `kNever`). Sole caller of `.resume()`. |
| `abstractx::step_async()` | `co_await abstractx::step_async()` | Cooperatively yields execution back to the event loop. |
| `abstractx::spawn(coro)` | `bool spawn(coro::Task<void> task) noexcept`<br/>`bool spawn(coro::Task<void> task, const char* name) noexcept` | Spawns a cooperative coroutine task into the active execution pool; returns `false` when full. |
| `AsyncQueue<T, N>` | `co_await q.pop()`, `q.try_pop(out)`<br/>`co_await q.push(val)`, `q.try_push(val)` | Zero-heap lock-free cooperative SPSC channel. Embedded static buffer. |
| `DomainDispatcher` | `DomainDispatcher::isr_post_resume(h)` | Lock-free ISR-safe handoff queue (< 100 ns). Pushes handle from interrupt to main loop. |
| `ITraceTransport` | `acquire(max_bytes)`, `commit(buf, used)` | Zero-copy barectf binary CTF trace packet emission over platform egress. |

---

## 2. Allwinner T527 / A527 XuanTie E906 Co-Processor

*(For Allwinner A733 / Cubie A7Z XuanTie E902: RV32EC, no A-ext, no FPU, 128 KB SRAM — see `targets/allwinner_e902/SPECIFICATION.md`.)*

* **Core**: XuanTie E906 (RV32IMAFCX, single-precision FPU, up to 200 MHz, M & U modes, no MMU).
* **Interrupt Controller**: T-Head CLIC at **`0xE0800000`** (per-irq ctrl at `+0x1000 + 4*irq`). Line 7 = Timer, Line 17 = MSGBOX.

### Memory Windows (Linux Host PA vs. E906 Core DA)
| Region Name | E906 Core DA | Host PA | Size | Invariant / Purpose |
| :--- | :--- | :--- | :--- | :--- |
| **SRAM Space 0** (`r_sram`) | `0x3FFC0000` | `0x07280000` | 256 KB | Vectors, code, data, bss, stack in the first 192 KB (`SRAM_FAST`); shared tail `0x3FFF0000` (64 KB): ping channel, DRAM-SPSC control, crash dump. 0 DDR ([SPEC-E906-MEM-01]). |
| **SRAM Space 1** (`r_sram1`) | `0x40000000` | `0x072C0000` | 256 KB | Lower 128 KB: resource table, trace0, cold code (`.text_cold`), NOLOAD buffers (`.sram_c`). Upper 128 KB (`0x40020000`): Linux RPMsg pool (vrings, buffers); firmware places nothing there. |
| **Cadence HiFi4 DSP RAM** | `0x00020000` | `0x00020000` | 128 KB | Quarantined MicroPython GC heap (`gc_init`). |
| **CFG Control Block** | `0x07130000` | `0x07130000` | 4 KB | `0x0204` (`STA_ADD_REG`), `0x0248` (`WORK_MODE_REG`). |

### Peripheral Base Addresses, Clocks & Pinmux
Drivers take these from `targets/allwinner_e906/include/hal/ports.hpp` ([SPEC-HAL-15]); that file and `targets/allwinner_e906/SPECIFICATION.md` win over this table.

| Subsystem | Base Address | Clock Control (CCU / PRCM) | Pinmux Configuration (PIO Base: `0x02000000`) |
| :--- | :--- | :--- | :--- |
| **UART3** (GPS, 8250) | `0x02500C00`, GIC 37 (CLIC 90), DRQ 17 | `CCU_UART_BGR_REG` (`0x0200190C`):<br/>Reset: `1 << 19`, Gate: `1 << 3` | `PI_CFG1` (`0x02000184`): PI11 (TX) & PI12 (RX) = Mux 2.<br/>`PI_PULL0` (`0x020001A4`): pull-up PI12. Header: Pins 16, 31. UART2 (PB0/PB1) is **not connected** on the Cubie A5E. |
| **TWI1 / I2C1** (Compass) | `0x02502400`, GIC 43 (CLIC 91, shared with TWI0) | `CCU_TWI_BGR_REG` (`0x0200191C`):<br/>Reset: `1 << 17`, Gate: `1 << 1` | `PB_CFG0`: PB4 (SCL) & PB5 (SDA) = Mux 2.<br/>Header: Pin 5 (SCL), Pin 3 (SDA). |
| **SPI1** (High-Speed) | `0x04026000` | `CCU_SPI_BGR_REG` (`0x0200196C`) | Port B: PB11..PB14 ([SPEC-E906-HAL-03]). The header routes only SPI1; SPI0 (Port C) is not routed. |
| **MSGBOX** (Doorbell) | `0x03003000` | Bank 0 (Host), Bank 1 (E906). FIFO 1. | Inter-core mailbox kicks over Channel 1 (Linux channel 9). |

### VirtIO RPMsg Endpoints
* **1024 (`abstractx-tlp`)**: 64-byte TLPs batched up to 7 per 512B frame (`asp_tlp64_t`).
* **1025 (`abstractx-trace`)**: Zero-copy binary barectf CTF 1.8 trace frames (up to 496 B).
* **1026 (`abstractx-repl`)**: MicroPython interactive REPL text streams (`>>> `).
* **RemoteProc `trace0` (`0x4000008C` in Space 1 after the resource table, 1 KB; measured in `e906_repl_app` 2026-11-06)**: Strictly liveness (`[E906] Online`) and crash autopsies (`hal_crash_dispatcher`). Zero general printf.

---

## 3. Raspberry Pi Pico 2 / Pico 2 W (RP2350)

* **Architecture**: Dual ARM Cortex-M33 @ 150 MHz + Hardware Single-Precision FPU + PIO state machines.
* **Build options** ([SPEC-PICO-CFG-01]): `PICO_BOARD` (`pico2`, `pico2_w`) and `ABSTRACTX_PICO_WIFI` (default: on for `pico2_w`); presets `pico2w`, `pico2w-nowifi`, `pico2`.
* **Core Allocation** (Wi-Fi on, [SPEC-PICO-CORE-01]; `targets/pico2w_rp2350/SPECIFICATION.md` wins over this list):
  * **Core 1**: all of AbstractX (application, coroutines, `abstractx::step()`, drivers, their DMA and IRQs).
  * **Core 0**: only Wi-Fi (CYW43, lwIP, UDP send of trace and telemetry).
* **Core Allocation** (Wi-Fi off): the application on Core 0, Core 1 free; no CYW43 or lwIP linked.
* **Peripherals & Drivers**:
  * PIO SPI0 / SPI1 auto-DMA ring buffers.
  * Hardware Spinlocks (SIO `SPINLOCK0`..`SPINLOCK31`) for zero-wait cross-core doorbells.
  * Static Scratchpad RAM (`0x20080000`) for lock-free SPSC inter-core queues.

---

## 4. Espressif ESP32-P4

* **Architecture**: Dual RISC-V RV32IMAFC @ 400 MHz + Single-Precision FPU + GDMA + AI extensions.
* **Core Allocation**:
  * **Core 1**: Real-time C++20 coroutines and flight control loop.
  * **Core 0**: General DMA (GDMA), crypto hardware accelerator, and Wi-Fi 6 / Bluetooth 5 companion.
* **Peripherals & Drivers**:
  * High-speed SPI, HP-I2C, HP-UART using GDMA link lists.
  * Internal L2 Scratchpad Memory (Zero-wait-state SRAM) for SPSC queues and coroutine pools.

---

## 5. QMTECH / Gowin / Zynq FPGA (Hardware X-Fabric)
* **Which FPGA uses what** (owner decision 2026-11-11, flight `[SPEC-FLIGHT-08]`): the rest of this section is the QMTech Zynq-7020 fabric (pio2, AXI4-Lite). Gowin parts (Tang Nano 9K / 20K) and any other non-Zynq FPGA use the Wishbone framework in [abstractx-fpga](https://github.com/tcmichals/abstractx-fpga) (TLP router, `asp_wishbone_master`, fixed-function cores, SPI front end); its register maps are there.

* **Switch Fabric**: `asp_router.sv` — Full 64-byte TLP crossbar switch routing frames across CPU bus and DIO lines.
* **Bus Interfaces**:
  * **Data Plane**: AXI-Stream (`tdata[63:0]`, `tvalid`, `tready`, `tlast`).
  * **Control Plane**: AXI4-Lite (control TLPs -> `asp_tlp_axil_master` -> `axil_crossbar`; system registers `0x400000xx`, PIO tile `0x400007xx`-`0x400008xx`, else DECERR). No Wishbone in this fabric since 2026-11-05 (the non-Zynq abstractx-fpga fabric is Wishbone).
  * **TLP Framing**: Strict 64-byte framing (`asp_tlp64_t`, `alignas(64)`), exactly 40-byte payload. Header and register values little-endian; sensor / stream data in the sensor's own byte order, PIO FIFO words MSB first (`TLP_BUS_SPECIFICATION.md` §1.0, [SPEC-TLP-01]).
