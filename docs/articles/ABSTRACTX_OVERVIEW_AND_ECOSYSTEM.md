# AbstractX: Moving Sensor Buses off Linux, Adding the E902 and Dual-SPI FPGA Link, and Cleaning Up the Architecture

*Status as of 2026-12-31. Every measurement below is dated and linked to repository data. This note explains what AbstractX is doing right now, shows concrete examples from the codebase, and documents the cleanup work underway to keep the system manageable as it grows.*

Series index: [`docs/articles/README.md`](./README.md) | System map: [`docs/SYSTEM.md`](../SYSTEM.md)

---

## 1. What AbstractX is

AbstractX ([github.com/tcmichals/AbstractX](https://github.com/tcmichals/AbstractX), GPLv3 / commercial dual license) is a freestanding C++20 embedded framework and desktop observability workbench for heterogeneous boards that pair a Linux processor with small real-time I/O cores (RISC-V coprocessors, microcontrollers, or small FPGAs). Instead of driving high-rate sensor and motor buses through Linux `spidev` or `i2c-dev`, you write one non-blocking C++20 coroutine program that runs on the I/O processor or FPGA-backed link, hand blocks of data to Linux over shared memory, and inspect the whole stack live in one desktop tool (AbstractX Studio).

It was built to support a Linux-hosted flight stack on inexpensive Allwinner SBCs (Radxa Cubie A5E with a 200 MHz XuanTie E906, Radxa Cubie A7Z with a 200 MHz XuanTie E902) alongside small FPGAs (Tang Nano 20K) and microcontrollers (Raspberry Pi Pico 2 W), where 4 to 8 kHz IMU reads and motor outputs have to stay predictable while Linux handles logging, networking, or video.

How it compares to familiar tools:

| Tool | What it does | How AbstractX differs |
| :--- | :--- | :--- |
| **FreeRTOS / Zephyr** | Preemptive RTOS with per-task stacks and kernel scheduling | Not an RTOS: stackless C++20 coroutines on one shared stack with a static frame pool (0 B heap in core). Can run bare-metal or inside a single FreeRTOS task or Linux event loop. |
| **Linux `spidev` / `i2c-dev`** | Kernel drivers called from user space per transfer | Keeps Linux off per-sample sensor interrupts; a dedicated coprocessor or FPGA owns the buses and writes blocks to shared memory. |
| **Arduino UNO Q (Linux + MCU)** | Qualcomm Linux MPU + separate STM32 MCU running Zephyr, an RPC bridge, and App Lab | Same Linux-plus-real-time-core split, but runs bare-metal on the internal RISC-V core already inside commodity SoCs (or adds a small Dual-SPI FPGA) using direct shared SRAM and fixed 64-byte packets instead of Zephyr, Docker, and RPC. |
| **ROS 2 / MAVLink** | High-level robotics/vehicle messaging middleware | Sits below the application or flight stack; focuses on deterministic bus I/O, a fixed 64-byte hardware/software packet format (`Tlp64`), and sub-microsecond tracing. |
| **Flight controllers (INAV / ArduPilot)** | Complete autopilot firmware | Not a flight controller. Domain stacks such as `inav-real` run on top of AbstractX and load into AbstractX Studio as external plugins. |

### Using the internal processor already on the SoC

Boards such as the Arduino UNO Q validate splitting a system into a Linux processor and a real-time I/O processor. On SoCs like the Allwinner T527 (Cubie A5E) and Allwinner A733 (Cubie A7Z), a small auxiliary RISC-V core already sits on the same die next to the Linux cores (200 MHz XuanTie E906 with 192 KB SRAM on the A5E; 200 MHz XuanTie E902 with 128 KB SRAM on the A7Z).

AbstractX uses that internal core directly instead of adding a second microcontroller chip, RTOS, or RPC daemon:

<!-- ascii-ok: Blogger HTML export does not render Mermaid JS -->
```text
+-----------------------------------+      4 KB SRAM ring      +-----------------------------------+
| Linux cores (A55 / A76)           | <----------------------> | Internal RISC-V core (E906/E902)  |
| - Flight stack / logging / video  |      (or RPMsg)          | - Loaded via Linux remoteproc     |
| - No sensor bus interrupts        |                          | - Bare-metal C++20 coroutines     |
+-----------------------------------+                          +-----------------------------------+
                                                                                |
                                                                  SPI / I2C / UART / GPIO
                                                                   (or Dual-SPI FPGA link)
                                                                                v
                                                               +-----------------------------------+
                                                               | IMU, compass, GPS, or small FPGA  |
                                                               | (Tang Nano 20K: DShot, PWM, LEDs) |
                                                               +-----------------------------------+
```

Bringing AbstractX up on that internal core follows four steps:
1. **Reserve pins and SRAM in a device-tree overlay** so Linux leaves the sensor buses and shared SRAM window alone.
2. **Load the firmware ELF through standard Linux `remoteproc`** after Linux boots normally.
3. **Run freestanding C++20 coroutines out of on-chip SRAM** with no RTOS, driving SPI, I2C, UART, and GPIO data-ready interrupts directly.
4. **Pass blocks back through a 4 KB shared-memory ring (or RPMsg)** with no RPC serialization layer. When a board needs more actuator or timer channels (DShot, RC PWM decode, NeoPixel, ESC serial passthrough), the internal core drives a small external FPGA (Tang Nano 20K) over Dual-SPI.

The trade-off is straightforward: Arduino App Lab makes first-time plug-and-play setup much simpler, whereas AbstractX is simpler under the hood (fewer runtime layers, on-die shared SRAM, and direct packet framing) while still requiring device-tree, `remoteproc`, and cross-toolchain setup.

---

## 2. Why keep Linux off the sensor buses

Linux handles networking, storage, and high-level logic well. Driving high-rate sensor buses directly from Linux (`spidev`, `i2c-dev`, per-sample GPIO interrupts) is less predictable because every transfer crosses into the kernel and waits on the scheduler.

AbstractX follows one rule (`[SPEC-ARCH-14]`): a dedicated processor or FPGA fabric owns SPI, I2C, UART, DShot, and PWM, triggers reads from the sensor's data-ready edge or timer, and passes blocks of data to Linux or the application core over shared memory or a packet link.

Underneath, stackless C++20 coroutines run out of a static 64-byte-aligned frame pool in `.bss` on a single shared startup stack (8 KB on E906). The same application code runs bare-metal, inside a FreeRTOS task, or on top of POSIX/`Boost.Asio` event loops.

![AbstractX accelerator split: sensors and actuators are driven only by an I/O accelerator per platform (Pico 2 W core 1, an ESP32-P4 core, the XuanTie E906, pio2 on the Zynq, Wishbone cores on the Tang Nano), which hands results to the coroutines on the same core, the app core, Linux or the SPI-link host](assets/abstractx-accelerator-split.svg)

A minimal acquisition loop stays linear without blocking or allocating:

```cpp
Task<void> imu_acquisition_task(hal::ISpi& spi, ImuDriver& imu) {
    co_await imu.configure_async();
    while (true) {
        ImuSample sample = co_await imu.next_sample_async();
        g_imu_channel.push(sample);
    }
}
```

---

## 3. Adding the XuanTie E902 on the Cubie A7Z

Earlier measurements were taken on the Cubie A5E (Allwinner T527, 200 MHz XuanTie E906, RPMsg link). On the Cubie A7Z (Allwinner A733), the auxiliary core is a 200 MHz XuanTie E902 with no FPU and 128 KB of SRAM for firmware.

The E902 reads the IMU at 4 kHz, compass at 10 Hz, and GPS at 8 Hz, then hands samples to the Linux flight stack. Profiling and measurement on 2026-12-23 produced three concrete changes (full breakdown in [`A7Z_IMU_LATENCY.md`](./A7Z_IMU_LATENCY.md)):

```text
IMU data-ready edge -> E902 interrupt -> SPI read -> E902 coroutine -> SRAM A2 ring -> Linux thread
                       |---------- fixes 1 and 2 -----------|          |--- fix 3 ---|
```

1. **Avoid 64-bit software division (`hal/tick_math.hpp`).** The E902 lacks a 64-bit divide instruction. Converting the shared 24 MHz counter into microseconds cost roughly 2,000 cycles (10 us) per call. Replacing it with three hardware 32-bit divisions lowered 8 kHz edge-to-coroutine latency (median / worst) from 81 / 154 us to 59 / 84 us.
2. **Word-aligned `memcpy` and `memset` (`targets/allwinner_e902/src/mem.c`).** `tools/profile_report.py` showed the C library copying byte by byte. Switching to 4-byte copies when alignment allows reduced E902 busy time from 36.0% to 21.7%, time in `memcpy`/`memset` from 12.5% to 3.7%, and typical coroutine runtime from 13.3 us to 4.6 us.
3. **Shared-memory ring instead of RPMsg.** RPMsg woke a normal-priority Linux kernel worker before waking the real-time flight thread. Writing 64 slots of 64 bytes into SRAM A2 at `0x73000` (with sequence number written last plus checksum) removed the kernel worker from the data path.

Measured on 2026-12-23 (4 kHz IMU, `performance` governor, 16,000 samples per run, shared 24 MHz counter):

| Path | Linux idle (median / worst) | 7 of 8 cores loaded (median / worst) | Late (> 248 us) |
| :--- | :--- | :--- | ---: |
| Before (RPMsg, prior clock/copy) | 130 / 167 us | 169 / 313 us | 24 (on RPMsg) |
| After (SRAM A2 ring + fixes 1 and 2) | **57 / 69 us** | **57 / 90 us** | **0** |

The trade-off with the SRAM ring is polling: the Linux reader checks every 20 us, which costs about 6% of one core idle and 9% loaded. Two items remain open on the A7Z: `gps_imu_app` on the E902 still drops samples at 8 kHz (`TODO.md`), and the direct Linux `spidev` comparison is not finished because Linux still loses samples when CPU frequency scaling is enabled.

---

## 4. Linux vs AbstractX (E906 and E902): speed and jitter

Two separate measurements exist today. The first compares periodic timer jitter on the Cubie A5E (E906, 2026-11-11). The second compares end-to-end IMU acquisition on the Cubie A7Z (E902, 2026-12-23).

### Periodic 1 ms timer jitter (Cubie A5E, 2026-11-11)

Both sides slept to an absolute 1 ms deadline for 60,000 deadlines (one minute). Load was `stress-ng --cpu 8 --vm 2 --vm-bytes 256M --sock 2` on the Linux A55 cores ([`linux-vs-freertos-vs-abstractx/README.md`](./linux-vs-freertos-vs-abstractx/README.md)):

| Timer deadline to code running (us) | Idle (avg / max) | Loaded (avg / max) |
| :--- | ---: | ---: |
| Linux `PREEMPT_RT`, `SCHED_FIFO` 95, CPU 2 | 18 to 28 / 39 to 43 us | 25 / **123 us** |
| Linux `SCHED_OTHER`, CPU 2 | 37 to 62 / 143 to 1,794 us | 105 / **18,144 us** |
| E906 AbstractX alone (coroutine) | 12.3 / **14.3 us** (p99/p99.9: 13 us) | 12.3 / **14.3 us** (p99/p99.9: 13 us) |

On CPU/DRAM/socket load, `PREEMPT_RT` worst-case wake grew to 123 us while the E906 stayed flat at 14.3 us (roughly 8.6x tighter worst case).

### Real IMU acquisition (Cubie A7Z, 2026-12-23)

On the Cubie A7Z, an idle Linux process reading the IMU directly over `spidev` at fixed CPU speed (`performance`) was slightly faster in typical latency (52 us vs 57 us for E902 plus SRAM A2 ring), because there is no cross-core handoff.

Under load or default frequency scaling (`schedutil`), the difference shifted to jitter and dropped samples ([`A7Z_IMU_LATENCY.md`](./A7Z_IMU_LATENCY.md)):

* In a 4-second per-run loss sweep across 0 / 7 / 8 loaded cores (8 cores means the IMU core itself is loaded):
  * **E902 + SRAM A2 ring:** **0 / 0 / 0** lost samples at both 4 kHz (of 16,000) and 8 kHz (of 32,000), under either `performance` or `schedutil`. Typical latency stayed 56 to 57 us, worst 157 us, with 3 late samples across all 24 runs (all at 8 kHz with 8 cores loaded).
  * **Plain Linux `spidev` (`performance`):** 0 / 0 / 5 lost at 4 kHz; **0 / 78 / 1,749** lost at 8 kHz. In an earlier 7-core-loaded run, typical latency climbed from 52 us to 103 us (worst 322 us).
  * **Plain Linux `spidev` (`schedutil`):** **2,479 / 1 / 7** lost at 4 kHz; **8,683 / 182 / 3,008** lost at 8 kHz.
* With the full INAV flight stack running on core 7 under `schedutil` and 7 cores busy (4 kHz IMU, compass, GPS; 3 runs of 39 s each):
  * **Shared memory (SRAM A2):** 0.08 to 0.25 ms max lateness per second, **0 of 117** seconds over 1 ms, **0** lost samples.
  * **RPMsg:** 0.08 to 3.06 ms max lateness per second, **16 of 117** seconds over 1 ms, **0** lost samples.

### What is not yet proven

There is no final verdict against a fully tuned Linux configuration yet:
* Linux on the A7Z has not been tested with `isolcpus` on core 7, IRQ affinity moving device interrupts off core 0, `CONFIG_FTRACE` tracing, or IMU FIFO batching.
* The `AbstractX on Linux` rows in `A7Z_IMU_LATENCY.md` were measured before replacing the Linux spinlock with a priority-inheriting mutex (`6e2cd8a`) and need to be re-run.
* On the Cubie A5E (Part 6), Linux `spidev` IMU acquisition has not been measured yet because bank-I GPIO edges did not reach Linux's GIC on kernel 7.1.

---

## 5. Expanding to the FPGA over Dual-SPI (`abstractx-fpga`)

On Zynq-7020, FPGA I/O is built around the `pio2` RP2040/RP2350-compatible PIO tile over AXI. That tile does not fit smaller FPGAs, so Tang Nano 9K/20K and Tang Primer 20K/25K use fixed-function Wishbone cores in the separate repository [`abstractx-fpga`](https://github.com/tcmichals/abstractx-fpga) (decided 2026-11-11).

The link between `hal::FpgaLink` on the E902 and `asp_spi_frontend` on the Tang Nano 20K is a 5-wire Dual-SPI interface (`CS`, `SCLK`, `IO0`, `IO1`, `INT_REQ`, plus ground). Reference configuration runs FPGA logic at 108 MHz with SCLK at 10 MHz, SPI mode 0:

<!-- ascii-ok: Blogger HTML export does not render Mermaid JS -->
```text
E902 (hal::FpgaLink) -- Dual-SPI (0xA0/0xA1/0xA2) + INT_REQ --> asp_spi_frontend
                                                                      |
                                                         asp_router (64B TLP, CRC32)
                                                                      |
                                                            asp_wishbone_master
                                                                      |
      +-------------+---------------+-----------+--------------+------+------+
      | 0x000       | 0x100         | 0x200     | 0x300        | 0x500       | 0x600
      | sys_regs    | imu_auto_dma  | dshot     | pwm_decoder  | uart (ESC)  | neopixel
```

Wire commands use the same 64-byte little-endian Transaction Layer Packet (`asp_tlp64.h`) format used across the rest of AbstractX:

| Command | Direction and payload | SCLK periods | Duration at 10 MHz |
| :--- | :--- | ---: | ---: |
| `0xA0` | Status: 1 dummy byte, then 4 bytes from FPGA | 28 | 2.8 us |
| `0xA1` | Write packet: 64 bytes from host | 264 | 26.4 us |
| `0xA2` | Read packet: 1 dummy byte, then 64 bytes from FPGA | 268 | 26.8 us |

On the external Dual-SPI wire, bytes 60..63 carry an IEEE 802.3 CRC32 over bytes 0..59; the receiver rejects a bad CRC before executing a request. The DShot block (`0x200`) includes a hardware fail-safe (`[SPEC-FAB-11]`): if no valid motor command arrives within 20 ms, it outputs DShot 0 regardless of host state.

Current status:
* The whole design is simulated in CI with Verilator and cocotb (`uv run pytest`, 77 passed, 1 skipped on 2026-12-31) and co-simulated with E902 host code via `sim_test_e902_fpga_cosim`.
* On hardware, the Tang Nano 20K Dual-SPI link, register reads/writes, and LED strip ran on the Cubie A7Z on 2026-12-25. Full closed-loop flight integration on the FPGA is still in progress.

---

## 6. AbstractX Studio: one workbench for C++, MicroPython, and FPGA RTL

Core Studio (`tools/visualizer/abstractx_studio.py`) does not care whether telemetry and events come from bare-metal C++, MicroPython, Linux SITL, or SystemVerilog running on an FPGA. Every backend emits the same two wire contracts: **64-byte little-endian TLP frames** (`asp_tlp64.h`) and **CTF 1.8 trace streams** (Stream 3 runtime stats, Stream 4 PC profiler, Stream 5 timeline spans, Streams 64 to 255 app-owned):

```text
C++ firmware (E906 / E902 / Pico 2 W / Linux)  --+
MicroPython (E906)                             --+--> 64B TLP (CRC32) + CTF 1.8 --> AbstractX Studio Core
FPGA RTL (abstractx-fpga / pio2 on Zynq-7020)  --+                                  |-- Timeline & IRQs
                                                                                    |-- TLP Bus Debugger
                                                                                    |-- Source Browser (CPP/RTL)
                                                                                    |-- Event Log & Profiles
                                                                                    |-- Plugin SDK (--plugin)
```

Because those contracts are fixed, the same core tools apply across targets:
* **TLP Bus Debugger:** decodes headers, tags, channels, and payload fields and verifies IEEE 802.3 CRC32 (`ok`, `BAD`, or `-`) identically whether the packet came from a C++ coroutine or `asp_router.sv` on a Tang Nano 20K.
* **Source Browser:** switches between `CPP` and `RTL` (`.sv`, `.v`). External repositories register their own C++ or SystemVerilog directories via `StudioContext.add_source_root(..., mode="CPP" | "RTL")`.
* **Headless CI profiler:** `tools/profile_report.py` reads the same CTF 1.8 captures without opening a GUI.
* **Connection bar and profiles:** dynamically discovers hardware profiles in `tools/visualizer/profiles/*.json`, runs MemBrowse/SpecTrace checks off the render thread, and lets plugins register their own transports.

Domain interfaces live in plugins rather than in core Studio. Specifically, `tools/visualizer/flight_plugin.py` is the built-in **reference example plugin** for an A5E/A7Z board with compass, GPS, and IMU sensors. It exists so other teams have a working template. External repositories such as `inav-real` (C++/Linux/E902 flight stack) and `abstractx-fpga` (SystemVerilog/Verilator/Tang Nano 20K console) ship their own plugins and hide the example panel:

```bash
python3 tools/visualizer/abstractx_studio.py --no-builtin-flight --plugin /path/to/studio_plugin.py

# Or discover packages registered under entry-point group "abstractx.studio_plugins":
python3 tools/visualizer/abstractx_studio.py --no-builtin-flight --discover-plugins
```

The plugin SDK (`tools/visualizer/sdk/`) now exposes shared services (`sdk/board_bridge.py` for SSH/RPMsg bridging, `sdk/tlp.py` for CRC32 and Auto-DMA packet encoding) and a typed `StudioContext` subclassing `dict`. Plugins can register Core tabs, transports, and external source roots while staying compatible with older dict-style access:

```python
from sdk import AbstractXStudioPlugin

class ExampleBoardPlugin(AbstractXStudioPlugin):
    def __init__(self):
        super().__init__(name="Example Board", version="0.1")
        self.connected = False

    def on_init(self, context):
        context.add_source_root("/path/to/src", mode="CPP", label="board")
        context.register_transport(
            "board-link",
            connect_cb=lambda: setattr(self, "connected", True),
            disconnect_cb=lambda: setattr(self, "connected", False),
            status_cb=lambda: self.connected,
        )

    def on_tlp_packet(self, tlp_header, payload_dict):
        pass

    def render_ui(self, delta_time=0.0, state=None):
        pass

    def on_shutdown(self):
        self.connected = False

def create_plugin():
    return ExampleBoardPlugin()
```

---

## 7. How we are making it better (cleanup and open work)

As AbstractX grew to cover multiple MCUs, Linux SoCs, and FPGAs, it accumulated copied headers, outdated documentation, and tightly coupled Studio code. Recent work focused on reducing that surface area:

* **One-way 3-layer workspace via Google `repo` and `ABSTRACTX_PATH`.** Layer 0 is `AbstractX` (runtime, `asp_tlp64.{h,hpp}`, SpecTrace tools, Studio SDK). Layer 1 holds specialized repos (`abstractx-fpga`, `pio2`, `abstractx-pico2-offload`, `inav-real`). Layer 2 (`flight`) pins commits in `default.xml` and runs integration tests. Copied TLP headers and SpecTrace scripts were deleted from `abstractx-fpga`, and `check_isolation.py` reports 0 violations across `abstractx-fpga`, `pio2`, and `abstractx-pico2-offload`.
* **Studio SDK decoupling.** The SSH/RPMsg bridge and TLP CRC32 helpers were moved out of `flight_plugin.py` and `abstractx_studio.py` into `tools/visualizer/sdk/`. All five plugin hooks (`on_init`, `on_tlp_packet`, `render_ui`, `render_menu_items`, `on_shutdown`) are wired with exception isolation, dual-import `issubclass` bugs are fixed, and `--discover-plugins` supports `importlib.metadata` entry points.
* **Core runtime fixes and sanitizer gate.** Review fixes addressed `CoroutineIoEngine` tag reuse/cancellation and posted `async_write`, `SequenceIn::restart()`, `asio_host::detach()` wake races, `runtime.cpp` trace shutdown ordering, Zynq `InterruptGuard` waiting, and E902 SPI bus 1 aliasing. `./tools/gate.sh` passed on 2026-12-31: plain host 161/161, ASan/UBSan 155/155, TSan 155/155, and 30/30 shared variables carry ownership notes.
* **Automated doc and skill checks.** `tools/spectrace_matrix.py` now catches dangling skill symlinks and broken `#anchor` links. Hardcoded local paths were removed from `.vscode/*.json` and active helper scripts (`tools/run_vivado_check.py`, `tools/run_sitl_gui_demo.py`, `tools/render_end_to_end_walkthrough.py`).

### What is still open

Being honest about gaps matters more than listing finished items:

* `targets/esp32p4` is still a stub with no back end.
* Pico 2 W core split ran on hardware (2026-11-03), but DRDY auto-DMA is not complete yet.
* Zynq-7020 (`pio2`) is specified and simulated; silicon bring-up in this workspace is pending.
* SpecTrace tag coverage is 263/288 (91.3%, with 25 declared planned), while the formal verification ledger is only 3/288 (1.0%) recorded as `VERIFIED`.
* `AbstractX/rtl/pio` is still a git submodule pointing back to `pio2`, and 15 legacy path references remain in older logs/HOWTOs inside `AbstractX`.
* `abstractx-fpga` and `pio2` still carry pre-existing SpecTrace drift from extracted RTL and planned files.

---

## 8. Generating Blogger HTML from this Markdown

This article is maintained in Markdown and converted into a Blogger-ready HTML fragment (scoped CSS, GitHub URLs for images and repo links, no `<html>`/`<body>` wrapper) with:

```bash
python3 tools/md_to_blogger_html.py docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.md \
  -o docs/articles/ABSTRACTX_OVERVIEW_AND_ECOSYSTEM.html \
  --repo-raw-base https://raw.githubusercontent.com/tcmichals/AbstractX/main \
  --repo-blob-base https://github.com/tcmichals/AbstractX/blob/main
```

---

## 9. References

* System overview and multi-repo flow: [`docs/SYSTEM.md`](../SYSTEM.md)
* Linux vs FreeRTOS vs AbstractX (Cubie A5E E906): [`linux-vs-freertos-vs-abstractx/README.md`](./linux-vs-freertos-vs-abstractx/README.md)
* Cubie A7Z E902 latency measurements: [`A7Z_IMU_LATENCY.md`](./A7Z_IMU_LATENCY.md)
* Cubie A5E E906 sensor bring-up guide: [`INTRO_ABSTRACTX_HETEROGENEOUS_DEVELOPMENT.md`](./INTRO_ABSTRACTX_HETEROGENEOUS_DEVELOPMENT.md)
* Studio plugin specification: [`tools/visualizer/USER_PLUGIN_SPECIFICATION.md`](../../tools/visualizer/USER_PLUGIN_SPECIFICATION.md)
* SpecTrace guide: [`docs/SPECTRACE_GUIDE.md`](../SPECTRACE_GUIDE.md)
