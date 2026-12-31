# AbstractX: C++20 Coroutine Runtime for Coprocessors, Small FPGAs, and Linux

<p align="center">
  <img src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/media/end_to_end_walkthrough.gif" alt="AbstractX Co-Design Walkthrough" width="100%" />
</p>

<p align="center">
  <strong>Freestanding C++20 Coroutines • Static Frame Pool • Coprocessor &amp; FPGA I/O • 64-Byte TLP &amp; CTF 1.8 • AbstractX Studio</strong>
</p>

<p align="center">
  <a href="docs/SYSTEM.md"><img src="https://img.shields.io/badge/System%20Overview-SYSTEM.md-0284c7.svg" alt="System Overview"></a>
  <a href="#abstractx-studio"><img src="https://img.shields.io/badge/Studio-Observability%20%26%20Plugins-0f766e.svg" alt="AbstractX Studio"></a>
  <a href="#quickstart"><img src="https://img.shields.io/badge/Quickstart-Build%20%26%20Test-brightgreen.svg" alt="Quickstart"></a>
  <a href="#measured-on-real-silicon"><img src="https://img.shields.io/badge/Measured-Cubie%20A5E%20%2F%20A7Z-success.svg" alt="Measured on Real Silicon"></a>
  <a href="AbstractX.md"><img src="https://img.shields.io/badge/Architecture-AbstractX.md-blue.svg" alt="Architecture"></a>
  <a href="docs/SPECTRACE_GUIDE.md"><img src="https://img.shields.io/badge/SpecTrace-Guide-purple.svg" alt="SpecTrace"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3%20%2F%20Commercial-yellow.svg" alt="License"></a>
</p>

> **Start here**
> * [**`docs/SYSTEM.md`**](docs/SYSTEM.md) — Top-down architecture map: C++20 runtime → hosts → targets/FPGAs → Studio → SpecTrace → multi-repo Google `repo` flow.
> * [**Engineering Overview (2026-12-31)**](docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.md) — Plainspoken overview covering E902 on Cubie A7Z, Dual-SPI `abstractx-fpga`, Linux vs E902/E906 measurements, and Studio plugins.
> * [**AbstractX Studio**](#abstractx-studio) — Live timing/IRQ timeline, 64B TLP CRC32 inspector, headless profiler (`profile_report.py`), and `AbstractXStudioPlugin` SDK.
> * [**Quickstart**](#quickstart) — Clone, run `./tools/gate.sh`, and launch Studio (`--sim` or live).

---

## What AbstractX Is: Accelerators Run the Buses, Linux Sees Results

Linux is fast at many things, but not at driving sensors: `spidev`, `i2c-dev` and per-sample GPIO
interrupts add system calls, scheduling delay and jitter to every read. AbstractX takes Linux off
the sensor buses entirely ([`[SPEC-ARCH-14]`](docs/DESIGN_SPECIFICATION.md); chip by chip:
[how a target works](targets/SPECIFICATION.md)):

* **An I/O accelerator owns every bus.** A processor or fabric dedicated to I/O runs SPI, I2C,
  UART, DShot and PWM with DMA, started by the sensor's own trigger (data-ready edge, timer).
* **The fast loop runs where the samples land.** An 8 kHz IMU is read and fused on the
  accelerator side; nothing waits on a bus.
* **Everything else sees results.** Linux (or the other MCU core) gets fused state, telemetry and
  trace through rings in shared memory (RPMsg, an SRAM ring, UIO rings), in blocks, never per sample.
  The kernel never touches the samples; on the Cubie A7Z a small add-on driver wakes the reader.
* **FPGA I/O: pio2 on the Zynq, Wishbone cores elsewhere** (decided 2026-11-11). On the Zynq-7020 the
  accelerator is the [pio2](https://github.com/tcmichals/pio2) tile running RP2040/RP2350 PIO programs
  (DShot, serial, PWM decode, NeoPixel, SPI sensors) with its own DMA. pio2 is too large for the small
  FPGAs, so every other FPGA target (Tang Nano 9K / 20K) uses fixed-function peripheral cores on a
  Wishbone bus, in the separate repository [abstractx-fpga](https://github.com/tcmichals/abstractx-fpga).

**How it attaches to an internal SoC processor:** Dual-chip boards such as the Arduino UNO Q pair a Linux MPU with a separate STM32 MCU running Zephyr, Docker, and an RPC bridge (simpler out-of-the-box setup via App Lab). On Linux SoCs that already include an idle on-die RISC-V coprocessor (Allwinner T527 E906, A733 E902), AbstractX uses fewer runtime layers on that internal core:
1. A device-tree overlay reserves the sensor buses, interrupts, and shared SRAM window so Linux leaves them alone.
2. Linux boots normally and loads the AbstractX ELF firmware via `remoteproc`.
3. The internal core runs freestanding C++20 coroutines out of on-chip SRAM with no RTOS, driving SPI, I2C, UART, and GPIO data-ready interrupts directly.
4. Results go back to Linux through a 4 KB shared-memory ring (or RPMsg) with no RPC daemon. When a board needs more actuator or timer channels, the internal core drives an optional Dual-SPI FPGA ([`abstractx-fpga`](https://github.com/tcmichals/abstractx-fpga)).

| Tool | What it does | How AbstractX differs |
| :--- | :--- | :--- |
| **FreeRTOS / Zephyr** | Preemptive RTOS with per-task stacks and kernel scheduling | Not an RTOS: stackless C++20 coroutines on one shared stack with a static frame pool (0 B heap in core). Can run bare-metal or inside a single FreeRTOS task or Linux event loop. |
| **Linux `spidev` / `i2c-dev`** | Kernel drivers called from user space per transfer | Keeps Linux off per-sample sensor interrupts; a dedicated coprocessor or FPGA owns the buses and writes blocks to shared memory. |
| **Arduino UNO Q (Linux + MCU)** | Qualcomm Linux MPU + separate STM32 MCU running Zephyr, an RPC bridge, and App Lab | Same Linux-plus-real-time-core split, but runs bare-metal on the internal RISC-V core already on the SoC (or adds a small Dual-SPI FPGA) using direct shared SRAM and fixed 64-byte packets. |
| **ROS 2 / MAVLink** | High-level robotics/vehicle messaging middleware | Sits below the application or flight stack; focuses on deterministic bus I/O, a fixed 64-byte packet format (`Tlp64`), and sub-microsecond tracing. |
| **Flight controllers (INAV / ArduPilot)** | Complete autopilot firmware | Not a flight controller. Domain stacks such as `inav-real` run on top of AbstractX and load into AbstractX Studio as external plugins. |

![AbstractX accelerator split: sensors and actuators are driven only by an I/O accelerator per platform (Pico 2 W core 1, an ESP32-P4 core, the XuanTie E906, pio2 on the Zynq, Wishbone cores on the Tang Nano), which hands results to the coroutines on the same core, the app core, Linux or the SPI-link host; only the E906 DRDY-to-DMA path is measured today](docs/articles/assets/abstractx-accelerator-split.svg)

**Status (2026-12-31):**
* **Cubie A5E (Allwinner T527, E906):** DRDY edge → DMA started ~5.9 µs, consumer coroutine ~31 µs avg (10,000 samples @ 1 kHz, [`e906_imu_drdy_baremetal.json`](docs/verification/evidence/e906_imu_drdy_baremetal.json)). Zero-heap is enforced in CI across all 8 E906 images (`[SPEC-E906-MEM-03]`).
* **Cubie A7Z (Allwinner A733, E902 + Tang Nano 20K):** 4 kHz IMU + compass + GPS over shared memory with 0 sample loss under 7-core load (max 0.25 ms late; over RPMsg max 3.1 ms late, 2026-12-23, `engineering_log.md`). Tang Nano 20K Wishbone FPGA SPI link, register access, and LED strip were verified on the A7Z on 2026-12-25. `gps_imu_app` on the E902 still loses samples at 8 kHz (`TODO.md`).
* **Pico 2 W (RP2350):** Core split ran on hardware (2026-11-03); DRDY auto-DMA is still open (`TODO.md`).
* **Zynq-7020 (`pio2`) & ESP32-P4:** The Zynq `pio2` path is specified/simulated; `targets/esp32p4` is currently a stub.

---

## Core Capabilities

Embedded systems typically choose between preemptive RTOS threads (with per-task stacks and mutexes) or manual callback state machines.

AbstractX uses an event-driven C++20 coroutine runtime instead:
* **Stackless C++20 coroutines** instead of thread stacks: a full yield round trip through the event loop measured **10.20 µs (2,040 cycles)** on the E906 at 200 MHz with AbstractX alone, no RTOS (Part 4).
* **No heap in AbstractX code** (coroutine frames come from a static pool) on a single shared startup stack (8 KB on the E906). All 8 E906 images pass the zero-heap check in CI since 2026-11-06 (`[SPEC-E906-MEM-03]`); the Pico 2 W may still link a heap via the Pico SDK / CYW43 / lwIP.
* **Multi-rate sensor ingestion** (up to 8 kHz IMU, 100 Hz Mag, 10 Hz GPS) through lock-free SPSC channels.
* **Bare-metal MicroPython with DMA bindings** for interactive hardware bring-up on the E906.
* **FPGA I/O without a CPU on the bus**: PIO programs with DMA (`pio2`) on the Zynq, fixed-function Wishbone cores on smaller FPGAs.
* **AbstractX Studio** to inspect timing traces, TLP packets, and source locations with or without hardware.

> **Looking for the system map, bus switch design, or Zephyr comparison?**  
> Start with [**docs/SYSTEM.md**](docs/SYSTEM.md), then browse the full reading order in [**docs/README.md**](docs/README.md) or read [**AbstractX.md**](AbstractX.md) and [**docs/ARCHITECTURE_AND_EXTENSIBILITY.md**](docs/ARCHITECTURE_AND_EXTENSIBILITY.md).

---

## Subsystems Overview

```mermaid
flowchart LR
    A["<b>1. C++20 COROUTINES</b><br/>• 10.2 µs yield round trip (E906)<br/>• No heap in core code<br/>• 1 shared stack<br/>• Bare-metal or RTOS/Linux"]
    B["<b>2. MULTI-RATE SENSORS</b><br/>• IMU + Mag + GPS<br/>• co_await when_all<br/>• Primary-paced SPSC channels"]
    C["<b>3. E906 MICROPYTHON</b><br/>• XuanTie E906<br/>• Bring-up & REPL<br/>• Quarantined SRAM heap + DMA"]
    D["<b>4. FPGA & SYSTEMVERILOG</b><br/>• pio2 tile (Zynq-7020)<br/>• Wishbone cores (abstractx-fpga)<br/>• 64B TLP framing"]
    E["<b>5. ABSTRACTX STUDIO</b><br/>• Python + imgui-bundle<br/>• Timeline & IRQ inspection<br/>• Click-to-source & plugins"]

    A <--> B <--> C <--> D <--> E
    classDef col fill:#0f172a,stroke:#38bdf8,stroke-width:2px,color:#ffffff;
    class A,B,C,D,E col;
```

---

### 1. Stackless C++20 Coroutines with Static Memory
* **Cooperative resume**: tasks suspend and resume through compiler-generated state machines; a resume is an indirect call from the dispatcher, with no OS tick and no per-task stack. A full yield round trip through the event loop is **10.20 µs** (2,040 cycles) on the E906 with AbstractX alone (2026-10-31; the `resume()` call itself is not measured).
* **No Dynamic Heap in AbstractX**: freestanding C++20; coroutine frames come from a static pool in `.bss` (frame size per task is not published here; `coro_pool_high_water()` reports the pool use at run time). Zero-heap is enforced on all 8 E906 images in CI since 2026-11-06 (`[SPEC-E906-MEM-03]`); the Pico 2 W may still link a heap via the Pico SDK / CYW43 / lwIP.
* **One Shared Stack**: all coroutines run on the one startup stack (8 KB on the E906), with no per-task stacks. The same benchmark on FreeRTOS needed 11,688 B more static RAM (task, ISR and idle stacks plus TCBs; [Part 4](docs/articles/linux-vs-freertos-vs-abstractx/README.md), 2026-10-31). Zephyr is not measured.

```cpp
// Zero-allocation C++20 coroutine task
Task<void> imu_acquisition_task(hal::ISpi& spi, hal::ITimer& timer) {
    co_await imu.configure_async();
    while (true) {
        // Suspends cooperatively until physical DRDY interrupt triggers
        ImuSample sample = co_await imu.next_sample_async();
        g_imu_channel.push(sample);
    }
}
```

---

### 2. Multi-Rate Sensor Ingestion
* **Parallel Bus Initialization (`when_all`)**: Boot SPI, I2C, and UART peripherals concurrently without threading overhead:
  ```cpp
  auto [imu_ok, mag_ok, gps_ok] = co_await coro::when_all(
      imu.init_async(),
      mag.init_async(),
      gps.init_async()
  );
  ```
* **Primary-Paced Coroutine Channel Pattern**: Eliminates ugly tick prescalers (`if (++cnt % 80 == 0)`) and race conditions. The highest-rate sensor (8 kHz IMU) acts as the physical clock pacer; lower-rate sensors (50 Hz Mag, 10 Hz GPS) are drained non-blockingly:
  ```cpp
  Task<void> fusion_loop(StateEstimator& estimator) {
      while (true) {
          // 1. Await primary 8 kHz pacer
          ImuSample imu = co_await g_imu_channel.pop();
          estimator.predict(imu);

          // 2. Non-blockingly drain auxiliary packets arrived in between
          MagSample mag;
          while (g_mag_channel.try_pop(mag)) { estimator.update_mag(mag); }

          GpsFix gps;
          while (g_gps_channel.try_pop(gps)) { estimator.update_gps(gps); }
      }
  }
  ```

---

### 3. Bare-Metal MicroPython on XuanTie E906
* **Experiment First, Compile Later**: Bring up new sensor ICs, inspect registers, and run quick hardware investigations in MicroPython on the coprocessor before committing to C++.
* **Bare-Metal Coprocessor REPL**: Runs interactive MicroPython directly on the **XuanTie E906 RISC-V** coprocessor (Allwinner T527; the image does not fit the A733 E902's 128 KB) alongside the AbstractX event loop and interrupt-driven drivers.
* **Quarantined SRAM Heap**: MicroPython runs inside an isolated, strictly bounded SRAM partition (e.g. the 128 KB HiFi4 DSP SRAM on the T527)—it cannot corrupt or fragment the C++20 event loop memory.
* **Direct Native DMA & Auto-DMA Bindings**: Python scripts arm DRDY auto-DMA channels and circular UART DMA rings directly over shared memory.
* **Python-to-C++ Workflow**: Once your algorithm is proven in Python, the `.agents/skills/micropython-to-cpp/` skill helps port prototype scripts into freestanding C++20 coroutines.

---

### 4. FPGA I/O: pio2 on the Zynq, Wishbone on Small FPGAs
* **pio2 (`rtl/pio`, submodule [pio2](https://github.com/tcmichals/pio2))**: a four-state-machine tile
  running the RP2040/RP2350 PIO instruction set in FPGA fabric, plus its own register bus, DMA
  engine, rings and trace. Every FPGA peripheral is a PIO program: bidirectional DShot and ESC
  serial passthrough (in `rtl/pio/src/programs/`), UART, RC PWM decoding, NeoPixel and SPI sensors.
* **On a Zynq** the A9 reaches pio2 through `generic-uio` only: registers over GP0, streams in DDR
  rings written by pio2's own DMA over HP0, one interrupt. No vendor DMA IP, no kernel driver
  ([`[SPEC-ZYNQ-07]`](hw/zynq7000/qmtech_zynq7020/SPECIFICATION.md)).
* **Other FPGAs: Wishbone, in [abstractx-fpga](https://github.com/tcmichals/abstractx-fpga) (decided 2026-11-11).**
  pio2's logic size does not fit the small parts, so the Tang Nano 9K / 20K (and any FPGA other than the Zynq) use
  small fixed-function blocks (DShot, IMU auto-DMA, PWM decode, UART, NeoPixel, system registers) behind a 64-byte
  TLP router and a Wishbone master, reached over SPI. That framework lives in its own repository (simulated in CI and brought up on Tang Nano 20K attached to Cubie A7Z on 2026-12-25; full flight-loop integration ongoing). The Zynq top here stays all-PIO with an AXI4-Lite control plane (`[SPEC-TLP-07]`).
* **Nanosecond Hardware Timestamps**: Physical DIO edge triggers latch 64-bit nanosecond hardware timestamps directly into packet headers for end-to-end timing verification.

---

<a id="abstractx-studio"></a>
### 5. AbstractX Studio: Observability, Profiling, and Plugins

AbstractX Studio is the single workbench for live silicon telemetry, standalone simulation, CI headless profiling, and domain-specific plugins — connecting directly to your target's CTF 1.8 and 64-byte TLP streams (architecture: [`docs/SYSTEM.md#5-observability-ctf-tracing--abstractx-studio`](docs/SYSTEM.md#5-observability-ctf-tracing--abstractx-studio)).

<p align="center">
  <video src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/articles/micropython-on-e906/assets/studio-live.mp4" controls="controls" width="100%"></video>
</p>

<p align="center">
  <a href="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/articles/micropython-on-e906/assets/studio-live.mp4">
    <img src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/articles/micropython-on-e906/assets/studio-timeline.gif" alt="AbstractX Studio Sub-Microsecond Timeline Video Walkthrough" width="100%" />
  </a>
  <br/>
  <em>Live timing capture from XuanTie E906 (video: <a href="docs/articles/micropython-on-e906/assets/studio-live.mp4"><code>docs/articles/micropython-on-e906/assets/studio-live.mp4</code></a>). Synchronized horizontal swimlanes on a 200 MHz CPU cycle clock showing idle <code>wfi</code> sleep, coroutine task execution windows, and interrupt tick lines.</em>
</p>

<p align="center">
  <img src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/articles/micropython-on-e906/assets/studio-timeline.png" alt="Studio Timeline Swimlanes" width="48%" />
  <img src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/articles/micropython-on-e906/assets/studio-cpu.png" alt="Studio CPU & Coprocessor Gauges" width="48%" />
  <br/>
  <img src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/articles/micropython-on-e906/assets/studio-source.png" alt="Studio Click-to-Source Jump" width="48%" />
  <img src="https://raw.githubusercontent.com/tcmichals/AbstractX/main/docs/articles/micropython-on-e906/assets/studio-cli.png" alt="Studio Interactive Target REPL & CLI" width="48%" />
</p>

* **Synchronized CPU Cycle Swimlanes, IRQs & Click-to-Source**: Displays execution windows and physical interrupt tick marks on a shared cycle clock (200 MHz on E906, 150 MHz on RP2350). Click any task or event in the timeline to jump straight to its C++ source line (`__FILE__:__LINE__`).
* **64B TLP Inspector, Event Log & Non-Blocking Audits**: Real IEEE 802.3 CRC32 verification (`ok`/`BAD`/`-`) on live 64-byte TLP frames, dynamic Event Log level filtering with clipboard copy, dynamic hardware profile loading (including `cubie_a7z_e902.json`), and async MemBrowse/SpecTrace checks that never freeze the UI.
* **Headless / CI Profiling**: `tools/profile_report.py` summarizes CPU load, IRQ rates, and latency directly from `.ctf` captures without launching a GUI.
* **Plugin SDK (`AbstractXStudioPlugin`)**: External repos (`abstractx-fpga`, `inav-real`, `flight`) plug into Studio via `--plugin <path>` or `--discover-plugins` (`abstractx.studio_plugins`) using the isolated 5-hook lifecycle (`on_init`, `on_tlp_packet`, `render_ui`, `render_menu_items`, `on_shutdown`) and `StudioContext` (`register_tab`, `register_transport`, `add_source_root`). The built-in `flight_plugin.py` is the reference example plugin (A5E/A7Z compass/GPS/IMU) and can be swapped out with `--no-builtin-flight`. See [`tools/visualizer/SPECIFICATION.md`](tools/visualizer/SPECIFICATION.md) and [`tools/visualizer/USER_PLUGIN_SPECIFICATION.md`](tools/visualizer/USER_PLUGIN_SPECIFICATION.md).
* **Observability Guides**:
  * [**MicroPython on XuanTie E906: Studio Timeline & Profiler Case Study**](docs/articles/micropython-on-e906/README.md#7-watching-the-e906-work-abstractx-studio)
  * [**How the IMU Path on the Cubie A7Z Got Faster**](docs/articles/A7Z_IMU_LATENCY.md)
  * [**Embedded Firmware Observability with Pure GitHub & MemBrowse**](docs/articles/GITHUB_NATIVE_EMBEDDED_OBSERVABILITY.md)

```bash
# Standalone simulation mode (no hardware required)
python3 tools/visualizer/abstractx_studio.py --sim

# Live telemetry stream
python3 tools/visualizer/abstractx_studio.py --port 9870

# Load an external domain plugin without the built-in flight panel
python3 tools/visualizer/abstractx_studio.py --no-builtin-flight --plugin /path/to/studio_plugin.py

# Headless / CI timing summary from a CTF capture
python3 tools/profile_report.py capture.ctf
```

---

## Measured on Real Silicon

The numbers below are from the **Radxa Cubie A5E** (XuanTie E906 @ 200 MHz). The Cubie A7Z has a first sensor run
and a comparison of its two links (status above) but no benchmark yet. Pico 2 W, ESP32-P4 and Zynq numbers will appear here when they are measured. Evidence:
[`e906_bench_abstractx_stallfix_20261031.json`](docs/verification/evidence/e906_bench_abstractx_stallfix_20261031.json),
[`e906_bench_freertos_stallfix_20261031.json`](docs/verification/evidence/e906_bench_freertos_stallfix_20261031.json),
[`e906_imu_drdy_baremetal.json`](docs/verification/evidence/e906_imu_drdy_baremetal.json);
write-ups in [Part 4](docs/articles/linux-vs-freertos-vs-abstractx/README.md) and
[Part 6](docs/articles/sensor-placement-t527/README.md).

| Metric (E906, 200 MHz) | AbstractX alone | AbstractX on FreeRTOS |
| :--- | :--- | :--- |
| Yield round trip through the event loop (avg) | 2,040 cycles (10.20 µs) | 2,044 cycles (10.22 µs) |
| Soft-IRQ handler (avg) | 235 cycles (1.18 µs) | 253 cycles (1.27 µs) |
| Interrupt -> waiting coroutine runs (avg) | 2,847 cycles (14.2 µs) | 2,998 cycles (15.0 µs) |
| RPMsg echo, 496-byte messages | 2.97 MB/s, max 370 µs | 2.92 MB/s, max 382 µs |
| Static RAM (`.data` + `.bss`) | 25,984 B | 37,672 B |
| Coroutine frame pool high water | 448 B | 448 B |
| IMU DRDY edge -> DMA started (avg, 10,000 samples) | ~5.9 µs | not measured |
| IMU DRDY edge -> consumer coroutine (avg) | ~31 µs | not measured |
| Dynamic heap | zero-heap enforced on all E906 images since 2026-11-06 (`[SPEC-E906-MEM-03]`) | same |

**Linux vs the E906, same board, Linux under `stress-ng` load** (2026-10-31): a PREEMPT_RT A55
timer → SCHED_FIFO thread wake went from 29 to **122 µs** worst case (`cyclictest`); the E906
interrupt → coroutine wake stayed at **18.5 µs** worst case. Evidence:
[`linux_cyclictest_20261031.json`](docs/verification/evidence/linux_cyclictest_20261031.json),
[`e906_bench_abstractx_linuxload_20261031.json`](docs/verification/evidence/e906_bench_abstractx_linuxload_20261031.json).

AbstractX also runs inside a FreeRTOS task with the same coroutines and drivers. On its own it
takes the interrupt-to-coroutine path in ~150 fewer cycles and needs 11.7 KB less static RAM,
which is why it is the setup for offload processors like the E906. The RPMsg echo, mostly Linux time,
is the same within noise. The ~1 s echo stall was fixed on 2026-10-31 (`engineering_log.md`). Runs
measured 2026-10-31; the idle-only CPU load of either setup is not measured yet.

> **Reproduce on Hardware**:
> ```bash
> # Run automated benchmark suite directly on Radxa Cubie A5E:
> ssh root@$ABSTRACTX_BOARD_IP "python3 /root/abstractx_board_bench/bench_e906_runtime.py --json abstractx.json"
> ```

---

## Target Platforms

Write your application once against `abstractx::` and deploy it across microcontrollers, coprocessors, and FPGAs without target-specific `#ifdef` branches in application code:

| Silicon Target | Architecture | I/O accelerator (owns the buses) | Results to | Status |
| :--- | :--- | :--- | :--- | :--- |
| **Raspberry Pi Pico 2 W** | Dual Cortex-M33 @ 150 MHz | Core 1 drivers + DMA + interrupts | Core 1 coroutines; Core 0 runs only Wi-Fi | core split run on the board 2026-11-03 (`engineering_log.md`); DRDY auto-DMA delivers no samples yet (`TODO.md`) |
| [**Radxa Cubie A5E**](https://github.com/tcmichals/cubie-a5e) | Cortex-A55 + XuanTie E906 | E906 + DMA | Linux over RPMsg | built; DRDY edge -> DMA ~6 µs measured |
| **Radxa Cubie A7Z** (Allwinner A733) | Cortex-A76/A55 + XuanTie E902 (no FPU) | E902, interrupts and FIFOs, 128 KB SRAM for firmware | Linux over shared memory or RPMsg | IMU at 4 kHz with no loss, compass at 10 Hz, GPS at 8 Hz (2026-12-23); Tang Nano 20K SPI link verified (2026-12-25) |
| **Espressif ESP32-P4** | Dual RISC-V @ 400 MHz | one core + GDMA | the other core | stub, no back end yet |
| **QMTech Zynq-7020** | Cortex-A9 + FPGA | pio2 (PIO + DMA) + RT A9 core | Linux over UIO rings | specified, not built |
| **Tang Nano 9K / 20K** | FPGA, external host | Wishbone fixed-function cores ([abstractx-fpga](https://github.com/tcmichals/abstractx-fpga)) over SPI | Pico or E906 host | simulated in CI; Tang Nano 20K SPI link, registers & LED strip verified on Cubie A7Z (2026-12-25) |
| **Desktop SITL** | Linux x86_64 / AArch64 | simulated buses, epoll reactor | same process | runs the host test suite |

---

## Quickstart

### 1. Clone & Set Up Environment

AbstractX uses four git submodules. Do **not** use `git clone --recursive`: it also pulls
MicroPython's ~40 nested submodules (CMSIS, lwIP, vendor SDKs), none of which AbstractX builds.

| Submodule | Needed for |
| :--- | :--- |
| `third_party/etl` | every build (host and firmware); configure stops without it |
| `third_party/micropython` | `e906_repl_app` (E906 MicroPython firmware) |
| `third_party/FreeRTOS-Kernel` | `e906_freertos_app` (skipped with a warning when missing) |
| `rtl/pio` ([pio2](https://github.com/tcmichals/pio2)) | RTL, cocotb and FPGA builds; has its own submodules |

```bash
git clone https://github.com/tcmichals/AbstractX.git
cd AbstractX
git submodule update --init                    # the four submodules above, not their children
git submodule update --init --recursive rtl/pio  # pio2 and its verilog-axi / verilog-axis

# Set up Python virtual environment for tooling & visualizer
./tools/setup_venv.sh
source .venv/bin/activate
```

**Multi-repo workspace (Google `repo`)**: In the `flight` workspace, `AbstractX` is Layer 0 — `abstractx-fpga`, `pio2`, `abstractx-pico2-offload`, and `inav-real` consume its headers, SpecTrace tools, and Studio Plugin SDK via `ABSTRACTX_PATH` instead of copying them (see [`docs/SYSTEM.md`](docs/SYSTEM.md#8-multi-repo-workspace-flow-google-repo--abstractx_path)).

**Pulling updates** (the submodule pins move with `main`; work happens on more than one PC):
```bash
git pull
git submodule update --init
git submodule update --init --recursive rtl/pio
git submodule status   # a leading '-' = not initialised, '+' = not at the pinned commit
```

If `git submodule update` reports `not our ref`, the pinned submodule commit was never pushed:
push it from the PC that made it (`git -C <submodule> push`) before anyone else pulls.

Cross-compilers are found in `~/.tools/` (newest `xpack-*-gcc-*`), or set
`RISCV_TOOLCHAIN_PREFIX` / `ARM_TOOLCHAIN_PREFIX` ([SPEC-BUILD-01]).

### 2. Build & Run Tests
```bash
# Host SITL build and tests
cmake -S . -B build_host -DABSTRACTX_TARGET=host
cmake --build build_host -j
ctest --test-dir build_host --output-on-failure

# Full host gate: plain host + ASan/UBSan + TSan + core checks (required before committing core changes, AGENTS.md §10)
./tools/gate.sh

# E906 / E902 firmware (RISC-V cross build)
cmake --preset e906 && cmake --build build_e906 -j --target e906_repl_app
cmake --preset e902 && cmake --build build_e902 -j   # Cubie A7Z (A733)
```

### 3. Verify SpecTrace & Architectural Boundaries
```bash
# Tag coverage over every specification, next to the matrix's implemented-and-verified figure
python3 tools/audit_specs.py

# Verify core framework purity (no concrete drivers in core)
python3 tools/audit_boundaries.py

# Verify queue concurrency contracts ([SPEC-TLP-03])
python3 tools/check_queue_concurrency.py
```

### 4. Test Application & Launch Studio
```bash
# Terminal 1: Run the reference flight application
./build_host/apps/gps_imu_app/gps_imu_app

# Terminal 2: Launch AbstractX Studio to inspect timing & waveforms
python3 tools/visualizer/abstractx_studio.py --port 9870
```

---

## Repository Directory Map

```text
AbstractX/
├── AGENTS.md                  # Non-negotiable AI agent rules & invariants
├── AbstractX.md               # Master technical specification & architectural deep-dive
├── applib/                    # Prototype chip drivers for examples and bring-up (not flight drivers, AGENTS.md §14)
│   ├── include/applib/drivers # ICM-42688-P, QMC5883L, U-Blox GPS
│   └── python/drivers/        # Python counterparts for rapid prototyping
├── apps/                      # Hardware-agnostic applications (e.g. gps_imu_app)
├── include/abstractx/         # Core framework headers (coro, dispatcher, HAL interfaces)
├── src/                       # Core runtime implementation (runtime.cpp)
├── hosts/                     # Host event-loop integrations (posix, asio, freertos)
├── targets/                   # Silicon BSPs (Pico 2 W, Cubie A5E E906, Cubie A7Z E902, ESP32-P4, Linux)
├── hw/                        # Board-level hardware definitions & constraints (e.g. Zynq-7020)
├── rtl/                       # Synthesizable SystemVerilog FPGA switch fabric & PIO tile
├── sim/                       # Host C++/RTL simulation test suite
├── tests/                     # Python tooling & Studio SDK/GUI tests
├── tools/                     # Developer tooling, auditors, and AbstractX Studio
└── docs/                      # Specifications, guides, and verification evidence (start at docs/SYSTEM.md)
```

---

## Technical Articles

Engineering notes covering silicon bring-up, coroutine concurrency, latency measurements, and verification:

* **Engineering Overview**:
  * [**AbstractX: Moving Sensor Buses off Linux, Adding the E902 and Dual-SPI FPGA Link, and Cleaning Up the Architecture**](docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.md) — Plainspoken 2026-12-31 overview covering the E902 on Cubie A7Z, Dual-SPI `abstractx-fpga`, Studio plugin examples (`flight_plugin.py` as reference template), and recent cleanup work.
* **Heterogeneous Architecture & The XuanTie RISC-V Coprocessor (Hackster.io Series)**:
  * [**Part 1: Unlocking the XuanTie RISC-V Core on Allwinner T527**](https://www.hackster.io/MichalsTC/unlocking-the-xuantie-risc-v-core-on-allwinner-t527-part-1-976063) (Hackster.io) — Heterogeneous architecture, memory layout, clock trees, and XuanTie E906 boot.
  * [**Part 2: Bringing Up Heterogeneous RISC-V on Allwinner SoCs**](https://www.hackster.io/MichalsTC/bringing-up-heterogeneous-risc-v-on-allwinner-socs-part-2-53deb8) (Hackster.io) — Linux `remoteproc`, firmware ELF loading, resource tables, and lifecycle management.
  * [**Part 3: Bare-Metal Firmware, IPC & Coroutines Intro**](https://github.com/tcmichals/cubie-a5e/blob/main/docs/articles/part3_baremetal_firmware_ipc_and_coroutines_intro.md) — Hardware message box (`sun6i-msgbox`), VirtIO RPMsg zero-copy endpoints, and mailbox doorbells.
  * [**Part 4: Linux vs FreeRTOS vs AbstractX on the Allwinner T527**](docs/articles/linux-vs-freertos-vs-abstractx/README.md) ([GitHub Deep-Dive](https://github.com/tcmichals/cubie-a5e/blob/main/docs/articles/part4_deep_dive_baremetal_cpp_coroutines.md)) — Where should time-critical I/O run on the T527, and what does it cost to get the result to Linux? Same 1 ms timer event on PREEMPT_RT Linux and on the E906 (AbstractX alone and on FreeRTOS), idle and under load; measured 2026-10-31, partly out of date.
  * [**Part 5: Experiment First, Compile Later: Python on Both Processors**](docs/articles/micropython-on-e906/README.md) — Bare-metal MicroPython on XuanTie E906, shared SRAM memory map, VirtIO RPMsg streams, and Studio timing timeline.
  * [**Device Tree Overlays: U-Boot & `config.txt` Integration**](https://github.com/tcmichals/cubie-a5e/blob/main/docs/articles/devicetreeOverlay.md) — Dynamic pinmuxing, peripheral arbitration between Linux and E906, and Sunxi DMAC channel reservations.
  * [**Companion Repository: `tcmichals/cubie-a5e`**](https://github.com/tcmichals/cubie-a5e) — Reference repository for Radxa Cubie A5E Linux driver development, kernel buildroot setups, device tree overlays, and E906 coprocessor demo firmware.
* **Coroutine Concurrency & Zero-Heap Determinism**:
  * [**Start here: From a Sensor on a Header to a C++20 Driver**](docs/articles/INTRO_ABSTRACTX_HETEROGENEOUS_DEVELOPMENT.md) — Probe a sensor from MicroPython on the E906, then write the C++20 coroutine driver that ships; Linux never touches the bus.
  * [**Straight-Line Async: Sub-Microsecond C++20 Coroutines on Raspberry Pi Pico 2 W**](docs/articles/gps-compass-straight-line-async/README.md) — 8 kHz IMU, GPS, and compass streaming on RP2350 dual Cortex-M33 with zero RTOS stacks.
* **FPGA Hardware Switch Fabrics & RTL Acceleration**:
  * [**Polymorphic Silicon: C++ to SystemVerilog FPGA Switch Fabric (QMTech Zynq-7020)**](docs/articles/PCIE_AXI_STREAMING_ARCHITECTURAL_LESSONS.md) — Offloading the C++ I/O processor into SystemVerilog AXI-Stream crossbars and auto-DMA.
  * [**Scalable X-Fabric: From 4K FPGA Logic to Multi-Core Silicon**](docs/articles/SCALABLE_X_FABRIC_4K_TO_BIG.md) — Scalable crossbar switch fabrics, Wishbone/AXI routing, and PIO tiles.
* **Agentic Co-Design & Observability**:
  * [**Deterministic HW/SW Co-Design: Structuring Knowledge Bases for Agentic AI**](docs/articles/AGENTIC_AI_AND_RAG_COMPARISON.md) — Why traditional LLM RAG struggles with firmware concurrency and how SpecTrace constrains agentic changes with specs and automated checks.
  * [**Embedded Firmware Observability with Pure GitHub & MemBrowse**](docs/articles/GITHUB_NATIVE_EMBEDDED_OBSERVABILITY.md) — Static RAM/Flash budget tracking, dynamic CTF 1.8 schemas, and PR gates without cloud lock-in.

---

## Specifications and Guides

* [**docs/README.md**](docs/README.md): **every document in one list, in reading order.** Start here.
* [**docs/SYSTEM.md**](docs/SYSTEM.md) — Top-down system overview: scope, C++20 runtime, hosts, targets, Studio & Plugin SDK, and SpecTrace.
* [**AbstractX.md**](AbstractX.md) — Architecture specification: bus switch topology, Zephyr Rosetta Stone, AMP memory mapping, sequence diagrams, and directory map.
* [**docs/ARCHITECTURE_AND_EXTENSIBILITY.md**](docs/ARCHITECTURE_AND_EXTENSIBILITY.md) — Polymorphic driver inheritance, `applib/` boundary contracts, and interface design.
* [**docs/SPECTRACE_GUIDE.md**](docs/SPECTRACE_GUIDE.md) — SpecTrace workflow, skills, and verification evidence model.
* [**rtl/README.md**](rtl/README.md) — Synthesizable SystemVerilog FPGA switch fabric architecture.
* [**rtl/pio/README.md**](rtl/pio/README.md) — PIO tile (pio2 submodule): spec, programs, tests and the visual debugger.

---

<p align="center">
  Licensed under <strong>GPLv3</strong> (Commercial licensing available).<br/>
  Created by Tim Michals.
</p>
