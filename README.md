# AbstractX: C++20 Coroutine Runtime for Coprocessors, Small FPGAs, and Linux

<p align="center">
  <img src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/media/end_to_end_walkthrough.gif" alt="AbstractX Co-Design Walkthrough" width="100%" />
</p>

<p align="center">
  <strong>Freestanding C++20 Coroutines • Static Frame Pool • On-Chip Coprocessor &amp; Optional FPGA I/O • 64B TLP &amp; CTF 1.8 • AbstractX Studio</strong>
</p>

<p align="center">
  <a href="docs/SYSTEM.md"><img src="https://img.shields.io/badge/System%20Overview-SYSTEM.md-0284c7.svg" alt="System Overview"></a>
  <a href="#abstractx-studio"><img src="https://img.shields.io/badge/Studio-Observability%20%26%20Plugins-0f766e.svg" alt="AbstractX Studio"></a>
  <a href="#measured-on-real-silicon"><img src="https://img.shields.io/badge/Measured-Cubie%20A5E%20%2F%20A7Z-success.svg" alt="Measured on Real Silicon"></a>
  <a href="#quickstart"><img src="https://img.shields.io/badge/Quickstart-Build%20%26%20Test-brightgreen.svg" alt="Quickstart"></a>
  <a href="AbstractX.md"><img src="https://img.shields.io/badge/Architecture-AbstractX.md-blue.svg" alt="Architecture"></a>
  <a href="docs/SPECTRACE_GUIDE.md"><img src="https://img.shields.io/badge/SpecTrace-Guide-purple.svg" alt="SpecTrace"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3%20%2F%20Commercial-yellow.svg" alt="License"></a>
</p>

> **Start here:** [`docs/SYSTEM.md`](docs/SYSTEM.md) (top-down map) • [Engineering Overview (2026-12-31)](docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.md) • [AbstractX Studio](#abstractx-studio) • [Quickstart](#quickstart) • [All Docs (`docs/README.md`)](docs/README.md)

---

## On-Chip Real-Time Core First; Offload to an FPGA Only When Needed

Linux is poor at per-sample sensor timing: `spidev`, `i2c-dev`, and GPIO interrupts add syscalls and scheduling jitter to every read. AbstractX keeps Linux off sensor buses entirely ([`[SPEC-ARCH-14]`](docs/DESIGN_SPECIFICATION.md); chip by chip in [`targets/SPECIFICATION.md`](targets/SPECIFICATION.md)).

**Use the idle real-time core already on your SoC first** (Allwinner T527 E906 or A733 E902 loaded via `remoteproc`, or a $5 Pico 2 RP2350): a device-tree overlay reserves the buses, interrupts, and shared SRAM ring so freestanding C++20 coroutines run bare-metal with no RTOS, Docker layer, or RPC daemon. Linux reads fused state and telemetry in blocks from shared memory. **Only add a small FPGA** ([`abstractx-fpga`](https://github.com/tcmichals/abstractx-fpga)) when you outgrow hardware timers, need more simultaneous exact-timing I/O channels, or want hardware-enforced safety interlocks — and on Zynq-7020, run the [`pio2`](https://github.com/tcmichals/pio2) tile over AXI/UIO.

| Tool | What it does | How AbstractX differs |
| :--- | :--- | :--- |
| **FreeRTOS / Zephyr** | Preemptive RTOS with per-task stacks and kernel scheduling | Not an RTOS: stackless C++20 coroutines on one shared stack with a static frame pool (0 B heap in core). Runs bare-metal, inside one FreeRTOS task, or in a Linux event loop. |
| **Linux `spidev` / `i2c-dev`** | Kernel drivers called from user space per transfer | Keeps Linux off per-sample interrupts; a coprocessor or FPGA owns the buses and writes blocks to shared SRAM. |
| **Arduino UNO Q (Linux + MCU)** | Qualcomm Linux MPU + separate STM32 MCU running Zephyr, an RPC bridge, and App Lab | Same Linux-plus-real-time-core split, but runs bare-metal on the internal RISC-V core already on the SoC (adding a small Dual-SPI FPGA only if needed) over shared SRAM and fixed 64B packets. |
| **ROS 2 / MAVLink** | High-level robotics/vehicle messaging middleware | Sits below the application stack; handles deterministic bus I/O, fixed 64-byte packets (`Tlp64`), and sub-µs tracing. |
| **Flight stacks (INAV / ArduPilot)** | Complete autopilot firmware | Not a flight controller. Domain stacks such as `inav-real` run on top and plug into AbstractX Studio externally. |

![AbstractX accelerator split: sensors and actuators are driven only by an I/O accelerator per platform (Pico 2 W core 1, an ESP32-P4 core, the XuanTie E906, pio2 on the Zynq, Wishbone cores on the Tang Nano), which hands results to the coroutines on the same core, the app core, Linux or the SPI-link host; only the E906 DRDY-to-DMA path is measured today](docs/articles/assets/abstractx-accelerator-split.svg)

**Status (2026-12-31):**
* **Cubie A5E (T527, E906):** DRDY edge → DMA started ~5.9 µs, consumer coroutine ~31 µs avg (10,000 samples @ 1 kHz, [`e906_imu_drdy_baremetal.json`](docs/verification/evidence/e906_imu_drdy_baremetal.json)). Zero-heap enforced in CI across all 8 E906 images (`[SPEC-E906-MEM-03]`).
* **Cubie A7Z (A733, E902 + Tang Nano 20K):** 4 kHz IMU + compass + GPS over shared memory with 0 sample loss under 7-core load (max 0.25 ms late vs 3.1 ms over RPMsg). Dual-SPI FPGA link, registers, and LED strip verified on hardware (2026-12-25). `gps_imu_app` on E902 still drops samples at 8 kHz (`TODO.md`).
* **Pico 2 W (RP2350):** Core split ran on hardware (2026-11-03); DRDY auto-DMA is open (`TODO.md`).
* **Zynq-7020 (`pio2`) & ESP32-P4:** Zynq `pio2` path is specified/simulated; `targets/esp32p4` is a stub.

### Shared Tooling & Docs

Across `AbstractX`, `abstractx-fpga`, `pio2`, and `abstractx-pico2-offload`, every target shares one 64-byte packet format (`Tlp64`), one register-map schema (`cores/*.json`), and repo-checked tooling: [`pio2sv`](https://github.com/tcmichals/abstractx-fpga/blob/main/docs/pio2sv-walkthrough.md) compiles RP2040/RP2350 `.pio` programs ahead of time into fixed-function Wishbone SystemVerilog FSMs (no programmable PIO engine in silicon), **SpecTrace** (`tools/spectrace_matrix.py`) enforces `[SPEC-*]` → `@impl` → `@verifies` with zero drift, **diagrams-as-code** (`tools/render_diagrams.py`) compiles declarative `.diagram.yaml` files into verified `.svg` diagrams alongside RTL and docs, and **AbstractX Studio** inspects traces, 64B TLP packets, and live `pio2sv` Verilator waveforms in one UI. See [`docs/SYSTEM.md`](docs/SYSTEM.md) and [`docs/SPECTRACE_GUIDE.md`](docs/SPECTRACE_GUIDE.md).

---

## Architecture at a Glance

1. **Stackless C++20 Coroutines, Zero Heap**: compiler-generated state machines run on one shared startup stack (8 KB on E906) with coroutine frames in a static `.bss` pool (10.20 µs full yield round trip at 200 MHz; 11,688 B less static RAM than FreeRTOS on the same benchmark, [Part 4](docs/articles/linux-vs-freertos-vs-abstractx/README.md)). Zero-heap is CI-enforced on all 8 E906 images (`[SPEC-E906-MEM-03]`).
2. **Primary-Paced Multi-Rate Sensors**: boot buses in parallel with `when_all`, then let the fastest sensor (8 kHz IMU) pace fusion while draining slower channels non-blockingly:
   ```cpp
   auto [imu_ok, mag_ok, gps_ok] = co_await coro::when_all(
       imu.init_async(), mag.init_async(), gps.init_async());
   while (true) {
       estimator.predict(co_await g_imu_channel.pop());
       MagSample mag; while (g_mag_channel.try_pop(mag)) estimator.update_mag(mag);
       GpsFix gps;    while (g_gps_channel.try_pop(gps)) estimator.update_gps(gps);
   }
   ```
3. **Bare-Metal MicroPython on E906**: interactive bring-up REPL with native DMA bindings in a quarantined SRAM partition (T527; does not fit the A733 E902's 128 KB). Prototype in Python, then port to C++20 coroutines ([Part 5](docs/articles/micropython-on-e906/README.md)).
4. **FPGA Offload (`pio2` / `abstractx-fpga`)**: On Zynq-7020, [`pio2`](rtl/pio/README.md) runs RP2040/RP2350 PIO programs over AXI4-Lite + DDR UIO rings ([`[SPEC-ZYNQ-07]`](hw/zynq7000/qmtech_zynq7020/SPECIFICATION.md)). On small FPGAs (Tang Nano 9K/20K, BRS-100), [`abstractx-fpga`](https://github.com/tcmichals/abstractx-fpga) uses `pio2sv`-compiled Wishbone cores behind a 32-bit AXI-Stream TLP link, Wishbone B4 Pipelined bus, Smart/Auto-DMA, and BareCTF trace (`[SPEC-TLP-07]`, [`rtl/README.md`](rtl/README.md)).

<a id="abstractx-studio"></a>
5. **AbstractX Studio**: single workbench for live CTF 1.8 timing swimlanes, click-to-source (`__FILE__:__LINE__`), IEEE 802.3 CRC32 64B TLP inspection, headless CI summaries (`tools/profile_report.py`), and external plugins via `AbstractXStudioPlugin` (`--plugin` / `--discover-plugins`, [`tools/visualizer/SPECIFICATION.md`](tools/visualizer/SPECIFICATION.md), [`tools/visualizer/USER_PLUGIN_SPECIFICATION.md`](tools/visualizer/USER_PLUGIN_SPECIFICATION.md)).

<p align="center">
  <img src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/articles/micropython-on-e906/assets/studio-timeline.png" alt="AbstractX Studio Timeline Swimlanes" width="88%" />
  <br/>
  <em>XuanTie E906 200 MHz cycle-clock swimlanes: idle <code>wfi</code>, coroutine windows, and IRQ ticks. Walkthrough: <a href="docs/articles/micropython-on-e906/README.md#7-watching-the-e906-work-abstractx-studio">Studio Timeline Case Study</a> • <a href="docs/articles/A7Z_IMU_LATENCY.md">A7Z IMU Latency</a> • <a href="docs/articles/GITHUB_NATIVE_EMBEDDED_OBSERVABILITY.md">MemBrowse &amp; Observability</a>.</em>
</p>

```bash
python3 tools/visualizer/abstractx_studio.py --sim                                    # no hardware required
python3 tools/visualizer/abstractx_studio.py --port 9870                              # live stream
python3 tools/visualizer/abstractx_studio.py --no-builtin-flight --plugin /path/to/studio_plugin.py
python3 tools/profile_report.py capture.ctf                                           # headless CI summary
```

---

## Measured on Real Silicon

Measured on **Radxa Cubie A5E** (XuanTie E906 @ 200 MHz, 2026-10-31). Evidence: [`e906_bench_abstractx_stallfix_20261031.json`](docs/verification/evidence/e906_bench_abstractx_stallfix_20261031.json), [`e906_bench_freertos_stallfix_20261031.json`](docs/verification/evidence/e906_bench_freertos_stallfix_20261031.json), [`e906_imu_drdy_baremetal.json`](docs/verification/evidence/e906_imu_drdy_baremetal.json); write-ups in [Part 4](docs/articles/linux-vs-freertos-vs-abstractx/README.md) and [Part 6](docs/articles/sensor-placement-t527/README.md).

| Metric (E906, 200 MHz) | AbstractX alone | AbstractX on FreeRTOS |
| :--- | :--- | :--- |
| Yield round trip (avg) | 2,040 cycles (10.20 µs) | 2,044 cycles (10.22 µs) |
| Soft-IRQ handler (avg) | 235 cycles (1.18 µs) | 253 cycles (1.27 µs) |
| Interrupt → waiting coroutine runs (avg) | 2,847 cycles (14.2 µs) | 2,998 cycles (15.0 µs) |
| RPMsg echo, 496 B messages | 2.97 MB/s, max 370 µs | 2.92 MB/s, max 382 µs |
| Static RAM (`.data` + `.bss`) | 25,984 B | 37,672 B |
| Coroutine frame pool high water | 448 B | 448 B |
| IMU DRDY edge → DMA started (avg, 10k samples) | ~5.9 µs | not measured |
| IMU DRDY edge → consumer coroutine (avg) | ~31 µs | not measured |

**Linux vs E906 under `stress-ng` load (2026-10-31):** PREEMPT_RT A55 timer → SCHED_FIFO wake climbed from 29 to **122 µs** worst case (`cyclictest`, [`linux_cyclictest_20261031.json`](docs/verification/evidence/linux_cyclictest_20261031.json)); E906 interrupt → coroutine stayed at **18.5 µs** worst case ([`e906_bench_abstractx_linuxload_20261031.json`](docs/verification/evidence/e906_bench_abstractx_linuxload_20261031.json)).

---

## Target Platforms

| Target | Architecture | I/O Accelerator | Results To | Status |
| :--- | :--- | :--- | :--- | :--- |
| **Raspberry Pi Pico 2 W** | Dual Cortex-M33 @ 150 MHz | Core 1 drivers + DMA + IRQs | Core 1 coroutines; Core 0 Wi-Fi | Core split ran 2026-11-03; DRDY auto-DMA open |
| [**Radxa Cubie A5E**](https://github.com/tcmichals/cubie-a5e) | Cortex-A55 + XuanTie E906 | E906 + DMA | Linux over RPMsg | Built; DRDY → DMA ~6 µs measured |
| **Radxa Cubie A7Z** | Cortex-A76/A55 + XuanTie E902 (no FPU) | E902, 128 KB SRAM | Linux over SHM or RPMsg | 4 kHz IMU / mag / GPS; Tang Nano 20K SPI link verified |
| **Espressif ESP32-P4** | Dual RISC-V @ 400 MHz | One core + GDMA | Other core | Stub |
| **QMTech Zynq-7020** | Cortex-A9 + FPGA | `pio2` (PIO + DMA) + RT A9 | Linux over UIO rings | Specified, not built |
| **Tang Nano 9K / 20K, BRS-100** | Small FPGA, external host | Wishbone / `pio2sv` ([`abstractx-fpga`](https://github.com/tcmichals/abstractx-fpga)) | Pico or E906 over SPI | Simulated; Nano 20K SPI/LEDs verified on A7Z |
| **Desktop SITL** | Linux x86_64 / AArch64 | Simulated buses, epoll | Same process | Runs host test suite |

---

## Quickstart

Do **not** use `git clone --recursive` (MicroPython has ~40 unused nested submodules). Fetch only the four required submodules (`etl`, `micropython`, `FreeRTOS-Kernel`, `rtl/pio`):

```bash
git clone https://github.com/tcmichals/AbstractX.git && cd AbstractX
git submodule update --init
git submodule update --init --recursive rtl/pio
./tools/setup_venv.sh && source .venv/bin/activate

./tools/gate.sh                                      # host + ASan/UBSan + TSan + core checks
cmake --preset e906 && cmake --build build_e906 -j --target e906_repl_app
cmake --preset e902 && cmake --build build_e902 -j   # Cubie A7Z (A733)

python3 tools/audit_specs.py && python3 tools/audit_boundaries.py && python3 tools/check_queue_concurrency.py
```

In the Google `repo` `flight` workspace, `AbstractX` is **Layer 0** — downstream repos consume its headers, SpecTrace tools, and Studio SDK via `ABSTRACTX_PATH` (see [`docs/SYSTEM.md`](docs/SYSTEM.md#8-multi-repo-workspace-flow-google-repo--abstractx_path)). Cross-compilers resolve from `~/.tools/` or `RISCV_TOOLCHAIN_PREFIX` / `ARM_TOOLCHAIN_PREFIX` (`[SPEC-BUILD-01]`).

---

## Docs & Articles

* **Core Specifications:** [`docs/README.md`](docs/README.md) (full reading order) • [`docs/SYSTEM.md`](docs/SYSTEM.md) • [`AbstractX.md`](AbstractX.md) • [`docs/ARCHITECTURE_AND_EXTENSIBILITY.md`](docs/ARCHITECTURE_AND_EXTENSIBILITY.md) • [`docs/DESIGN_SPECIFICATION.md`](docs/DESIGN_SPECIFICATION.md) • [`targets/SPECIFICATION.md`](targets/SPECIFICATION.md) • [`docs/SPECTRACE_GUIDE.md`](docs/SPECTRACE_GUIDE.md) • [`rtl/README.md`](rtl/README.md) • [`rtl/pio/README.md`](rtl/pio/README.md)
* **Overview & Hardware Bring-Up:** [Engineering Overview (2026-12-31)](docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.md) • [Sensor to C++20 Driver](docs/articles/INTRO_ABSTRACTX_HETEROGENEOUS_DEVELOPMENT.md) • [Straight-Line Async on Pico 2 W](docs/articles/gps-compass-straight-line-async/README.md) • [E906 MicroPython & Studio](docs/articles/micropython-on-e906/README.md) • [A7Z IMU Latency](docs/articles/A7Z_IMU_LATENCY.md) • Hackster XuanTie E906: [Part 1](https://www.hackster.io/MichalsTC/unlocking-the-xuantie-risc-v-core-on-allwinner-t527-part-1-976063) • [Part 2](https://www.hackster.io/MichalsTC/bringing-up-heterogeneous-risc-v-on-allwinner-socs-part-2-53deb8) • [Part 4 (Benchmarks)](docs/articles/linux-vs-freertos-vs-abstractx/README.md) • [Part 6 (Sensor Placement)](docs/articles/sensor-placement-t527/README.md)
* **FPGA & Verification:** [Polymorphic Silicon (Zynq-7020)](docs/articles/PCIE_AXI_STREAMING_ARCHITECTURAL_LESSONS.md) • [Scalable X-Fabric](docs/articles/SCALABLE_X_FABRIC_4K_TO_BIG.md) • [Agentic Co-Design & SpecTrace](docs/articles/AGENTIC_AI_AND_RAG_COMPARISON.md) • [GitHub-Native Observability & MemBrowse](docs/articles/GITHUB_NATIVE_EMBEDDED_OBSERVABILITY.md) • [`pio2sv` Walkthrough (`abstractx-fpga`)](https://github.com/tcmichals/abstractx-fpga/blob/main/docs/pio2sv-walkthrough.md)

<p align="center">Licensed under <strong>GPLv3</strong> (Commercial licensing available) • Created by Tim Michals.</p>
