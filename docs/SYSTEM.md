# AbstractX System Overview

This document is the single top-down map of **AbstractX**: what it is, how the C++20 runtime works, how it runs inside host loops and on silicon targets, how telemetry flows into **AbstractX Studio** (and its plugins), and how **SpecTrace** governs requirements, code, tests, and evidence.

For normative requirements, each `*SPECIFICATION.md` wins over this overview.

---

## 1. System Scope & Architectural Split

AbstractX is a freestanding, zero-heap C++20 coroutine runtime and packet-routed I/O architecture for heterogeneous embedded systems (MCUs, Linux + co-processor SoCs, and FPGAs).

**Core invariant (`[SPEC-ARCH-14]`):** dedicated I/O accelerators own the slow/jittery sensor and actuator buses (SPI, I2C, UART, GPIO DRDY, DMA), run the fast path where samples land, and hand results in blocks over shared-memory rings or TLP links. Linux or the application core never sits on per-sample sensor bus interrupts.

**What AbstractX is not:**
* Not a preemptive RTOS (it can run bare-metal *or* inside a single FreeRTOS / Linux thread).
* Not a concrete sensor-driver library (prototype chip drivers live in `applib/`, never in `include/abstractx/` or `src/`, `[SPEC-ARCH-12]`).
* Not a flight controller (flight stacks such as `inav-real` consume AbstractX from their own repository).

```mermaid
flowchart TD
    subgraph SPEC["SpecTrace Governance (docs/SPECTRACE.md)"]
        S_DOCS["*SPECIFICATION.md ([SPEC-*])"]
        S_SKILLS[".agents/skills/ + .claude/skills"]
        S_EV["tools/trac.py + evidence/ + engineering_log.md"]
    end

    subgraph APP["Application & Prototype Drivers"]
        A_APPS["apps/* & external consumers (e.g. inav-real)"]
        A_DRV["applib/ (prototype sensor drivers)"]
    end

    subgraph CORE["Core C++20 Runtime (include/, src/)"]
        C_RT["abstractx::init / spawn / step / trace_finish"]
        C_CORO["coro::Task<T> + 64B Static Frame Pool + when_all/when_any"]
        C_DISP["DomainDispatcher + InterruptLock + AsyncQueue"]
        C_TLP["Tlp64 (64B LE) + SequenceOut/In + IoEngine / CoroutineIoEngine"]
        C_HAL["Pure HAL Interfaces (ISpi, II2c, IUart, ITimer, IGpio)"]
    end

    subgraph HOST["Host Event Loops (hosts/)"]
        H_POSIX["hosts/posix (eventfd + ppoll)"]
        H_ASIO["hosts/asio (Boost.Asio + steady_timer)"]
        H_RTOS["hosts/freertos (WAIT / XTIMER / TICK_HOOK)"]
    end

    subgraph TGT["Targets & Fabrics (targets/, hw/, rtl/)"]
        T_LINUX["Linux (spidev / epoll / AsyncShmLink)"]
        T_E906["Allwinner E906 (Cubie A5E, RPMsg)"]
        T_E902["Allwinner E902 (Cubie A7Z, SHM)"]
        T_PICO["Pico 2 / 2 W (RP2350, Core 1)"]
        T_ZYNQ["Zynq-7000 (rtl/ + rtl/pio pio2)"]
        T_FPGA["Non-Zynq FPGAs (external abstractx-fpga)"]
    end

    subgraph OBS["Observability & AbstractX Studio (tools/visualizer/)"]
        O_CTF["ITraceTransport -> CTF Streams 3, 4, 5 & 64..255"]
        O_HEAD["Headless: profile_report.py, runtime_stats.py, event_streams.py"]
        O_UI["abstractx_studio.py (Core Tabs, TLP CRC32, Event Log, Source Map)"]
        O_PLUG["Plugin SDK: AbstractXStudioPlugin (--plugin, --no-builtin-flight)"]
    end

    A_APPS --> C_RT
    A_APPS --> A_DRV
    A_DRV --> C_HAL
    C_RT --> C_CORO
    C_CORO --> C_DISP
    C_CORO --> C_TLP
    C_TLP --> C_HAL
    H_POSIX --> C_RT
    H_ASIO --> C_RT
    H_RTOS --> C_RT
    C_HAL --> T_LINUX
    C_HAL --> T_E906
    C_HAL --> T_E902
    C_HAL --> T_PICO
    C_TLP --> T_ZYNQ
    C_TLP -.->|"64B TLP + dual-SPI spec"| T_FPGA
    C_RT --> O_CTF
    O_CTF --> O_HEAD
    O_CTF --> O_UI
    O_UI --> O_PLUG
    S_DOCS -.->|"// @impl"| CORE
    S_DOCS -.->|"// @impl"| TGT
    S_DOCS -.->|"// @impl"| O_UI
    S_SKILLS -.->|"// @verifies"| S_EV
```

---

## 2. Core C++20 Runtime (`include/`, `src/`)

| Layer | Files | Role |
| :--- | :--- | :--- |
| **Lifecycle & Loop** | `include/abstractx/abstractx.hpp`, `src/runtime.cpp` | `init(config)` initializes platform, trace sink/writer thread, event buffers, and I/O processor; `spawn(task, name)` registers coroutines into the fixed pool; `step()` runs one cooperative pass and returns the next deadline (`kNow`, microsecond timestamp, or `kNever`); `trace_finish(timeout_ms)` drains pending trace data before closing the sink. |
| **Coroutines & Static Pool** | `include/asp_coro.hpp`, `include/abstractx/coro.hpp` | `coro::Task<T>`, 64-byte-aligned static frame pool with intrusive exact-size free list (0 B heap), and structured combinators (`when_all`, `when_any`, `with_timeout`). |
| **Dispatch & Synchronization** | `include/abstractx/domain_dispatcher.hpp`, `include/abstractx/interrupt_lock.hpp`, `include/abstractx/wake.hpp`, `include/abstractx/async_queue.hpp` | `abstractx::post()` / `post_from_isr()` is the single path from ISRs/workers to `step()` (checked by `tools/audit_coro_contracts.py`). `InterruptLock` masks interrupts on bare metal and uses recursive PI mutexes on Linux. `AsyncQueue<T, N>` provides static lock-free SPSC channels for the primary-paced ingestion pattern. |
| **64-Byte TLP & Rings** | `include/asp_tlp64.h`, `include/asp_tlp64.hpp`, `include/tlp_ring.hpp`, `include/shm_tlp_ring.hpp`, `include/abstractx/tlp_sequence.hpp` | Fixed 64-byte little-endian frames (20 B header, 40 B payload, 4 B IEEE 802.3 CRC32 trailer, `[SPEC-TLP-01]`), lock-free SPSC/MPSC/shared-memory rings, and `tlp::SequenceOut` / `SequenceIn` gap counters (`[SPEC-TLP-08]`). |
| **I/O Engine** | `include/abstractx/hal/io_engine.hpp`, `include/asp_coro.hpp` | `IoEngine` services split transactions, auto-DMA triggers, and per-bus arbitration; `CoroutineIoEngine` exposes `async_read()`, posted `async_write()`, `async_transact()`, and `async_await_stream()` with awaiter-owned result slots and ownership-checked cancellation destructors (`[SPEC-ARCH-09]`, `[SPEC-ARCH-16]`). |
| **Pure HAL Interfaces** | `include/abstractx/hal/*.hpp` | Abstract `ISpi`, `II2c`, `IUart`, `ITimer`, `IGpio`, `IIoProcessor`. Concrete prototype drivers live separately in `applib/`. |

Zero-copy rule (`[SPEC-ARCH-08]`): producers borrow a transport buffer (`acquire`), fill it in place, and hand it back (`commit`). Exact per-target mechanisms live in each target's `SPECIFICATION.md`.

---

## 3. Host Event-Loop Integration (`hosts/`)

AbstractX owns no background loop, OS thread, or timer of its own (`[SPEC-ARCH-15]`). A host registers `WakeHooks` (`set_wake`, `wake`, `wake_from_isr`), calls `step()`, and sleeps until the returned deadline or a wake signal. AbstractX coroutines never mix with external coroutine libraries (no `asio::awaitable`, `co_spawn`, or Boost.Cobalt).

| Host | Directory | Integration Mechanism |
| :--- | :--- | :--- |
| **POSIX** | `hosts/posix/` | `eventfd` + `ppoll` waiting on deadline and wake fd |
| **Boost.Asio** | `hosts/asio/` | `asio::post` pump handler + `steady_timer`; `detach()` quiesces in-flight `wake_hook()` calls before destroying `io_context` |
| **FreeRTOS** | `hosts/freertos/` | Runs inside a single RTOS task (`WAIT` / `XTIMER` / `TICK_HOOK` modes); RTOS keeps sole authority over `mtimecmp` (`[SPEC-E906-RTOS-03]`) |

---

## 4. Target Contract & Concrete Silicon (`targets/`, `hw/`, `rtl/`)

All targets implement the shared contract in [`targets/SPECIFICATION.md`](../targets/SPECIFICATION.md): initialization order, single-pass `step()` order, race-free sleep/wake closure, and bus ownership.

| Target | Specification | Role & Status |
| :--- | :--- | :--- |
| **Linux Host** | [`targets/linux/SPECIFICATION.md`](../targets/linux/SPECIFICATION.md) | Native x86_64/AArch64 runtime, `epoll` reactor, `AsyncShmLink`, off-thread trace writer (`[SPEC-TRACE-11]`), Linux RT/FS/output helpers; runs the host/ASan/TSan suite. |
| **Allwinner E906 (Cubie A5E)** | [`targets/allwinner_e906/SPECIFICATION.md`](../targets/allwinner_e906/SPECIFICATION.md) | RV32IMAFCX co-processor, CLIC, DMA, RPMsg (`1024`/`1025`/`1026`), strict zero-heap CI enforcement (`[SPEC-E906-MEM-03]`). Built and measured on board. |
| **Allwinner E902 (Cubie A7Z)** | [`targets/allwinner_e902/SPECIFICATION.md`](../targets/allwinner_e902/SPECIFICATION.md) | RV32EC co-processor (no A-ext, no FPU, 128 KB SRAM), shared-memory & FPGA SPI link. Measured at 4 kHz IMU with zero loss. |
| **Raspberry Pi Pico 2 / 2 W** | [`targets/pico2w_rp2350/SPECIFICATION.md`](../targets/pico2w_rp2350/SPECIFICATION.md) | Dual Cortex-M33 RP2350. With Wi-Fi on: Core 1 runs AbstractX, Core 0 runs CYW43/lwIP (`ABSTRACTX_PICO_WIFI`, `[SPEC-PICO-CFG-01]`). Core split ran on board; DRDY auto-DMA open. |
| **QMTech / ALINX Zynq-7000** | [`hw/zynq7000/SPECIFICATION.md`](../hw/zynq7000/SPECIFICATION.md) | AXI4-Lite control plane (`rtl/asp_tlp_axil_master.sv`), `asp_router.sv`, and `pio2` (`rtl/pio`) over UIO rings. |
| **ESP32-P4** | [`targets/esp32p4/SPECIFICATION.md`](../targets/esp32p4/SPECIFICATION.md) | Dual RISC-V RV32IMAFC target. Stub skeleton only (not yet linkable). |
| **Non-Zynq FPGAs (Tang Nano / Primer)** | External repo [`abstractx-fpga`](https://github.com/tcmichals/abstractx-fpga) | Standalone Wishbone + fixed-function cores repo; shares only the 64-byte little-endian TLP and dual-SPI wire contract (co-simulated in `sim/test_e902_fpga_cosim.cpp`). |

### Internal SoC Coprocessor Boot & Handoff Pattern (E906 / E902)

On Linux SoCs that already include an auxiliary on-die RISC-V core (Cubie A5E E906, Cubie A7Z E902), AbstractX attaches without a second MCU chip, RTOS, or RPC daemon:

1. **Device-tree overlay** assigns sensor buses, interrupt lines, and a shared SRAM window to the internal core so Linux leaves them untouched.
2. **Linux `remoteproc`** loads the compiled AbstractX firmware ELF onto the internal core after Linux boots.
3. **On-chip SRAM execution** runs freestanding C++20 coroutines directly on the internal core, driving SPI, I2C, UART, and GPIO data-ready interrupts (plus an optional Dual-SPI FPGA link to `abstractx-fpga` for DShot, PWM, NeoPixel, or ESC UART channels).
4. **Shared-memory handoff** writes results into a fixed SRAM ring (such as the 4 KB SRAM A2 ring at `0x73000` on A7Z) or RPMsg endpoints so Linux reads blocks without taking per-sample sensor interrupts.

---

## 5. Observability, CTF Tracing & AbstractX Studio

AbstractX treats runtime observability as a first-class pipeline from silicon to screen (`AGENTS.md §10.12`):

1. **On-target zero-copy trace emission (`include/abstractx/trace/`)**:
   * **Stream 3** — `runtime_stats` (`[SPEC-TRACE-08]`): CPU busy/idle cycles, task run/max cycles, pool/queue high-water marks, driver events/errors, trace discards.
   * **Stream 4** — PC-sampling profiler (`[SPEC-TRACE-09]`): periodic PC samples symbolized offline/live with `addr2line -i`.
   * **Stream 5** — Cycle-accurate timeline (`[SPEC-TRACE-10]`): ISR/DMA and coroutine execution spans.
   * **Streams 64..255** — Application-owned streams (`[SPEC-TRACE-12]`, e.g., blackbox logs or link counters).
   * On Linux, `TraceConfig::writer_thread` moves file/socket writes off the real-time thread (`[SPEC-TRACE-11]`).
2. **Headless decoders & CLI profiler**:
   * `tools/profile_report.py --elf FIRMWARE.elf` prints runtime stats, profiler hotspots, and timeline summaries directly from CTF streams.
   * `tools/visualizer/runtime_stats.py`, `event_streams.py`, `live_profile.py`, and `raw_sensor_frames.py` are GUI-free decoders pinned by tests against C++-emitted binary bytes.
3. **AbstractX Studio (`tools/visualizer/abstractx_studio.py`, [`tools/visualizer/SPECIFICATION.md`](../tools/visualizer/SPECIFICATION.md))**:
   * Live-by-default Dear ImGui / `imgui-bundle` workbench (`--sim` enables synthetic demo data, `[SPEC-STUDIO-14]`).
   * Core Studio tabs (CPU & Topology, Coroutine Inspector, Flow Integrity, Timeline, Source Browser heat map, MemBrowse CI, CLI Console), docked **TLP Bus Debugger** with real IEEE 802.3 CRC32 (`ok` / `BAD` / `-`, `[SPEC-STUDIO-04]`), and **System Event Log** with dynamic level filters and clipboard copy (`[SPEC-STUDIO-05]`).
   * Hardware profiles are discovered automatically from `tools/visualizer/profiles/*.json`.
   * MemBrowse and SpecTrace refresh buttons run on background threads so the render thread stays responsive.
4. **Plugin SDK & Downstream Workbenches (`tools/visualizer/sdk/`, `[SPEC-STUDIO-06]`)**:
   * Shared SDK services live under `tools/visualizer/sdk/` (canonicalized across `sdk.*` and `tools.visualizer.sdk.*` imports):
     * `sdk/board_bridge.py` — shared SSH/RPMsg live board bridge service (decoupled from `flight_plugin.py`).
     * `sdk/tlp.py` — 64-byte TLP IEEE 802.3 CRC32 verification (`verify_tlp_crc`) and Auto-DMA config packet builder (`build_auto_dma_cfg_tlp`).
     * `sdk/context.py` — typed `StudioContext(dict)` passed to `on_init(context)` with `register_tab()`, `register_transport()`, `add_source_root()`, and `log()` (100% backwards-compatible with plain `dict` access).
   * External domain tools subclass `AbstractXStudioPlugin` (`sdk/plugin.py`) and implement:
     * `on_init(context)` — receives a `StudioContext` with Studio state, addresses, port, `sim_mode`, `elf_path`, `repo_root`, `board_bridge`, `add_log`, and registration helpers (`register_tab`, `register_transport`, `add_source_root`).
     * `on_tlp_packet(header, payload)` — receives each decoded 64-byte TLP header/CRC status and payload bytes.
     * `render_ui(delta_time, state)` — draws the plugin's dockable window (exception-isolated so a plugin error shows an inline banner instead of crashing Studio).
     * `render_menu_items()` — injects actions into Studio's main menu bar.
     * `on_shutdown()` — releases sockets, threads, or child processes cleanly on exit.
   * Load plugins via `--plugin <path/to/plugin.py>` (supports `create_plugin()` factory, `PLUGIN_CLASS`, or subclass discovery; adds plugin dir to `sys.path`) or `--discover-plugins` (loads `importlib.metadata` entry points in group `abstractx.studio_plugins`). Pass `--no-builtin-flight` when hosting an external domain workbench (e.g., `inav-real` live/checkout plugins) without Studio's built-in compass/flight panel.

---

## 6. SpecTrace Governance & Continuous Verification

AbstractX uses **SpecTrace** ([`docs/SPECTRACE.md`](SPECTRACE.md)) to keep specs, code, tests, skills, and lessons aligned in git:

1. **Requirements (`[SPEC-*]`)** live in `*SPECIFICATION.md` files (author new app specs with `tools/create_app_spec.py` and `docs/SPEC_TEMPLATE.md`).
2. **Code tags (`// @impl [SPEC-*]`)** link implementations back to requirements (`tools/audit_specs.py` checks coverage across `include/`, `src/`, `hosts/`, `applib/`, `targets/`, `apps/`, `rtl/`, `tools/`).
3. **Test tags (`// @verifies [SPEC-*]`)** link C++, Python, and cocotb tests to requirements (`tools/spectrace_matrix.py --check-verifies`).
4. **Skills (`.agents/skills/<name>/SKILL.md`)** define repeatable checks (shared with Claude Code via `.claude/skills`, verified by `--check-skills`, including dangling symlink detection).
5. **Evidence & Matrix**: `tools/trac.py` records results in `docs/verification/evidence/`; `tools/spectrace_matrix.py --matrix` distinguishes tag presence from `VERIFIED` evidence.
6. **Engineering Log (`engineering_log.md`)**: every bug, tool defect, or process gap is recorded with a `category` (`product-bug`, `tool-bug`, `false-alarm`, `process-gap`, `hardware-fact`) and feeds back into stronger requirements and checks.

### Essential Daily Commands

```bash
# 1. C++ host build + ASan/UBSan + TSan + boundary + static analysis
./tools/gate.sh

# 2. Studio SDK, SpecTrace matrix, and diagram unit tests
pytest tests/test_visualizer_sdk.py tests/test_spectrace_matrix.py tests/test_render_diagrams.py
xvfb-run -a pytest tests/test_studio_gui_clicks.py

# 3. Traceability, link/#anchor, skill, parity, and invariant gates
python3 tools/audit_specs.py
python3 tools/spectrace_matrix.py --check-skills --check-links --check-untagged --check-drift --check-tests --check-verifies
python3 tools/render_diagrams.py --check
python3 tools/spec_to_doc.py --target rtl --check
python3 tools/check_register_parity.py
python3 tools/audit_coro_contracts.py && python3 tools/audit_boundaries.py && python3 tools/audit_hal_invariants.py && python3 tools/audit_ipc_invariants.py && python3 tools/boundary_review.py --check
./tools/rtl_lint.sh
```

---

## 7. Where to Go Next

* Core requirements: [`docs/DESIGN_SPECIFICATION.md`](DESIGN_SPECIFICATION.md)
* Target contract & how to add a target: [`targets/SPECIFICATION.md`](../targets/SPECIFICATION.md)
* HAL contracts: [`docs/tier2_contracts/HAL_INTERFACES.md`](tier2_contracts/HAL_INTERFACES.md)
* 64-byte TLP wire contract: [`docs/tier2_contracts/TLP_BUS_SPECIFICATION.md`](tier2_contracts/TLP_BUS_SPECIFICATION.md)
* Adding drivers, sensors, or plugins: [`docs/ARCHITECTURE_AND_EXTENSIBILITY.md`](ARCHITECTURE_AND_EXTENSIBILITY.md)
* Studio specification: [`tools/visualizer/SPECIFICATION.md`](../tools/visualizer/SPECIFICATION.md)
* SpecTrace normative spec: [`docs/SPECTRACE.md`](SPECTRACE.md)
* Full documentation index: [`docs/README.md`](README.md)

---

## 8. Multi-Repo Workspace Flow (Google `repo` + `ABSTRACTX_PATH`)

In the flight workspace, `AbstractX` is **Layer 0** — downstream repositories never copy AbstractX headers, SpecTrace tools, diagram renderers, or the Studio SDK:

| Layer | Repository | Role & How It Uses `AbstractX` |
| :--- | :--- | :--- |
| **Layer 0** | `AbstractX` | C++20 runtime, 64-byte TLP wire contract (`include/asp_tlp64.h`), SpecTrace/diagram tools (`tools/`), Studio + Plugin SDK (`tools/visualizer/`). Zero dependency on sibling FPGA/flight repos. |
| **Layer 1** | `abstractx-fpga`, `pio2`, `abstractx-pico2-offload`, `inav-real` | Consume `AbstractX` via `ABSTRACTX_PATH` (CMake, SpecTrace `--root .`, `render_diagrams.py`, `AbstractXStudioPlugin` `--plugin`). |
| **Layer 2** | `flight` (`default.xml`) | Google `repo` manifest pinning compatible commits and passing `-DABSTRACTX_PATH`, `-DABSTRACTX_FPGA_DIR`, and `-DPIO2_DIR` explicitly. |

Standalone `AbstractX` builds skip optional cross-repo co-simulation (`sim_test_e902_fpga_cosim` returns exit 77 unless `ABSTRACTX_FPGA_DIR` is set).
