# AbstractX Project Status, Roadmap & Hardware Bring-up (TODO)

This document is the authoritative roadmap and active engineering task tracker for the AbstractX framework.

---

## 🚀 Active In-Flight Roadmap (Milestone 7 Architecture)

### 0. FPGA: all-PIO, AXI-only, little-endian TLP (owner decisions 2026-11-05)
Decisions: the TLP is always little-endian (byte k at bits [8k+7:8k], fields LE); the dedicated cores and
`asp_axi_dma` / `asp_ila_trace` are removed; no Wishbone anywhere: AXI4-Lite registers + AXI-Stream data
(pio2 is already AXI-only); motor failsafe = whatever is easiest (plan: fixed gate on the motor pins);
commit, do not push. Every sim and build runs under `timeout` (60 s per sim; synthesis only with the
owner's OK).
Scope since 2026-11-11 (flight `[SPEC-FLIGHT-08]`): this section is the Zynq-7020 (pio2) fabric; the Tang Nano
and other non-Zynq FPGAs use Wishbone in abstractx-fpga (see "FPGA I/O split" below).

- [x] **A. Remove the old cores, all-PIO `asp_top`** ([SPEC-TLP-07], done 2026-11-05):
  cores and their tests deleted; router = CONTROL -> registers, every other channel -> PIO tile, egress
  grant held until accepted (old router changed `tdata` under `tvalid`: shown failing on the old code);
  shared pin map `rtl/asp_pio_pins.sv` (board ports unchanged); Zynq top gets the same PIO tile;
  Wishbone master duplicate-completion bug fixed and tested (moot once B lands).
  Top test over Dual-SPI passes (a PIO program drives motor 0 from TLPs on channel 0x40); specs,
  register parity, diagnostics and `rtl/README.md` updated; IMU PoC retired. Still open: WS2812, RC PWM
  capture and a general UART have no PIO program; Zynq host loading of `imu_spi_burst`.
- [x] **B. Wishbone -> AXI4-Lite** (owner: no Wishbone; done 2026-11-05, `rtl/asp_ctrl_plane.sv`): `asp_tlp_axil_master.sv` replaces
  `asp_wishbone_master.sv` (MemRead/MemWrite/burst -> AXI4-Lite, one completion per read held until
  accepted, SLVERR/DECERR -> error status in the completion); Forencich `axil_crossbar` (pio2
  `third_party/verilog-axi`): SYS `0x400000xx`, PIO `0x400007xx`-`0x400008xx`, else DECERR;
  `asp_sys_regs` as an AXI4-Lite slave (same map); `asp_pio_wrap` an AXI4-Lite slave serving the TLP-path
  registers and passing the rest to the tile (no `wbm2axilite`); both tops rewired; source lists.
  Tests: AXI4-Lite master (random backpressure on all channels, errors, bursts, exactly one completion),
  sys regs, pio-wrap / pio-tlp-path helpers; optional ZipCPU formal properties. Docs: AGENTS.md section 11
  ("control plane is Wishbone"), `.agents/rules/silicon-api-atlas.md`, [SPEC-TLP-05], [SPEC-TLP-07], Zynq and
  Tang specs, `rtl/README.md`, `check_register_parity.py`. Host software unchanged (same TLPs, same addresses).
- [x] **C. TLP little-endian everywhere** (done 2026-11-06; header and register values LE, sensor / stream data in sensor format, PIO FIFO words MSB first, `TLP_BUS_SPECIFICATION.md` §1.0) (EL-1027-16): RTL field positions (router channel byte, SPI
  frontend byte order, TLP master, `rtl/pio_tlp/`, `asp_axi_lite_bridge` word order), cocotb packers
  (`<` instead of `>`), `zynq_diagnostics.py`, C++ `make_mem_write` / completion payload byte order,
  `abstractx_studio.py` (drop the "try both orders" decode), `[SPEC-TLP-01]` states the byte order;
  `check_register_parity.py` gets a TLP layout check (EL-1027-21). Write B's new modules LE from the start.
- [ ] **D. Motor failsafe** (P0-01..03): fixed gate on GPIO 0..3 in the Zynq top: ARM bit + heartbeat
  watchdog in `asp_sys_regs`; disarmed or heartbeat lost -> motor pins forced low; cocotb test.
- [ ] **E0. Shrink the PIO SM (owner: do 1 and 3, 2026-11-05; paused, nothing changed yet)**: one `asp_pio_sm`
  alone, `yosys synth_gowin -nowidelut`: **4,701 LUT4**, 291 ALU, 623 DFF, 0 BSRAM, so 4 SMs ~18,800 LUT4 =
  ~91 % of the 20K (20,736). Not memory (BSRAM 46 blocks almost unused; the 8-word FIFO is 256 of the 623 DFF):
  the LUTs are 32-bit one-clock shift/rotate datapaths per SM (IN rotator, OUT/SET/side-set mask and value
  rotators, `low_mask`, ISR/OSR variable shifts). Plan, in pio2 first (spec, then cocotb + conformance suites,
  each run under a 60 s timeout): (1) GPIO width parameter (24 on Tang; only the pin datapaths shrink, ISR/OSR
  stay 32-bit; wrap at the width, bases >= width rejected); (3) TX/RX FIFOs out of flip-flops (split into a
  TX and an RX memory, one write and one read port each, LUT RAM; the pull must stay same-clock, so no
  registered-read BRAM without a head register). Measure one SM again (< 1 min) before a full fit.
  Note: new pio2 commits stay local (no push), so an AbstractX pin to them does not resolve on a clone until
  pio2 is pushed first.
- [ ] **F. Later (owner decision)**: `pio2_core` with its SPI link / Zynq adapter replaces the TLP path on
  the FPGA (pio2 `[SPEC-ICN-11]`); changes the C++ host side.

Other open work from the 2026-11-05 audit (no decision needed): manual audit review document
(`full-audit` skill: concurrency, buses, GUI, board claims, OS hosting); EL-1027-19 (Zynq test does not
drive poll/ack), -21, -22, -24..-28, -33, -34, -47, -48; `spectrace_matrix --changes` files a hunk under the
section of its first context line; `tools/gate.sh` runs neither `boundary_review.py` nor static analysis;
pio2 commit `92c34c7` (replay test, skip-is-not-pass) is local only (owner: do not push).

### 1. Unified Master Runtime API (`abstractx::`) `[SPEC-ARCH-06]`
- [x] **Declare Master Interface**: Created [`include/abstractx/abstractx.hpp`](include/abstractx/abstractx.hpp) with unified `init()`, `spawn()`, `step()`, `step_async()`, and `run()`.
- [x] **Implement Runtime Orchestrator (`src/runtime.cpp`)**:
  - [x] Implement `abstractx::init(const Config&)` to configure HAL, SPSC rings, and autonomous silicon placement.
  - [x] Implement `abstractx::spawn(Task<void>)` to queue application coroutines into the cooperative Dispatcher.
  - [x] Implement `abstractx::step()` and `abstractx::step_async()` to pump AbstractX I/O and trace dispatchers cooperatively.
  - [x] Implement `abstractx::run(Task<void>)` to execute the user application and internal service tasks to completion.
  - [x] Implement `abstractx::service_task()` to pump `io_processor`, drain CTF trace packets, and route inter-domain TLP rings.
- [x] **Runtime Verification Suite**: Created [`sim/test_abstractx_runtime.cpp`](sim/test_abstractx_runtime.cpp). Host suite is 27/27 in Debug and ASan/UBSan builds as of 2026-10-13.

### 2. `IIoProcessor` Coroutine & Init Interface Enhancement
- [x] **Update Interface (`include/abstractx/hal/io_processor.hpp`)**:
  - [x] Add `bool init(const IoProcessorSetup& setup)` taking startup channel mappings, ring pointers, and trace sink config.
  - [x] Add `Task<void> run_coroutine()` to allow the I/O processor reactor to execute cooperatively inside the main coroutine loop.
- [x] **Target Implementations**:
  - [x] Update Linux target (`targets/linux/src/io_processor.cpp`) to implement `run_coroutine()` via `epoll_reactor` awaiters.
  - [x] Update E906 target (`targets/allwinner_e906/src/io_processor.cpp`) with `init()` and cooperative coroutine execution.
  - [x] Update RP2350 target (`targets/pico2w_rp2350/src/io_processor.cpp`) with Core 0 `run_coroutine()` runner.
- [x] **One engine in core (`[SPEC-ARCH-13]`, 2026-10-28)**: `abstractx::hal::IoEngine` (`include/abstractx/hal/io_engine.hpp`) owns the TLP decode, auto channels, bus lockout, bridge slot pool and completion framing; Linux, E906 and Pico 2 W `io_processor.cpp` are now `IIoBackend`s only (`sim/test_io_engine.cpp`). Zynq stays a pass-through (engine in RTL).
- [ ] **Sunday 2026-11-01: Pico 2 W bring-up with the wired IMU** (project owner, 2026-10-31).
- [ ] AGENTS.md calls the ESP32-P4 "RV32IMAFDC", the silicon atlas says "single-precision FPU": check the datasheet and fix one.
- [ ] Port the ESP32-P4 stub to an `IIoBackend` once its SPI/GDMA driver exists.
- [ ] Async I2C on E906 (`E906I2c`) and Pico (`PicoI2c`): the engine's I2C bridge blocks in `start_transfer()` on both.

### 2a. Sensor Latency Comparison: DRDY Auto-DMA on Every Runtime (`[SPEC-E906-IRQ-07]`, `[SPEC-E906-HAL-05]`, `[SPEC-E906-BENCH-05]`)
Goal: the same ICM-42688-P work (1 kHz, DRDY-triggered read, gyro + accel) on each runtime, measured from the DRDY edge to the sample in the consumer, plus compass and GPS drained between IMU samples. Order: C++ first (MicroPython depends on it).
- [x] Measure the DRDY path on the board: IMU on SPI1 CS0, INT1 -> PI8 (pin 29) -> GIC 115 -> S_INTC REG2 bit 19 -> CLIC line 100 (2026-10-29, `14e8a0f`).
- [x] E906 bare metal + AbstractX: `hal::gpio_irq`, SPI1 auto-DMA per edge, `Icm42688p` DRDY init, bench `A`; 3 x 10000 samples, 0 drops, edge -> coroutine 31.0 us avg (`c97c331`, `docs/verification/evidence/e906_imu_drdy_baremetal.json`).
- [x] E906 FreeRTOS: lines 88/100 dispatched through `hal::irq::dispatch` ([SPEC-E906-RTOS-04], `b42eb5e`); builds, ISR path FP-free.
- [ ] Board: `bench_e906_runtime.py --imu 10000` on `e906_freertos_app`; save evidence JSON.
- [x] E906 MicroPython: `abstractx.imu_drdy_start/read_into/stop/stats` + `imu_drdy_bench.py` ([SPEC-E906-REPL-21], `7751c3f`); builds, `e906_repl_app` SRAM_FAST now 96.2 % (7.2 KB free).
- [ ] Board: run `imu_drdy_bench.py` (via `run_e906_script.py`) on `e906_repl_app`; save evidence JSON.
- [x] Linux back end: gpiochip via `set_linux_gpiochip`, `/dev/spidev<bus>.<cs>`, no silent simulation, monotonic sim stamps, `sim/test_linux_drdy_auto` ([SPEC-LINUX-GPIO-01], `ec36241`). Not tested with real libgpiod (none on the dev PC).
- [x] Pico 2 W: DRDY via `PicoGpio` callback table, `cs_pin != 0` refused ([SPEC-PICO-HAL-02], `c8b79a6`); cross-builds, no hardware run.
- [ ] ESP32-P4: no `IIoBackend` at all (spec/yaml only); needs SPI/GDMA driver first (section 2).
- [ ] Zynq transports ([SPEC-ZYNQ-07], decided 2026-10-30: FPGA is 100% PIO; mailbox / channel 0 for small messages, pio2 DMA rings for streams): UART RX/TX PIO program at 1 Mbaud with the ring flush time as idle flush (cocotb in pio2); decide pio2 [SPEC-ICN-11] AXI MCDMA vs pio2 DMA writing DDR over HP0; measure GP0 read cost on the board; endpoint mapping onto pio2 channels.
- [ ] Remove or replace the fixed-function cores in `rtl/asp_top.sv` / `top_qmtech_zynq7020.sv` (`asp_uart_core`, `asp_dshot_core`, `asp_imu_auto_dma`, `asp_neopixel_core`, `asp_pwm_decoder`) and `rtl/asp_axi_dma.sv` ([SPEC-ZYNQ-07]: 100% PIO). Ask before deleting.
- [x] Zynq spec had two `[SPEC-ZYNQ-06]`: timer is now `[SPEC-ZYNQ-08]` (2026-10-31). Open: `[SPEC-ZYNQ-08]` has no `Verified by` (needs a cocotb check of the 10 ns/cycle counter).
- [ ] Zynq: `configure()` ignores channels and `set_auto_mode` is a no-op; RTL auto-DMA CSRs must be programmed by hand. Map `AutoChannelConfig` onto the `asp_imu_auto_dma` CSRs.
- [ ] **Shared SPI bus, several DRDY channels (decided 2026-10-30: defer in the engine)**. Spec first ([SPEC-ARCH-13] 4, [SPEC-E906-HAL-05] "drop, never queue" changes for other-channel collisions). Design: when `start_transfer` is refused because the bus is busy with another engine transfer, keep the channel busy + `pending` with its edge `ts_ns`; retry pending channels on that bus from `auto_done`/`bridge_done` (after release, before `emit`), on every `on_trigger` and in `step()` (covers a bus held by a non-engine user such as the applib driver). A new edge on a pending channel supersedes it (newest ts, count overrun); an edge while its own read is in flight is still an overrun. If nothing of the engine's is in flight on that bus, drop as today (no stuck channel). Linux: one `SpiWorker` (spidev fd) per (bus, cs) instead of one per backend. E906: CS0/CS1 already per transfer; Pico: per-request CS in `PicoSpi` or keep refusing. Tests: `test_io_engine` mock bus that refuses while busy; two channels on one bus with colliding edges -> both samples delivered, ts = edge time, 1000 rounds flat; `test_linux_drdy_auto` with two CS.
- [ ] Stream each sample to Linux over RPMsg with its edge timestamp and stage timings (today `A` only reports totals); Linux records arrival p50/p99/max.
- [ ] (2026-11-06: until today AbstractX's own gpiod code was compiled out, so any AbstractX-side Linux GPIO result before `HEAD` was simulated; re-run on the board.) Linux A55 + AbstractX: bank-I GPIO edges latch `EINT_STA` but never reach Linux's GIC (kernel 7.1, `gpiomon` count 0); fix or route DRDY to another bank, then `gpiod` edge -> `spidev` with the `cubie-a5e-flight-stack-linux.dtso` overlay. Optional: plain Python (`spidev`, `gpiod`) column.
- [ ] One clock for edge -> Linux user space on every runtime: jumper DRDY to a second GPIO in another bank that Linux timestamps (needs the Linux GPIO interrupt above), or a logic analyzer on DRDY + a "done" GPIO.
- [ ] Common JSON-lines output (one schema for all runtimes) and one script that builds the tables and SVGs.
- [ ] Compass (TWI1) and GPS (UART3) as secondary streams drained between IMU samples (primary-paced pattern, AGENTS §5); check they do not disturb the IMU timing.
- [ ] Board: compass not found on TWI1 (`SCAN []`) on 2026-10-29 with both this tree and `14e8a0f`; check the GPS puck power and SDA/SCL wiring.
- [ ] DRDY period spread: 971..1012 us at 1 kHz while the handler is steady (edge -> DMA 1165..1362 cycles); IMU clock or interrupt-entry delay? (logic analyzer).
- [ ] Board-test the `A` timeout paths (no IMU, DRDY stops) ([SPEC-E906-BENCH-05]).
- [ ] Shrink `run_imu` (13 KB `.text`, mostly inlined `Report` calls).
- [x] `spi.cpp` one owner of SPI1 (FIFO paths ignored `g_spi_busy`, sync wrappers ignored a refused start, awaiter globals written before the busy check): fixed 2026-10-30, [SPEC-E906-HAL-03], `sim/test_e906_spi1_ownership` (host only; board run open).
- [ ] Board: run a FIFO SPI transfer while the DRDY channel is armed; expect `busy_drops`, no corrupt samples ([SPEC-E906-HAL-03]).
- [x] Static analysis: 16 findings not in the baseline (2026-10-30) are gone: `run_static_analysis.py` 0 new on 2026-11-06, and the full gate now runs it ([SPEC-AUDIT-17]).
- [x] Zynq UIO interrupt left masked after a burst: re-armed on the first drained `step()` ([SPEC-ZYNQ-02], 2026-10-30, host test only).
- [x] Code review 2026-10-30 (background agent, read-only): fixed 2026-10-31 (`[SPEC-ARCH-01]`, `[SPEC-ARCH-13]`, `[SPEC-LINUX-HAL-01]`, `[SPEC-LINUX-GPIO-01]`, `[SPEC-ZYNQ-02]`): Linux/Zynq `stop()` from another thread while `run()` is in `poll_events` wakes via dedicated `eventfd` and synchronizes teardown; `SpiWorker::submit` / `I2cWorker::submit` synchronize `running_` check + enqueue with `stop()`; `DMA_CFG` SETUP re-arms `init_channel()` and `configure()` checks `init_channel()` return; `Dispatcher::post` and `has_pending_resumes` always take `InterruptLock`; `LinuxIoBackend` uses `wake_eventfd_` instead of draining `rx_doorbell_`.

### 2a-bis. Full audit 2026-11-06 follow-ups (`docs/reviews/2026-11-06-full-audit.md`)
- [x] **Linux SPI/I2C invent data on a missing device and report success**: fixed 2026-11-06 (`ABSTRACTX_SIM_BUS=1` opt-in, [SPEC-LINUX-HAL-01]).
- [ ] Re-check and fix or close buses candidates 2, 4-7, 9, 10 (E906 SPI awaiter FIFO spin, Pico I2C deadline, Pico UART full queue, Linux UART RX, Linux IGpio dispatch, E906 serial_xfer, Pico SPI no-channel).
- [x] The 26 untagged FPGA requirements are declared "Not implemented yet" (FPGA paused, 2026-11-06); `audit_specs.py` exits 0. Triage them when FPGA work restarts.
- [ ] Board runs for today's changes (E906 UART deadline, SPI1 CS0-only, engine async I2C, Zynq lock / word order, little-endian SPI link).
- [x] Manual checklists gui and platforms answered (`tests/test_studio_gui_clicks.py`; `docs/reviews/2026-11-06-platforms.md`; Boost.Asio host `hosts/asio`).
- [ ] Platforms follow-ups: Zephyr and ChibiOS hosts (need their SDK + the six conformance checks on qemu or a board); Dispatcher priorities (P1-02); init levels; SPI deadlines on Pico / E906; optional: Linux drivers on Asio handlers instead of threads.

### 2a-ter. Cubie A7Z Linux Tuning & Fair Linux vs E902 IMU Verdict (2026-12-31)
Goal: finish tuning Linux on the Cubie A7Z so the head-to-head comparison against the E902 SRAM A2 ring path is fair and conclusive (context: [`docs/articles/A7Z_IMU_LATENCY.md`](docs/articles/A7Z_IMU_LATENCY.md), [`docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.md`](docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.md), harness: `tests/board/imu_latency.cpp`).
- [ ] Isolate CPU core 7 on the Cubie A7Z (`isolcpus`, `nohz_full`, `rcu_nocbs`) for the IMU reader thread so unrelated Linux tasks cannot preempt it.
- [ ] Move the IMU GPIO DRDY and SPI interrupts off core 0 onto core 7 (`smp_affinity`) and keep unrelated device IRQs off core 7.
- [ ] Test fixed CPU frequency (`performance` governor, thermal protection kept enabled) and add a debug kernel with `CONFIG_FTRACE` to trace the cause of remaining sample drops under load.
- [ ] Evaluate reading through the ICM-42688-P's 2 KB hardware FIFO on Linux (batching / buffering stalls instead of dropping individual samples).
- [ ] Re-run the `AbstractX on Linux` rows in `A7Z_IMU_LATENCY.md` after the spinlock-to-PI-mutex fix (`6e2cd8a`).
- [ ] Run matched multi-minute (and thermal-soak) 4 kHz and 8 kHz sweeps across 0 / 7 / 8 loaded cores comparing tuned plain Linux (`spidev`), tuned `AbstractX on Linux`, and `E902 + SRAM A2 ring` (including investigating the ~13 us E902 DRDY-to-SPI start delay), then record the verdict and evidence JSON in `docs/verification/evidence/`, `docs/articles/A7Z_IMU_LATENCY.md`, and `docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.md`.

### 2b. Articles (`docs/articles/`)
- [x] **Zero-heap check cannot fail**: fixed 2026-11-06 ([SPEC-AUDIT-19]; whole symbol table, missing ELF fails, exit code; old checker fails 4 of 5 new tests). It now fails on every E906 and Pico image (EL-1027-31).
- [x] **EL-1027-31 heap linked**: closed for the E906 2026-11-06 ([SPEC-E906-MEM-03]); all 8 E906 images pass and the build fails on a heap symbol. Pico 2 W heap is reported, not failed (owner decision: the E906 is the model platform).
- [x] Studio MemBrowse (2026-11-06, [SPEC-STUDIO-10]): the button reloads when the audit fails (exit 1), no PASS by default, REPORT badge for the Pico, E906 RAM = `SRAM_FAST` window (167,429 B for gps_imu_app; was 34,708 B), fresh `memory_metrics.json`.
- [ ] `tests/test_studio_gui_clicks.py` fails since the afternoon of 2026-11-06, also on an untouched checkout of `639a831` (Flight Focus preset leaves TLP / Log windows visible); it passed in the first gate run that day. Cause not found.
- [ ] Article review 2026-11-06 (four read-only reviewers; findings to be checked before editing):
  - [x] Part 5 (MicroPython) corrected 2026-11-06: CLIC lines, `e906_periph.cpp` → `i2c.cpp` + target driver, `SRAM_FAST` 73.2 %, DMA 11-15, measured table from the ledger (UART3 38.9 µs), `abstractx_coro.py` no longer called heap-free, plugin code removed, Studio section cut to what the article uses. Endpoint 1030 is the bench app's, not Part 5's (not a gap). Open: re-measure on today's firmware; a board run of `abstractx_coro.py`; the `call-path` diagram still names `e906_periph.cpp` (caption says so); `micropython_on_e906.docx` is the old text; a separate Studio article.
  - GPS + compass (Pico): driver paths moved to `applib/`, producers in `gps_imu_tasks.hpp`, console is UART1 GP8/GP9, heap caveat, board numbers need evidence links and an "out of date" banner.
  - Part 6 (sensor placement): overlaps Part 4's question; Linux GPIO "no silent simulation" was false until `f26126a`; recast as the DRDY workload citing Part 4.
  - Observability and Agentic AI (2026-10-09): stale tools and invented outputs; rewrite as "what our checks missed" (zero-heap gate above, audit_specs passing with runtime bugs) or retire.
  - PCIe/AXI lessons and Scalable X-fabric (2026-10-09): describe RTL that does not exist (`asp_axi_dma`, `asp_axis_router`), Wishbone, unmeasured LUT counts, formal claims; mark as design notes or retire. Scalable is not in the index.
- [x] Part 4 text and tables corrected against the evidence (idle not instrumented, 5.5 % = busy share of the whole run, newlib malloc still linked, -O2, 1970 timestamps) (`ca4182a`).
- [ ] **AbstractX (no RTOS) must beat FreeRTOS + AbstractX on the E906** (project owner, 2026-10-30; today it does not: wake 16.3 vs 12.7 us, RPMsg 0.20 vs 2.98 MB/s). Plan, spec first, then board run tonight, then commit:
  1. [x] Fixed on the host 2026-10-30 (owed kick wakes idle within 50 µs, [SPEC-E906-IPC-02]); **board confirmation open**. Was: lost wake (likely cause of the ~1 s echo stalls, not yet proven): `rpmsg.cpp` `retry_owed_kick()` only runs on the next loop pass, but `platform_idle_wait()` (`targets/allwinner_e906/src/platform.cpp:254`) sleeps unless a coroutine is ready or a doorbell is pending, so an owed kick (message-box FIFO full) waits for the 1 s status timer; FreeRTOS's 1 kHz tick hides it. Fix: idle must not sleep while deferred work is owed (owed kick, partial TLP batch, any "retry next pass"), via a `platform_work_pending()` check or a short retry timer. Host test that fails on today's code; board: `s_mbox_full_waits` should line up with the stalls before the fix and the stalls should be gone after.
  2. Per-pass cost (yield round trip 1,961 cycles): `abstractx::step()` polls every subsystem each pass (IoEngine::step -> drain_egress + poll_events, TLP and trace `service()`, TLP flush, kick retry, `poll_i2c_timeouts()`, `g_tracer.flush(get_time_us())` timer read, `status_service()`, task-list scan) with the D-cache off. Make it event-driven: each subsystem sets a pending bit from its ISR / producer and `step()` skips idle ones. First add per-phase `mcycle` totals to bench `R` so the board shows where the cycles go.
  2a. [x] Fixed 2026-10-31 (`e159de6`: lost RX wakeup [SPEC-E906-IRQ-04] and profiler sample re-entering `wfi` [SPEC-E906-IRQ-06]; 0 echoes > 5 ms in 9,000). Was: **Board 2026-10-31** (evidence `docs/verification/evidence/e906_bench_*_20261031.json`): 496 B echo now 2.95 MB/s (FreeRTOS 2.93), so the owed-kick fix helped; one ~1 s stall per run remains at 16 B (997 ms) and 256 B (768 ms), cause unknown. Next: per-message timestamps (or stall time vs status deadline) and `mbox_full_waits` / `tx_full_waits` / `host_kicks` in the bench report.
  2b. [x] **ISR cost**: integer-only interrupt entry with FS = Off ([SPEC-E906-CRASH-01]) and FreeRTOS on the same dispatch path ([SPEC-E906-BENCH-03]): soft ISR 223 vs 242, wake 2,779 vs 2,943 cycles, AbstractX ahead (2026-10-31). Remaining: the 1 s stall (2a) and per-pass `step()` cost (2).
  3. Rename "bare metal" to "AbstractX (no RTOS)" in Part 4 together with the new numbers (README already renamed).
- [x] Part 4 renamed "AbstractX vs FreeRTOS" (`docs/articles/linux-vs-freertos-vs-abstractx/`) and updated with the 2026-10-31 runs after the stall fix.
- [ ] Part 4 follow-ups (article §8 "Not measured", restructured 2026-11-06; each fills a *not measured* row):
  - [x] Linux normal-thread baseline (2026-11-11, two idle runs + one loaded: max 1,794 / 143 µs idle, 18,144 µs loaded; `part4_bench_2026-11-11T*`).
  - [x] Record the Linux setup with every run (2026-11-11: the runner's manifest has online CPUs, `isolcpus`, default IRQ affinity, governor, cmdline; A5E: CPUs 0-3, none isolated, `7f`, no cpufreq). Open: kernel config, and a run with CPU 2 isolated.
  - [x] Written 2026-11-07, no board run yet ([SPEC-E906-BENCH-09]): per-phase totals inside `step()` in bench `R` (`-DABX_STEP_PROFILE=ON`, the `*_step_profile` rows), before item 2's event-driven `step()`. Covers the 2,040-cycle yield; the ~1,900-cycle timer wake is still open.
  - Repeated runs: two idle runs per row and p99 / p99.9 in every table done 2026-11-11; open: loaded rows twice (blocked by the reset below), one multi-hour `cyclictest` / `C` run for worst cases.
  - A load aimed at the shared bus (DMA-heavy, e.g. `dd` to eMMC plus network), to test the claim that A55 load does not reach the E906.
  - Idle accounting in the AbstractX bench build (now `not-instrumented`); an idle-only window on both firmwares.
  - IMU DRDY -> data, FreeRTOS vs AbstractX alone.
  - [x] One-command bench runner `tools/run_e906_bench_suite.py` ([SPEC-E906-BENCH-08]); sets the board clock, runs every row, records evidence and the kernel. First board runs 2026-11-11 (after the ssh copy and thermal stop fix, `2af893b`): every idle row passed twice; loaded E906 rows reset the board.
  - [x] The SVG tables (`assets/table*.svg`) and `freertos-driver-wrapper.svg` deleted, wake-path SVG corrected (`2af893b`).
  - [ ] **A5E resets under load with E906 timer rows** (2026-11-11): `C`, one-way and FreeRTOS rows under `stress-ng` reset the board within seconds, no oops/panic on the console (U-Boot SPL next), 46-51 °C. `stress-ng` alone with the firmware idle and RT `cyclictest` under load with the E906 stopped do not. Intermittent (some AbstractX rows passed in run 2). Find the cause (power, watchdog, E906 or kernel), then run every loaded row twice. Evidence: `part4_load_manual_20261111.json`, `a5e_reset_serial_20261111.txt`.
  - [ ] **A5E resets under load (2026-11-11, blocks every loaded row):** with the board watchdog stopped by magic close, `freertos_wait_cyclic_load` and `abstractx_cyclic_load` passed (`part4_bench_2026-11-11T124942`, `T125114`), but the next full `--only _load` sweep (`T125319`) failed row 1 `abstractx_bench_load` (timed out) and row 2, and the board came back at 114 s uptime (reset during row 1, unless the owner power-cycled it). Not watchdog-only; candidates power/DRAM/E906. Tracked in cubie-a5e TODO.md (A5E reset item). Next run: serial console captured on the PC, one row at a time. The loaded FreeRTOS and Python-reader rows stay *not measured* until then.
  - [x] **Board lock for the runners (2026-11-11):** a Copilot session and a Claude session drove the A5E at the same time (Copilot rebooted it and changed `/boot/config.txt` at 12:12 UTC). Done 2026-11-11 ([SPEC-AUDIT-13] board lock, `tools/board_lock.py`): `run_e906_bench_suite.py` and `run_e906_board_suite.py` `mkdir /run/abstractx-board.lock` on the board first (owner: host, user, pid, tool, start, token), exit 2 naming the holder if held, `--force-lock` breaks only locks older than `--lock-stale-min` (180), release on every exit, `board_lock` in the evidence. Host tests only (`tests/test_board_lock.py`, the two runner tests); not yet run against the board. Open: hand `ssh` sessions and other board tools (`run_e906_unit_tests.py`, `bench_e906_runtime.py` run by hand, Studio) do not take the lock.
  - [ ] **Commit `49ab647` carries a `Co-authored-by: Copilot` trailer** (against §12, on `main`). Fixing it needs a history rewrite and force push: owner decision.
  - [ ] **Review notes on the 2026-11-11 FreeRTOS integration review:** (1) its 17 failed rows (9 timeouts, 8 no JSON) are probably board resets, not tool failures: check the console for SPL banners before classifying (R4); (2) its "native FreeRTOS 0 µs" row is the reference-tick bug, now measured 4.0/34.4 µs (`3ec770b`); (3) WAIT/XTIMER/TICK_HOOK averages are a per-run tick phase (0-1000 µs), not a ranking: report spread and phase bound; (4) its self-test section and its "Board" checklist contradict each other (self-test ran vs not run); (5) R2: `xTimerCreateStatic` with a valid buffer cannot return NULL; the real bug is `xTimerChangePeriod` failure followed by an unbounded wait (`hosts/freertos/src/freertos_host.cpp:68-72`): wait until the deadline tick instead; R3 confirmed (`freertos_driver_wrapper.hpp` has only `TaskNotifier`). (5) fixed 2026-11-11 ([SPEC-ARCH-15] XTIMER failures are bounded; `sim/test_freertos_host_xtimer.cpp`, host only, no board run).
  - [x] `F` re-run 2026-11-11 with the fix (`part4_bench_2026-11-11T124613`, idle, 60,000 samples, 0 missed): avg 4.0 µs, p99 23, p99.9 33, max 34.4 µs; article §3 updated (`3ec770b`). Open: `F` under load (blocked by the A5E reset under load) and a second idle run.
  - [ ] Yield 3,931 cycles (was 2,040 on 2026-10-31), echo 16 B median +52-64 µs, `C` floor 9.6 -> 12.1 µs: find what changed (firmware, kernel, 4 cores). Per-pass split: flush 47 %, dispatch 27 %.
  - [ ] One-way RT C reader under load: one message of 60,000 took 2.7 ms (RT `cyclictest` 123 µs); find where in Linux (rpmsg rx path, kworker?).
  - [x] Two agents drove the A5E at once on 2026-11-11 (Part 4 bench run and a VS Code Copilot board-suite session, which rebooted the board and changed its overlay with the owner's approval): agree a board lock before board runs. Lock in both runners, see "Board lock for the runners" above.
- [x] Part 4 re-measured 2026-11-11 at `2af893b` (idle twice, load once for Linux and AbstractX alone; FreeRTOS loaded rows blocked by the reset above); article updated, sizes in `part4_size_20261111.json` (FreeRTOS timing build 131.9 KB / 68.7 %). Was: Part 4 re-measure (article marked partly out of date 2026-11-06): re-run `R`, echo and `C` at the current commit on both firmwares; `C` on the FreeRTOS build in each timer mode (`ABX_FREERTOS_TIMER` = `WAIT`, `XTIMER`, `TICK_HOOK`); `F` (native `vTaskDelayUntil`) for the first time; then replace the "old tick-hook model" row and the `e159de6` sizes in the summary table. `SRAM_FAST` on the FreeRTOS bench is 132.9 KB of 192 KB (69.2 %, `analyze_elf_size.sh`, 2026-11-07, Release, with the one-way run). The article's 99.1 % row (`e560d50`, 190.3 KB) was not reproduced at this commit and the difference is not explained; replace it with the re-measure.
- [x] **Part 4: event on the E906 → data in a Linux app** (owner, 2026-11-06). Measured 2026-11-11: AbstractX alone, C RT reader 118-129 µs avg, 250 µs max idle; 95 µs avg, 2.7 ms max loaded; clocks not shared (calibrated, ±43-60 µs). Open: FreeRTOS and Python readers under load (reset). Was: Today the E906 rows stop when the E906 coroutine runs, and the echo is a round trip started by a Python app; nothing measures one way from an E906 event to the moment a Linux user-space app has the message. That is the number to compare with `cyclictest` for "how fast can Linux react to the E906". Plan, spec first ([SPEC-E906-BENCH-*]):
  **Written 2026-11-07, no board run yet** ([SPEC-E906-BENCH-07]; `T` / `O` in the bench, `e906_oneway_reader.c`, `bench_e906_runtime.py --oneway`, `tests/test_e906_oneway_local.py`). Steps 1-3 and the Python reader of step 4 are code; every number below is still open.
  1. Common clock: check whether the E906 `mtime` (24 MHz) and the A55 generic timer (`CNTVCT_EL0`, 24 MHz) count the same thing; if not, calibrate the offset with ping-pong (min RTT / 2) before each run.
  2. The E906 stamps the event (timer deadline or soft IRQ) and sends it over RPMsg; a C reader thread (`read()` on `/dev/rpmsg*`) stamps when the data is in the thread. Report E906 handler, RPMsg send, Linux kick → `read()` return in the thread, avg / max / histogram, Linux idle and under `stress-ng`.
  3. The Linux reader runs as the same thread types as the `cyclictest` rows, so the numbers line up: **RT** (SCHED_FIFO 95, pinned to CPU 2, `mlockall`, exactly as `cyclictest -m -p 95 -a 2`) and **non-RT** (SCHED_OTHER, nice 0, same pinning). Also run `cyclictest` without `-p` for the non-RT Linux baseline.
  4. Run it for both E906 firmwares, and with the Python reader too, so the article shows what the language costs.
- [x] New article drafted: `docs/articles/sensor-placement-t527/README.md` (Part 6; E906 bare-metal column measured, others "not measured") (`5cd9f02`).
- [ ] Part 6: fill FreeRTOS, MicroPython and Linux columns from board evidence; p50/p99 (needs per-sample streaming, 2a); CPU and RAM per runtime.
- [ ] Optional: native FreeRTOS version (task per sensor, blocking drivers, `xQueue`) vs AbstractX coroutines: RAM, latency, code shape.

### 2c. Agent Tooling (skills review 2026-10-30, background agent, read-only)
- [x] **pio2 pin** (2026-11-05): `rtl/pio` now pins pio2 `origin/main` `89fc1b6` (contains the `zynq-ring-dma` merge `a3859f2`). The tile split (pio2 `[SPEC-ICN-09]`) is integrated: TLP ingress/shim in `rtl/pio_tlp/`, served by `asp_pio_wrap` ([SPEC-TLP-05], [SPEC-TLP-06]); `sim-test-pio-tlp-path` moved from pio2. Next upstream step: `pio2_core` + SPI-link / Zynq adapter replaces the TLP path on the FPGA (pio2 `[SPEC-ICN-11]`; changes the C++ host side, owner decision).
- [x] E906 `test_spi1_dma_and_dual_mode` flaky since `c43d37f`: fixed 2026-10-31. `DmaController::handle_irq()` completed SPI1 RX on its half-package bit (latched though not enabled) when the TX queue-end interrupt came in; now acts on `PEND1 & EN1` ([SPEC-E906-HAL-01], `sim/test_e906_dma_irq`). Board `-k spi1` 20/20 PASS (unfixed 14/20).
- [x] **AbstractX timers under FreeRTOS** fixed 2026-10-31 ([SPEC-E906-RTOS-03]: kernel owns `mtimecmp`, `hal::Timer` served from `vApplicationTickHook`, 1 ms resolution). Open: finer-than-tick sleeps under FreeRTOS (second comparator or one-shot tickless) if a use needs them.
- [ ] **Profiler on its own timer** (decided 2026-10-31): the RISC-V core timer (`mtime`/`mtimecmp`) is the system timer (AbstractX sleeps on bare metal, the FreeRTOS tick); the profiler moves to an MCU htimer (Tina HAL `timer_sun55iw3.h`: MCU htimers = ids 9-14 at `0x07123000`, E906 IRQs 25/26/27 and 41/42/43; register map in `tina-source/manuals-text/T527_User_Manual_V0.94.txt`). Then the profiler runs under FreeRTOS too, and `C` no longer has to stop it.
- [x] Written 2026-11-07, no board run yet (`-DABX_FREERTOS_DEBUG=OFF`; `run_e906_bench_suite.py` builds and uses it, and its `freertos_debug` rows measure the difference). **Fair FreeRTOS timing config** ([SPEC-E906-BENCH-06] follow-up): for timing runs turn off FreeRTOS-only debug cost (`configCHECK_FOR_STACK_OVERFLOW`, `configASSERT`, per-switch trace hooks, idle-hook stats) and set `configUSE_PORT_OPTIMISED_TASK_SELECTION 1`; keep them behind an `ABX_FREERTOS_DEBUG` option. Then run `C` and `F` x3 on both firmwares, idle and loaded.
- [ ] **TWI1 scan timeouts** (2026-10-31): after the bus-recovery fix, `test_twi1_compass_by_interrupt` still fails 6/10 with `an I2C transfer timed out` during the 112-address `i2c_scan()` (compass found every time). Before Oct 28 it passed. Find which address times out and why (NACK handling? controller state after a NACK?); the timeout now leaves `needs_recovery_` and the next sync transfer resets the controller.
- [ ] **A7A (A733, XuanTie E902) support, generic coprocessor naming**: the A7A has no remoteproc yet. Everything named E906 that is not E906-specific (target dir `targets/allwinner_e906`, apps `e906_*`, tools `e906_*`, specs `SPEC-E906-*`, tests, skills) should become generic for the Allwinner XuanTie coprocessors (e.g. `allwinner_xuantie` / `xt_cop`, E906 and E902 as variants) and build for the A7A. Plan the rename (paths, CMake targets, SPEC tag migration, links) before moving files.
- [ ] `spectrace_matrix.py --changes` does not scan `.cmake` / `CMakeLists.txt` (`CODE_EXTS`), so `[SPEC-BUILD-01]` shows "no code yet" there (the `--review` auditor counts build-file `@impl` tags since 2026-10-31, [SPEC-AUDIT-12]). Decide whether build-file hunks must be governed.
- [ ] `tools/analyze_elf_size.sh` lists `__global_pointer$` as a 4,294,965,676-byte symbol (size of an absolute symbol); filter it.
- [ ] `core.hooksPath` is `/home/tcmichals/projects/AbstractX/tools/git-hooks` (absent on the `/media` PC): use the relative `tools/git-hooks` so the pre-commit gate runs on every PC.
- [ ] `spectrace_matrix.py --check-verifies` exits 1 (64 unbacked `@verifies`) and CI runs it: baseline or fix so CI is green; `spectrace.py --review` and `audit_specs.py` disagree on spec-ahead-of-code (make `--review` the one wrapper over `--changes --strict` + `--check-verifies`).
- [ ] CI has no E906 / Pico cross-build or `check_e906_layout`; add them (EL 2026-10-27 build break).
- [ ] Merge overlapping skills: coro-contract-lint + hal-concurrency-audit + queue-concurrency + boundary-race-review + ipc-transport-audit -> one `concurrency-audit` driver (keep the two human checklists); host-tests + sanitizer-gate + thread-sanitizer -> one skill with `host-asan`/`host-tsan` presets (TSan needs `setarch -R` on kernel 7.x); rtl-synth-check into rtl-lint; e906-build-layout + memory-footprint + e906-memory-tracking rule -> one E906 build skill; boundary-enforcement + interface-compliance -> one layering skill (make `audit_boundaries.py` scan file contents, not names).
- [x] SpecTrace gates fail on `BROKEN` (`--check-skills`) and on tags naming no requirement (`--check-drift`); planned paths on `Not implemented yet` are not drift ([SPEC-AUDIT-06], [SPEC-AUDIT-12], 2026-11-13).
- [ ] RTL ctest `TIMEOUT 60` (`sim/CMakeLists.txt`, "slowest 11.7 s") is too short on a 4-core PC (2026-11-13): `rtl_sim-test-reg-bank` 54 s alone with a warm build, 41-124 s per suite cold; all 11 time out under `tools/gate.sh`. Scale it or build the Verilator models before ctest.
- [x] (fixed 2026-11-14, [SPEC-ARCH-13] 4, 7, 8; `engineering_log.md`) `sim_test_io_processor` is timing-dependent (2026-11-14): step 10 sleeps a fixed 10 ms for the Linux worker thread, then asserts the completion arrived (`sim/test_io_processor.cpp:152`). It aborted once in the plain stage under `ctest -j4`; 20/20 alone, and passed under ASan and TSan in the same run. Wait with a bounded loop instead.
- [ ] Skills that already run (host tests, firmware builds) write evidence-ledger records, so `VERIFIED` is reachable without a hand step ([SPEC-AUDIT-09]); today almost every requirement stays `STALE` / `PARTIAL`.
- [x] (2026-11-14, [SPEC-PICO-CFG-01]; Wi-Fi off still has no trace or telemetry path, and no board run yet) Pico 2 / RP2350 target configurable as a framework target: Wi-Fi on or off (today `abstractx_target_pico2w` always links `pico_cyw43_arch_lwip_poll` and runs Wi-Fi on Core 0, [SPEC-PICO-CORE-01]), and builds for `pico2` as well as `pico2_w` (today `hal_platform.cpp` needs `pico/cyw43_arch.h`).
- [ ] Scripted pass/fail for board-bringup, e906-disassembly-check (FP-reachability walk used on 2026-10-30 could become a tool), rtl-synth-check, quality-trends.
- [ ] Stale facts: fixed 2026-11-06: atlas trace0 / Space 0/1, AGENTS §6 ("SPI0, TWI0, UART2" -> SPI1, TWI1, UART3; "sub-16 KB" promise removed), AGENTS §9.5 (`tools/gate.sh`); atlas base addresses now checked by `check_register_parity.py`. Open: zero-heap Stage 1 header list incomplete.
- [ ] Context load: CLAUDE.md imports AGENTS.md + six rules (~540 lines); move atlas / memory-tracking / toolchain rules to skills or on-demand docs.
- [ ] CI: run `python3 tools/render_diagrams.py --check` ([SPEC-AUDIT-16]; passes locally since 2026-10-30, 32 SVGs, 0 ASCII box diagrams left).
- [x] `apps/e906_repl_app/README.md` memory map: DDR pool at `0x48000000` is correct for the flight-stack overlay (Linux vrings, not firmware); relabelled the unused `0x48100000` carveout, added the DDR pool row to [SPEC-E906-MEM-01] (2026-10-30).
- [x] `tests/test_live_profile.py`: ELF from `ABSTRACTX_E906_ELF`, skips when its DWARF paths are not under this checkout (2026-10-31).

### 3. Binary CTF 1.8 Tracing & Configurable Sinks `[SPEC-TRACE-04]` `[SPEC-TRACE-06]`
- [x] **Startup Trace Configuration (`TraceConfig`)**:
  - [x] Wire `TraceSinkType` (`None`, `Udp`, `File`, `SharedSramRing`) through `abstractx::init()`.
  - [x] Add `BufferProfile` class enum (`PingPong_1K_x2`, `Ring_1K_x4`, `Compact_512B_x2`, `Large_2K_x4`).
- [x] **1 KB Ping-Pong Buffer Architecture (`CtfTraceEngine<1024, 2>`)**:
  - [x] Non-blocking producer fill buffer & consumer transmit buffer separation with atomic pointer swap.
  - [x] Sized to 1,024 B to fit unfragmented within 1,500 B Ethernet/Wi-Fi MTU and batch ~35-45 events.
- [x] **Trace Dispatcher Coroutine (`trace_dispatcher_task`)**:
  - [x] Implement non-blocking coroutine that monitors CTF trace buffer watermarks and periodic flush timers (e.g. 10 ms).
  - [x] Flushes binary CTF 1.8 event packets into 64-byte TLPs on channels `0x02` (Telemetry) and `0x04` (Debug).
- [x] **C++ Trace Sinks**:
  - [x] Implement `UdpTraceSink` for live network streaming (UDP port 9870 to Visualizer Studio).
  - [x] Implement `FileTraceSink` for local binary logging (`trace.ctf`) compatible with Babeltrace 2 and Trace Compass.
- [x] **HAL Driver Tracing**:
  - [x] Update HAL drivers (`hal_uart.cpp`, `hal_spi.cpp`, `hal_i2c.cpp`, `hal_gpio.cpp`) to emit binary CTF trace events instead of raw formatted strings (`uart.puts`).

### 4. Heterogeneous Co-Processor Pipeline (E906 to Linux) `[SPEC-TRACE-05]`
- [x] **E906 Co-Processor Egress**:
  - [x] Route E906 trace TLPs to shared SRAM (`0x07280000` ARM64 physical / `0x3FFC0000` E906 local).
  - [x] Assert `sun6i-msgbox` hardware doorbell interrupt to notify Linux.
- [x] **E906 Device Tree Overlay (`cubie_a5e_e906_overlay.dtso`)**:
  - [x] Standardized overlay extension to `.dtso` for kernel Kbuild / Buildroot compatibility.
  - [x] Configured onboard AIC8800 SDIO Wi-Fi 6 power regulators (PL7 `3v3-wifi`, PM1 `wifi-en`) and `&mmc1` node.
  - [x] Bound `&spi0`, `&spi1`, `&uart2`, and `&i2c1` to `generic-uio` with default `pinctrl` so Linux configures clocks/pins without driver contention.
  - [x] Added automated `e906_dtbo` compilation target in CMake.
- [ ] **Linux Ingestion Coroutine (`linux_trace_receiver_task`)** (was marked done; not implemented, see review findings):
  - [ ] Map shared SRAM via `/dev/uio` or `/dev/mem`.
  - [ ] Await MSGBox doorbell `eventfd` non-blockingly and drain 64-byte TLPs into the configured host sink (`UdpTraceSink` or `FileTraceSink`).
- [ ] **SRAM-to-UDP Bridge Daemon**:
  - [ ] Adapt `fast_sram_telemetry.py` (cubie-a5e repo: `firmware/e906-riscv/apps/testStringBinaryTrace0/`) to read popped SRAM telemetry packets and forward them over UDP (`sock.sendto(data, ("127.0.0.1", 9870))`).
  - [ ] Wire to `/dev/uio0` for zero-overhead doorbell wakeups.

### 5. Application Modernization (`apps/gps_imu_app/`)
- [x] **Refactor to Unified `abstractx::` API**:
  - [x] Replace manual thread spawning and loop pumping in `apps/gps_imu_app/src/main.cpp` with `abstractx::init()` and `abstractx::run()`.
  - [x] Transition application to a 100% event-driven loop with zero manual byte polling or `platform_poll_network()` calls.
  - [x] Validate that the exact same application file compiles and runs on Linux SITL, Pico 2 W, and XuanTie E906 with zero `#ifdef`s.
- [x] **Eliminated GPS UART Debug Corruption**:
  - [x] Decoupled debug logging from dedicated GPS serial port (`hal::IUart`).
  - [x] Diagnostic messages route strictly to system stdout / trace buffer, keeping the binary UBX line clean.

### 6. Visualizer Studio & Platform Topology Observability (`tools/visualizer/abstractx_studio.py`)
- [x] **Platform Topology Specification & C++ API**:
  - [x] Create authoritative design specification `ABSTRACTX_PLATFORM_TOPOLOGY_AND_METRICS_SPEC.md` (deleted 2026-12-29; Studio is specified in `tools/visualizer/SPECIFICATION.md`).
  - [x] Implement [`include/abstractx/platform_topology.hpp`](include/abstractx/platform_topology.hpp) with `PlatformTopologyTable`, `PlatformArch`, and interconnect definitions.
  - [x] Wire `PlatformTopologyTable` into `abstractx::Config` in [`include/abstractx/abstractx.hpp`](include/abstractx/abstractx.hpp).
- [x] **Multi-Window Visualizer Studio Architecture**:
  - [x] **Window 1 (Platform Topology & Silicon Interconnect Fabric)**: Auto-displays detected silicon topology (Linux SITL, Linux+E906, Linux+E906+FPGA, RP2350, ESP32-P4), active cores, and transport interconnects.
  - [x] **Window 2 (Dual-Plane Timeline & Source Code Scanner)**: Visualizes separation between low-level hardware I/O driver context (Plane 1) and cooperative C++20 coroutine tasks (Plane 2), with interactive source code scanner jumping directly to the exact file and line number.
  - [x] **Window 3 (Per-Processor SPU/CPU & Process Utilization)**: Tracks host Linux CPU% and external OS processes, XuanTie E906 active vs WFI sleep duty cycles, and FPGA logic LUT / DMA bandwidth.
- [x] **Dynamic External Domain Plugin Architecture (`--plugin <path>`)**:
  - [x] Decouple application domain UI/configurators from Core Studio; plugins live in external repositories (e.g. `tcmichals/inav`, `tcmichals/python-imgui-esc-configurator`).
  - [x] Support simultaneous multi-plugin loading (`--plugin p1.py --plugin p2.py`) with dedicated tabs.
- [x] **CI Quality Gate Stabilization & Automated Benchmarking**:
  - [x] Guard untracked parallel targets in CMake (`test_zynq_target`, `check_register_parity.py`).
  - [x] Gate visualizer tests under `_studio_deps` and add `numpy` to CI environment.
  - [x] Initialize and push orphan `origin/gh-pages` branch for `benchmark-action/github-action-benchmark`.
- [ ] **Python Package Management Modernization with `uv`**:
  - [ ] Update `tools/setup_venv.sh` to auto-detect and use `uv` for sub-second virtualenv creation.
  - [ ] Adopt `uv` in `.github/workflows/ci.yml` to reduce dependency installation time.
- [ ] **Dear ImGui Oscilloscope Optimization**:
  - [ ] Benchmark and verify 60-120 FPS real-time plotting under high data rates (8 kHz IMU stream).
- [ ] **GPS 3D Track Visualization**:
  - [ ] Validate real-time UBX-NAV-PVT track rendering and position history.
- [ ] **Queue Watermark Gauges**:
  - [ ] Add live saturation and watermark gauges for inter-domain TLP rings.

### 7. Flight Avionics I/O Pipeline, Multi-Device Auto-DMA & Bus Recovery (`[SPEC-HAL-08]`, `[SPEC-HAL-09]`, `[SPEC-HAL-13]`, `[SPEC-HAL-14]`)
- [ ] **I2C 9-Clock Recovery & Stuck SDA Clearing (`II2c::recover_bus_async`) `[SPEC-HAL-09]`**:
  - [ ] Implement `capabilities_.bus_recovery = true` and dynamic GPIO re-muxing in `targets/allwinner_e906/src/i2c.cpp`.
  - [ ] Sequence: Soft-reset TWI (`TWI0_SRST = 1`), re-mux SCL/SDA to software GPIO (`Pn_CFG`), clock SCL up to 9 cycles at 100 kHz via `csrr rdtime` until SDA returns high, issue STOP condition, and restore TWI mode.
  - [ ] Port parity recovery sequence to RP2350 Pico 2 (`targets/pico2w_rp2350/src/i2c.cpp`) using SIO open-drain bitbang.
  - [ ] Implement FPGA I2C bus recovery via 64-byte control TLP (`Type 0x05`, Command `0x09` `RESET_9CLK`), enabling E906/host `co_await i2c.recover_bus_async()` calls to trigger the FPGA hardware `IOBUF` 9-pulse unstick FSM over Dual-SPI.
- [ ] **Multi-Device Chained SPI Auto-DMA (`[SPEC-HAL-13]`)**:
  - [ ] Extend `include/abstractx/hal/spi.hpp` with `TriggeredTarget` struct and `arm_chained_triggered_read()` to support multi-device chained DMA on a single SPI controller.
  - [ ] **Allwinner E906 (`targets/allwinner_e906/src/spi.cpp`)**: Implement Sunxi DMA scatter-gather linked-list descriptors (`sunxi_dma_lli_t`) linking Descriptor 0 (IMU 1 on CS0, 13 bytes) directly to Descriptor 1 (IMU 2 on CS1, 13 bytes) for deterministic $20.8\,\mu\text{s}$ back-to-back streaming with 0% CPU load.
  - [ ] **RP2350 Pico 2 (`targets/pico2w_rp2350/src/spi.cpp`)**: Configure hardware DMA channel chaining (`channel_config_set_chain_to()`) and PIO state machine arbiter.
  - [ ] **ESP32-P4 (`targets/esp32p4/src/spi.cpp`)**: Configure Event Task Matrix (ETM) and GDMA linked-list descriptors (`gdma_link_list_t`).
- [ ] **Multi-Transaction SPI & I2C Bus Locking (`BusLock` / `BusLockGuard` `[SPEC-HAL-14]`)**:
  - [ ] Validate intrusive FIFO waiter queue (`bus_lock_.wait()`) and `.under(guard)` across concurrent coroutines sharing SPI0/TWI0.
- [ ] **QMTECH Zynq-7000 / FPGA Parallel Dual-SPI Architecture**:
  - [ ] Instantiate dedicated dual parallel AXI SPI master cores in FPGA fabric, eliminating bus sharing and sampling both IMUs at the exact same nanosecond with zero phase jitter.
  - [ ] Package dual-IMU bursts into aligned 64-byte TLP frames (`Tlp64`) streamed directly into host DDR SPSC ring buffers via AXI DMA.

---

## 🔍 Code Review Findings (2026-10-13 / 2026-10-14)

Fixed (see `engineering_log.md` 2026-10-13):
- [x] Coroutine frames were never freed (bump allocator, no-op `operator delete`); pool exhausted in long-running loops.
- [x] HAL awaiters (SPI/I2C/UART/mailbox/IMU sample) consumed whichever completion was next instead of their own; inline `resume()` on `QueueFull`.
- [x] Dispatcher silently dropped wake-ups when its 32-entry queue was full; now counted in `Dispatcher::dropped_resumes()`.
- [x] Linux io_processor SPI bridge handed a loop-local TLP span to the worker thread (ASan stack-use-after-return).
- [x] `cpputest_test_sitl_imu` drove coroutines incorrectly (re-resumed outer task).

Fixed (see `engineering_log.md` 2026-10-14):
- [x] E906 trap entry classified traps by `mstatus` instead of `mcause`: every fault hung in a trap loop with no crash dump.
- [x] `asp_axi_lite_bridge.sv` multi-driven `egr_buf_valid` / `reg_irq_status` (Yosys: conflicting drivers); added its first testbench.
- [x] `run()` idled with ready coroutines; E906 check-then-`wfi` race; `spawn()` dropped tasks silently.
- [x] Cocotb targets `sim-test-reg-bank` / `sim-test-tlp64-top` never compiled a design; IMU auto-DMA and AXI-Lite tests now registered.
- [x] Duplicate unused E906 trace buffer (4 KB).

Fixed / decided (see `engineering_log.md` 2026-10-14, E906 memory map):
- [x] E906 linker scripts were shifted +256 KB from the silicon map (Space 0 at `0x40000000`, "Space 1" at nonexistent `0x40040000`); `.resource_table`/`.trace_buffer` were outside every window `sunxi_rproc` accepts, so remoteproc would refuse the firmware. Restored to `0x3FFC0000` / `0x40000000` (verified against `linux-cubie` `sunxi_rproc.h`); `tools/check_e906_layout.py` now fails the build on any out-of-window segment.
- [x] Stale shared-memory headers (`shm_ping_protocol.h`, `dram_spsc_protocol.h`) pointed at the CFG register block (`0x07130000`/`0x07131000`); synced to cubie-a5e's silicon-tested versions. Unused `IPC_*` offsets that overlaid the vector table removed.
- [x] E906 D-cache policy decided: OFF (I-cache on) because all firmware, IPC and DMA data live in SRAM ([SPEC-E906-CACHE-02]); matches cubie-a5e.
- [x] E906 `platform_send_telemetry()` no longer writes to `0x07131000` (outside SRAM); drops and counts until the RPMsg transport lands.

Remaining:
- [x] Added ASan/UBSan host gate, full ctest suite, and benchmark export to CI workflow (2026-10-17).
- [x] Configure stops with the `git submodule update --init` command for ETL and MicroPython; README has clone/pull steps ([SPEC-BUILD-01], 2026-10-31).
- [x] `Task<T>`: `co_await` on a Task whose frame allocation failed dereferenced a null handle; now reports through `set_pool_exhausted_hook()` and traps ([SPEC-ARCH-09], 2026-10-28). (`std::function` / `exception_ptr` were removed earlier.)
- [x] Linux `LinuxIoProcessor` keeps a single `pending_spi_tag_` / `bridge_rx_buf_`; fixed with in-flight descriptor pool `[SPEC-LINUX-SPI-01]` (2026-10-17).
- [x] Removed synchronous SPI HAL fallbacks (`transfer_sync`, `transfer_byte`) and `Icm42688p::init()` across all platforms (2026-10-17).
- [x] README: 15-cycle claim replaced by the measured 9.80 µs yield round trip; benchmark table now E906 evidence only (bare-metal RPMsg 0.20 MB/s, not 2.98); `CASE_STUDIES_AND_BENCHMARKS.md` removed until the platforms work (2026-10-30). Still open in README: "formally verified", <100 B frames, sub-16 KB, 120 FPS, "100% pass rate across 69 tests".
- [ ] `tools/track_quality_trends.py` writes made-up evidence into `docs/verification/RUNNING_PROFILE.md`: `INTER_CORE_SWITCH_BENCHMARKS` (per-platform latencies stamped VERIFIED, none measured), `examples_list` (every example "PASS" without running it), hardcoded footprints (E906 "~820 B / 64 KB"; real build 184.9 KB / 192 KB) and the Pico "8-12 cycles" row. Rewrite to read evidence JSON / build output, print "not measured" otherwise, then regenerate.
- [x] Move `docs/tier1_vision/GEMINI_*_PROMPT.md` to `docs/prompts/`; remove the empty `hw/zynq7000/buildroot_external/REAMME`; remove the old `cmake/toolchain-*.cmake` (use `cmake/toolchains/`). Done 2026-10-23 (`docs/design/repo-file-audit.md`).
- [x] Fix `-Wall -Wextra` / Clang `-Wsign-conversion` / `-Wunused-private-field` warnings (`include/abstractx/hal/i2c.hpp`, `sim/sitl_coro_sim.cpp`, `targets/linux/include/i2c_worker.hpp`, `targets/linux/include/gpio_gpiod.hpp`, `targets/linux/src/hal_uart.cpp`) (2026-10-31).
- [x] **Linux-target data races (ThreadSanitizer)** fixed 2026-10-15: hosted `InterruptLock` is a real recursive lock; dispatcher/driver use locked queue calls on hosted builds; test-side races fixed. TSan 30/30.
- [x] **Zero-copy trace transport ([SPEC-TRACE-07])** implemented and host-verified (2026-10-17):
  1. [x] Trace engine: replaced private buffer pool with `ITraceTransport` `acquire(max)` / `commit(span, used)` interface; `StaticPoolTraceTransport` for Linux/SITL; host tests in `test_trace_zero_copy.cpp`.
  2. [x] E906 ([SPEC-E906-IPC-04]): implemented `acquire()` / `commit()`, RPMsg endpoints, verified by `sim/test_e906_rpmsg_endpoints.cpp`.
  3. [x] Device tree: `apps/gps_imu_app/platforms/allwinner_e906/cubie-a5e-abstractx-rpmsg-sram.dtso` (pool `0x072E0000`, 128 KB; compiles with dtc; tagged `@impl [SPEC-E906-IPC-04]`).
  4. [x] Linux reader: `tools/e906_rpmsg_bridge.py` (`trace` → UDP 9870; `tlp` ↔ UDP 9871/9872), host-tested 2026-10-15.
  5. [x] Pico 2 W ([SPEC-PICO-TRACE-01]) and ESP32-P4 ([SPEC-ESP32P4-TRACE-01]): `PicoUdpTraceTransport`, `hal_platform.cpp`, elided static pool on Pico 2 W `[SPEC-PICO-TRACE-01]`, verified by `test_pico_zero_copy_trace.cpp`.
  6. [ ] Board test on the Cubie A5E: trace reaches the Studio; measure E906 loop jitter with `mcycle` (awaiting physical hardware bring-up).
- [x] **E906 trap entry FPU state preservation & crash autopsy** fixed (2026-10-17, `[SPEC-E906-CRASH-01]`): allocated 416-byte `CrashFrame`, saving and restoring all 32 64-bit FP registers (`f0`..`f31`), `fcsr`, CSRs, and integer GPRs on trap entry/exit, preventing FP register corruption on ISR return with full autopsy logging.
- [ ] **E902 IMU path** (`engineering_log.md` 2026-12-23, `apps/imu_latency_app`): (1) edge to coroutine takes 75 to 95 us, about 12 us of it on the SPI wire: 59 us on 2026-12-23 before the faster `memcpy`; measure again; (2) handover to Linux adds about 40 us: try a shared-memory ring ([SPEC-ARCH-08]); no DMA, the burst fits the SPI FIFO; (3) repeat with GPS and compass running.
- [ ] **Profile the Linux target with our own tools** (AGENTS.md 10.12): spans for the SPI and I2C worker threads and the GPIO event, so `tools/profile_report.py` shows a Linux stall. Then use it on the samples the engine misses at 8 kHz under load, and on SPI and I2C in parallel. (The 2 to 6 ms start-up stall is fixed.)
- [ ] **Linux must not lose IMU samples** (owner, 2026-12-23; before any E902 against Linux verdict): prove or refute the clock lock in the SPI driver, find the loss at fixed speed under load, isolate a core and its interrupts, read through the sensor's FIFO.
- [x] **No hand-off between edge and SPI read on Linux** (2026-12-23): the SPI thread waits for the edge itself ([SPEC-LINUX-GPIO-01]).
- [ ] **SPI call on the A7Z takes 38 us idle, 63 us loaded for 12 us on the wire** (profiled 2026-12-23): SPI interrupt on the reader's core (measured, better); then polling for short transfers in `spi-sun6i.c` (kernel, the owner decides).
- [ ] `imu_latency tuned` must restore the interrupt's core when it ends.
- [ ] **Linux IMU path, next**: SPI thread and the IMU's interrupts on one isolated core, the application thread on another; then the sensor's FIFO.
- [ ] **Serial through `epoll` on the engine thread** instead of one reader thread per port (owner, 2026-12-23; [SPEC-LINUX-HAL-03]).
- [ ] **AbstractX's Linux engine stopped after one sample** on its first start after a reboot (A7Z, once; not seen in six more runs).
- [ ] **E902: 13 us from data-ready to SPI start**: time each step and one register access, then shorten it.
- [ ] **A7Z flight setup**: fixed CPU speed if samples are lost without it (owner, 2026-12-23), heat protection stays on (`performance` keeps it), one core free. With the sample ring the timing was the same with either governor; confirm with a longer run.
- [ ] **Sample ring as a product path** ([SPEC-IMULAT-02] is a prototype through `/dev/mem`): own device tree node for the 4 KB, reader as an AbstractX Linux driver.
- [ ] **E906 auto read uses DMA for 15 bytes**; by [SPEC-E906-HAL-01] a transfer that fits the FIFO should use the FIFO. Measure both on the A5E.
- [ ] **Studio with the Cubie A7Z** (2026-12-23, live data works): make Connect start `e906_rpmsg_bridge.py studio` on the A7Z and name the right chips and pins; remove the made-up course and drift in live mode (`flight_plugin.py`, `cog_deg`); show an attitude once Linux computes one.
- [ ] **`gps_imu_app` on the E902 loses most IMU samples** (2026-12-23, Cubie A7Z): 8 kHz in, about 395 Hz at Linux, no compass or GPS packets seen. Decide its rate on a 200 MHz core without FPU (inav runs 1 kHz with no loss).
- [ ] **Pico IMU auto-DMA: DRDY never reaches GP20** (2026-11-03). With `[SPEC-IMU-03]` the producer no longer polls in auto mode, so the Pico `gps_imu_app` currently gets **0 IMU samples** until this is fixed. Done so far: one `PicoSpi` for SPI1 (the back end had a second instance and stole DMA completions, `[SPEC-PICO-HAL-02]`); `INT_CONFIG1 = 0x60` at >= 4 kHz (`[SPEC-IMU-01]`). Board facts: WHO_AM_I = 0x47 and all config registers read back; GP20 is SIO input, IE=1, rising-edge IRQ enabled on Core 1 (`PROC1_INTE=0x8`), but 3000 SWD samples are all low and the rising-edge latch never sets, before and after the `INT_CONFIG1` fix; no configured GPIO toggles except the CYW43 bus (GP24/25/29). Next:
  1. Check the wiring: IMU INT1 -> Pico GP20 (physical pin 26), common GND; scope or logic probe on INT1 at the IMU.
  2. If INT1 toggles at the IMU but not at GP20: wiring. If INT1 is flat: read `INT_STATUS` (0x2D) and `INT_SOURCE0` back over SPI after init; try `INT_CONFIG` latched mode and ODR 1 kHz (`0x06`), which worked on the E906.
  3. Then measure: IMU rate should equal the ODR; check `IoEngine::auto_overruns()` and `ingress_dropped()`.
- [x] **Pico core split** (2026-11-03, `[SPEC-ARCH-05]`, `[SPEC-PICO-CORE-01]`): Core 1 runs all of AbstractX, Core 0 runs only Wi-Fi; one frame ring per direction-of-data (telemetry, trace). Remaining: IMU rate with Wi-Fi joined is 2878/s vs 3933/s with no Wi-Fi (suspect XIP cache / bus contention, untested); DRDY auto-DMA path delivers nothing; OpenOCD `reset run` leaves Core 1 in the boot ROM (use `reset halt` + `resume`).
- [ ] **ESP32-P4 target is a stub** (141 lines; no io_processor/platform). Mark it as such in README/TODO.
- [ ] Trace flushes in `step()` do blocking `fwrite`+`flush` and UDP send in the loop (AGENTS.md §7).
- [ ] `targets/allwinner_e906/src/rpmsg.cpp` (502 lines) is not in the E906 CMake source list, so it is never compiled. (Toolchain paths fixed 2026-10-31, [SPEC-BUILD-01].)
- [x] RTL: Added cocotb testbenches for `asp_axi_lite_bridge`, `asp_imu_auto_dma`, `asp_dshot_core` (12M, 27M, 50M), and `asp_neopixel_core` (12M, 27M, 50M). Remaining: `asp_top` reset synchronizer, `asp_axi_dma`, `asp_ila_trace`, `asp_pwm_decoder`.
- [ ] Add a synthesis-level RTL check to CI: `yosys -p "read_verilog -sv <file>; proc; check -assert"` per module, plus `verilator --lint-only -Wall`.
- [x] `tools/audit_specs.py` and `tools/spectrace_drift.py` modernized: repository-wide multi-spec discovery, zero drift (100.0% spec-to-code coverage), and multi-format scanning across `.hpp`, `.cpp`, `.h`, `.c`, `.sv`, `.py`, `.dts`, `.dtso`, `.yaml`, `.yml`, `.ld`, `.S`, `.s`.
- [x] **SpecTrace Enterprise Requirements Engineering & Parity Engine**:
  - [x] **Device Tree & Config YAML Traceability (`[SPEC-AUDIT-08]`)**: Integrated `.dts`, `.dtsi`, `.dtso`, `.yaml`, `.yml` into scanner engines and pre-commit change reviews.
  - [x] **Requirement Derivation Hierarchy (`Refines: [SPEC-*]`) (`[SPEC-AUDIT-06]`)**: Requirements form a directed acyclic graph (DAG) linking system invariants down to tier-2 and application contracts (22 linked derivation nodes).
  - [x] **Formal Verification Methods (`Method: Test | Analysis | Inspection | Demonstration`) (`[SPEC-AUDIT-06]`)**: Formal compliance with DO-178C / ISO 26262 classifications.
  - [x] **Interactive Mermaid Traceability DAG Export (`--graph [TAG]`) (`[SPEC-AUDIT-07]`)**: Outputs visual dependency graphs connecting requirements to code locations, tests, and evidence verdicts.
  - [x] **OMG ReqIF XML Interchange (`--export-reqif <file.reqif>`) (`[SPEC-AUDIT-10]`)**: Exports requirements, hierarchy, methods, and implementation anchors into standard OMG ReqIF 1.0/1.2 XML for corporate ALM tools (DOORS, Polarion, Capra, StrictDoc).
  - [x] **Multi-Format Code Scanner Support**: Added `.s`, `.S`, and `.ld` comment scanning across audit engines.
- [ ] **Resync `targets/allwinner_e906/include/shm_ping_protocol.h`** after the cubie-a5e protocol change lands (2026-10-15: A55->E906 doorbell write removed because it never reached the E906 FIFO under UIO; SRAM sequence number only; E906->A55 doorbell coalesced). AbstractX keeps a verbatim copy for interoperability with cubie-a5e's Linux tools.
- [ ] Studio GUI shows hardcoded demo metrics (e.g. `coro_pool_used_bytes = 23040`, a fixed "23.4 µs overrun") next to live data; label simulated values.

## 🔍 Code Review Findings (2026-10-28)

Fixed (see `engineering_log.md` 2026-10-28; the upstream tracker EL-1027-NN in the 2026-10-27 entry covers the same review from the other PC):
- [x] `when_any`: a loser that never started was detached and never freed (~128 B per call; pool exhausted after ~470 calls, then a null-handle segfault). `Task::detach()` now destroys never-started tasks ([SPEC-ARCH-11]).
- [x] `Semaphore`: a waiter woken by `release()` also took the next permit, so two releases woke it once ([SPEC-ARCH-10]).
- [x] Awaiting an empty `Task` (pool exhausted) now reports and traps ([SPEC-ARCH-09]).
- [x] Three copied io_processors replaced by `IoEngine` ([SPEC-ARCH-13]). Bugs that went with them: tx buffer (32 B) clocked for up to 64 B; host `tx_len` (<= 255) used as the offset into a 64 B rx buffer; one shared buffer and `active_auto_ch_` for all channels; a trigger restarting a DMA in flight; config rewritten while the ISR read it; E906 started every auto channel on any edge; E906/Pico answered no SPI/I2C/GPIO bridge request (bridge TLPs are MemRead/MemWrite and hit the virtual-BAR branch first); Linux SPI window check could never match; Pico auto-DMA completion was never called; GPIO `1 << pin` with pin >= 32.
- [x] Linux `SpiWorker`: unequal tx/rx buffers let spidev overflow rx (now `InvalidArgument`); `speed_hz_` raced with the worker; `stop()` stranded queued requests (9/200 rounds; now completed `Cancelled`, also `I2cWorker`).
- [x] E906 `Spi1::start_dma_transfer`: a second caller overwrote the in-flight LLI and callback; now refused. (The same bug in `Uart2::write_async_dma` / `AsyncTxAwaiter` went away with UART2, removed upstream in `15f125c`.)
- [x] Pico 2 W did not compile: `MpscRingBuffer<uint8_t, 512>` exceeded ETL's small memory model; the model now follows the capacity.
- [x] `UartRxRing` / `TriggerRing` lost wakes (store->load handshake without a seq_cst fence; `sim_test_uart_rx_ring` hung ~1% of runs, TSan silent). Fenced ([SPEC-HAL-10], [SPEC-HAL-13]); `sim/test_wake_handshake.cpp`; `boundary_review.py` now checks waiter slots (`HANDSHAKE`). E906 `Uart2::AsyncRxPacketAwaiter` had the same race (UART2 removed upstream, `15f125c`); dead E906 `Timer::set_compare` path removed; FreeRTOS soft-IRQ enable order; bounded `Trace::putc` LSR spin.
- [x] Eleven sim tests ran with `assert()` compiled out (host Release `-DNDEBUG`); `-UNDEBUG` for sim/tests/examples and `sim_test_asserts_live` guard.
- [x] All 22 shared variables without an ownership note answered (`boundary_review.py --check`: 0 missing, 0 handshakes).
- [x] E906 Release was really `-O3` (CMake appends its default after `*_RELEASE_INIT`); `e906_repl_app` overflowed SRAM_FAST by 6,256 B at `c5a1eaa`. The toolchain now seeds `-O2`; all E906 apps link (`e906_repl_app` SRAM_FAST 97.3%). **Not run on the board yet.**

Open:
- [x] Board run of the `-O2` E906 firmware (2026-10-28): 31 passed, 2 failed (both fail on the previous firmware too), 2 skipped (bench). Found and fixed: no RPMsg channel announced since `d8bcbac` (firmware refused the board's DDR `vdev@48000000` pool, [SPEC-E906-IPC-02]).
- [ ] Board: `test_streamer_keeps_running_with_heartbeat` fails with "NMEA sentences failed their checksum" (also on the 2026-10-24 firmware): UART3 GPS stream corrupt after ~25 s (DMA ring overrun? baud?). Investigate on the board.
- [ ] Board: `test_profiler_and_timeline_when_idle` fails, "1021 idle spans: sample interrupts woke the loop" (1028 on the 2026-10-24 firmware): profiler sample interrupts end the idle wait ([SPEC-E906-IRQ-06]).
- [ ] Board: `e906_bench_app` ran on 2026-10-29 (`R` + echo + `A`, exit 0); still to run: `e906_freertos_app`, and the rest of EL-1027-30 (serial_loopback on header pins, TWI1 new CCR).
- [ ] E906 SRAM_FAST budget for `e906_repl_app` in `[SPEC-E906-MEM-01]` (EL-1027-29).
- [x] `delay_*` / `sleep_*` / `wait_until` moved to `examples/hand_clocked.hpp` (they keep no handle); TimerService removed; refused timer sleep reports `Error`; lint check for dropped handles ([SPEC-ARCH-10]).
- [x] `CoroutineIoEngine::poll_completions()` posts through the Dispatcher; second stream waiter refused; lint check 6 (every `.resume()` needs a `// resume:` reason) ([SPEC-ARCH-10]).
- [x] Pico 2 W cross-core lock: `SmpInterruptLock` (per-core depth/saved state + shared spinlock), `_from_isr` paths locked on SMP, `ABSTRACTX_SMP_CORES=2` on the Pico ([SPEC-ARCH-01]); `sim/test_smp_lock.cpp`. Not run on RP2350 silicon.
- [x] `inav_e906_app` removed upstream (`2b3970a`, EL-1027-02). Was: no `SPECIFICATION.md`; links `malloc`/`strtod` (`atof` in the NMEA parser); `now_ns = ticks * 1000` (24 MHz ticks, ~24x off); its own ICM-42688 / compass / GPS drivers duplicate `applib/` and are not `IImuDriver`/`IMagDriver`; superloop with blocking SPI/I2C and `delay_ms`.
- [ ] `e906_repl_app` already links `_malloc_r` / `free` (also in the 2026-10-25 build): find the caller. Same as EL-1027-31 (deferred by the project owner, 2026-10-27).
- [x] Fixed upstream (`2b3970a`, `75001f8`, `15f125c`; EL-1027-03..05, -10): one TWI driver, one UART3 driver. Was: E906 drivers duplicated: UART3 in `platform.cpp`, `e906_periph.cpp` and INAV `GpsUartDriver`; TWI1 in three places. `platform.cpp` `E906Twi1Driver` sets PB0/PB1 function 4 (UART2's pins) and a 200 kHz divider; the tested `e906_periph.cpp` uses PB4/PB5 function 2, `0x12` for 400 kHz. `E906Uart3Driver::write_byte` spins on LSR with no bound.
- [ ] DShot register map: `pcie_bar_map.hpp` `reg::esc` puts Motor1 at 0x08 (RTL: throttles at 0x10..0x1C, no telemetry registers); `asp_tlp64.h` `ASP_ADDR_DSHOT_BASE` 0x40000300 is the PWM decoder (RTL DShot is 0x40000200). `check_register_parity.py` does not cover it.
- [ ] PIO / ESC pin mux (in progress upstream as EL-1027-20, [SPEC-PIO-*]; check `rtl/pio/SPECIFICATION.md` before working on it): `asp_top` leaves `u_pio_tile.o_gpio_out` / `o_gpio_pindir` unconnected; motor pins are output-only from `asp_dshot_core` (no output enable, no DShot / serial passthrough / PIO select register, no bidirectional DShot receive); Zynq top has no PIO; no C++ driver for DShot, PIO or the mux. Spec the pin-ownership state machine first (`rtl/pio/SPECIFICATION.md`, Tang Nano 20K and Zynq specs).
- [x] PIO tile moved to its own repo, [pio2](https://github.com/tcmichals/pio2) (2026-10-29), used here as the `rtl/pio` submodule: RTL, programs, `[SPEC-PIO-*]` spec, cocotb tests, pioasm/DShot tools. PIO work (incl. the pin mux above and the visual debugger, `rtl/pio/docs/debugger.md`) continues there.
- [ ] Other PC: rtl/pio is now a submodule; port any local PIO changes made since `559022f` to pio2 before pulling.
- [x] pio2 tile register port is AXI4-Lite: AbstractX connects through `rtl/asp_pio_wrap.sv` (Wishbone classic -> ZipCPU `wbm2axilite` -> tile, [SPEC-TLP-05]); third-party licenses in `docs/THIRD_PARTY.md`. Clone with `--recurse-submodules` (nested `rtl/pio/third_party/`).
- [ ] Python duplicates: `flight_sensors.py`, `sensor_contract.py` exist in `applib/python/drivers/` and `apps/e906_repl_app/`. Linux `spi_worker.hpp` / `hal_uart.cpp` embed ICM-42688 / UBX simulators in the target HAL (move to `sim/`).
- [x] ESP32-P4 stubs refuse (SPI/mailbox `NotSupported`, sleep `Error`; timer stub was abstract) ([SPEC-ESP32P4-HAL-00], `sim/test_esp32p4_stubs.cpp`).
- [ ] **ESP32-P4: can it fly and record video at once?** Undecided, no numbers. Test and result table: `docs/tier3_targets/hardware/ESP32P4_WAVESHARE_WIFI6_AND_ERRATA_SPEC.md` section 7. First: read the chip revision of the owner's board, install ESP-IDF.
- [ ] ESP32-P4: set `ABSTRACTX_SMP_CORES=2` + `abstractx_core_id()` when both cores share queues; no ESP-IDF build has been run.
- [ ] SpecTrace (EL-1027-32): 65 `@verifies` claims after the merge with upstream with no test behind them (`--check-verifies`); `audit_specs.py` only reads `docs/DESIGN_SPECIFICATION.md` (47 of 221 requirements).

---

## 🎯 Staged Hardware Bring-up & Field Testing Roadmap

### Zynq-7000 AbstractX IMU Validation Proof of Concept

* [x] Implement the shared ICM-42688-P test suite and selectable
  Linux GPIO-event → spidev / AbstractX PL DRDY → SPI → Auto-DMA backends
  specified in
  [`hw/zynq7000/testApps/imu_backend_validation_poc/SPECIFICATION.md`](hw/zynq7000/testApps/imu_backend_validation_poc/SPECIFICATION.md).
  Host unit tests and the focused AbstractX IMU Auto-DMA RTL regression are in
  place; hardware validation remains open.
* [ ] Verify the board-specific PS GPIO line for IMU DRDY and a safe way to
  route the same sensor between PS SPI1 and PL SPI.
* [ ] Run both backends on the same board, sensor, configuration, and duration;
  preserve JSON results and report sample loss, latency, throughput, and CPU
  cost.
* [ ] Write the accompanying article only after real measurements exist.

Target execution follows a 3-stage validation progression:

### Stage 1 (Recommended First Baseline): Raspberry Pi Pico 2 W (RP2350)
* **Detailed Guide**: [`apps/gps_imu_app/platforms/pico2w/HOWTO.md`](apps/gps_imu_app/platforms/pico2w/HOWTO.md)
* **Rationale**: Single address space (520 KB SRAM), zero OS/kernel layers, instant flashing (~2s via Picoprobe SWD / UF2). Ideal for isolating and proving C++20 coroutine rate loops and sensor drivers first.
* [ ] Wire ICM-42688-P (SPI1 GP10-GP13, DRDY GP20) and U-Blox GPS (UART0 GP0/GP1).
* [ ] Build target:
  ```bash
  cmake -B build-pico2w -S . -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/arm-none-eabi.cmake -DABSTRACTX_TARGET=pico2w -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=pico2_w -DWIFI_SSID="YourNetwork" -DWIFI_PASSWORD="YourPassword"
  cmake --build build-pico2w --target gps_imu_app -j$(nproc)
  ```
* [ ] Flash `gps_imu_app.uf2` via USB BOOTSEL or SWD probe.
* [ ] Validate Core 0 (CYW43439 Wi-Fi UDP port 9870 telemetry stream) and Core 1 (C++20 coroutine Mahony fusion).
* [ ] Verify live CTF 1.8 frames in `abstractx_studio.py`.

### Stage 2 (High-Throughput Microcontroller): Espressif ESP32-P4
* **Detailed Guide**: [`apps/gps_imu_app/platforms/esp32p4/HOWTO.md`](apps/gps_imu_app/platforms/esp32p4/HOWTO.md)
* **Rationale**: High-compute dual-core 400 MHz RISC-V with hardware FPU in a pure microcontroller environment (no Linux complexity). One-cable USB-Serial-JTAG debugging.
* [ ] Complete ESP-IDF HAL platform bindings (`targets/esp32p4/`) for SPI2 GDMA auto-burst and I2C0.
* [ ] Build and flash via `idf.py -p /dev/ttyACM0 flash monitor`.
* [ ] Validate 8 kHz IMU GDMA rate and Wi-Fi/Ethernet telemetry egress.

### Stage 3 (Heterogeneous Linux AMP): Radxa Cubie A5E (Allwinner A527 / E906)
* **Detailed Guide**: [`apps/gps_imu_app/platforms/allwinner_e906/HOWTO.md`](apps/gps_imu_app/platforms/allwinner_e906/HOWTO.md)
* **Rationale**: Production hybrid architecture (Linux flight supervisor on Cortex-A55 + hard real-time I/O reactor on XuanTie E906 RISC-V).
* [ ] Deploy compiled `cubie_a5e_e906_overlay.dtbo` to `/boot/dtb/overlay/`.
* [ ] Configure `/boot/config.txt`:
  ```text
  dtoverlay=cubie_a5e_e906_overlay
  cmdline=uio_pdrv_genirq.of_id=generic-uio clk_ignore_unused
  ```
* [ ] Verify onboard AIC8800 Wi-Fi 6 comes up (`wlan0`) via MMC1 power regulators.
* [ ] Copy `build-e906/apps/e906_coprocessor/e906_coprocessor.bin` to `/lib/firmware/` and launch via RemoteProc:
  ```bash
  echo "e906_coprocessor.bin" > /sys/class/remoteproc/remoteproc0/firmware
  echo start > /sys/class/remoteproc/remoteproc0/state
  ```
* [ ] Validate shared SRAM A3 (`0x07280000`) lock-free rings and MSGBOX doorbells.

---

## 📋 Completed Milestones

- [x] **Milestone 6**: Universal Cross-Platform HAL, I2C, Atomic GPIO TLP & Single `gps_imu_app` (2026-09-11)
- [x] **Milestone 5**: 64-Bit Master Timestamp, PCIe Identity, 4-Channel DShot & Python VIP (2026-08-11)
- [x] **Milestone 4**: DShot150/300/600 & NeoPixel IP Cores on Wishbone Switch Fabric (2026-08-11)
- [x] **Milestone 3**: Portable Flight Stack & Decoupled PCIe Architecture (2026-08-11)
- [x] **Milestone 2**: QMTECH Zynq-7020 Bring-up Pivot & Early Bitstreams (2026-08-10)
- [x] **Milestone 1**: Initial Project Setup, Dual-License Model, and AXIS Pipeline Migration (2026-04-19)

- [ ] **FPGA I/O split (owner decision 2026-11-11, flight `[SPEC-FLIGHT-08]`):** pio2 only on the Zynq-7020 (AXI4-Lite, pio2 DMA over HP0, [SPEC-ZYNQ-07]); every other FPGA (Tang Nano 9K / 20K, Primer 20K, CYC1000) uses the Wishbone framework in [abstractx-fpga](https://github.com/tcmichals/abstractx-fpga) (TLP router, `asp_wishbone_master`, DShot / IMU auto-DMA / PWM decode / UART / NeoPixel / sys blocks, SPI front end; simulation only) because pio2's logic size does not fit.
  - [x] Docs and specs aligned (2026-11-11, no file deleted): README; `AGENTS.md` section 11 (scope of "No Wishbone", which FPGA uses what) and section 6 item 4; `.agents/rules/silicon-api-atlas.md` section 5; `[SPEC-TLP-04]`, `[SPEC-TLP-07]` scope notes, the `[SPEC-ARCH-14]` platform table and the ICM-42688-P note in `docs/DESIGN_SPECIFICATION.md`; `[SPEC-ZYNQ-07]` scope ("the FPGA" = Zynq PL); `hw/tang_nano20k/SPECIFICATION.md` superseded banner and `[SPEC-TN20K-03]`; `TLP_BUS_SPECIFICATION.md` section 2; the 2026-11-05 "superseded in part" notes in `FCPROTOCOL_SPECIFICATION.md`, `ASP_SPI_TRANSPORT.md`, `ASP_PROTOCOL.md`, `ABSTRACTX_SWITCH_FABRIC_ARCHITECTURE.md`; `IMU_AUTO_DMA_IP_SPEC.md`; `AbstractX.md`; `docs/README.md`; `docs/articles/README.md`; `rtl/README.md` (generator `tools/spec_to_doc.py`); the accelerator-split SVG regenerated from its `.diagram.yaml` (Tang Nano box = Wishbone cores, abstractx-fpga; Zynq box = pio2).
  - [x] Superseded non-Zynq RTL deleted (owner, 2026-12-29): the SPI-link top, its SPI front end, the AXI-Stream FIFO, the Tang / Primer / CYC1000 tops, their tests, skills and documents.
  - [ ] **Merge abstractx-fpga `rc-decoder` into its `main`**: the branch (`9fdd750`) is little-endian and has `tang_nano20k_link` and `[SPEC-TLP-LINK-01]`, which `apps/fpga_link_app` and `TLP_BUS_SPECIFICATION.md` chapter 3 name. `main` (`ef10493`) is still big-endian and has neither, so it does not work with this repository.
  - [ ] **Test lost with it**: no test covers `rtl/asp_pio_pins.sv` or router, control plane and PIO tile together ([SPEC-TLP-07]). Write one for the Zynq fabric (a small test top without the PS7).
  - [ ] Still stale, not part of this pass: Wishbone mentions for the Zynq in `hw/zynq7000/DEVICE_TREE_CONFIGURATION.md` (line 71) and `hw/zynq7000/qmtech_zynq7020/README.md` (Zynq has no Wishbone since 2026-11-05); `rtl/README.md` says an unmapped access returns data 0 while [SPEC-TLP-07] says DECERR.

- [ ] **Targets, found while writing `targets/SPECIFICATION.md` (2026-12-29)**: (1) `TriggerMode::Timer` is now refused in `init_channel()` on Linux, E906, E902, and Pico 2 W (`2026-12-31`) until hardware timer triggers are implemented ([SPEC-TGT-07]); (2) [SPEC-ARCH-14] "never per sample" against [SPEC-ARCH-18], which sends samples to Linux: owner decision.
