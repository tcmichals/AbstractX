# AbstractX AI Agent Guidelines & Architecture Invariants

This file defines the mandatory engineering rules and architectural invariants for all AI coding agents working on the AbstractX repository. **These rules are non-negotiable and strictly enforced.**

---

**Supported AI tools**: VS Code / GitHub Copilot (`.github/copilot-instructions.md`),
Claude Code (`CLAUDE.md`, `.claude/skills` -> `.agents/skills`) and Antigravity / Gemini (`.agents/rules/`, `GEMINI.md`).
Each of those files only points here; every rule lives in this file.

## 0. The Operating Loop (every agent, every change; read this first)

AbstractX is **not plain RAG**. Requirements are retrieved to ground the work
(that part is RAG), but every claim is then **checked by a skill, recorded as
evidence in git, and every miss feeds back** into the requirements and the checks.
Over time the git history is the database that shows whether the project, and
the tools that check it, are getting better. Details:
[`docs/SPECTRACE_GUIDE.md`](docs/SPECTRACE_GUIDE.md).

1. **Retrieve before changing code.** Read the governing `[SPEC-*]` sections
   (`python3 tools/spectrace_matrix.py --changes --prompt` lists them for a change).
2. **Spec first.** Change the requirement (what and why) before the code.
3. **Check with skills, not memory.** Run the skills in `.agents/skills/` named in
   each requirement's `Verified by` line, the same way every time.
4. **Record everything, in git:**
   - results and numbers (tests, sanitizers, RTL sim, memory, FPGA fit, board runs)
     go in the commit message now, and in the evidence ledger once it exists
     (`SPECTRACE_GUIDE.md` §4);
   - every lesson goes in `engineering_log.md` with a category: `product-bug`,
     `tool-bug`, `false-alarm`, `process-gap` or `hardware-fact`.
5. **Record misses honestly.** When something was missed by a check, a tool, a
   review or by you: what was missed, which check should have caught it, and why
   it did not. Fix the requirement, then add or fix a check and **show it fails on
   the old code and passes on the new**.
6. **Never claim done without evidence**, and end every report with what was not
   checked (target, hardware, tool).
7. **Commit and push** when a piece of work is done; results travel with the change.

---

## 1. Core Rule: Markdown Drives the Code (SSOT)

1. **Single Source of Truth**: All architectures, hardware memory maps, peripheral contracts, and multi-rate dataflows are specified in Markdown first (`SPECIFICATION.md`).
2. **Read Before Writing**: Before modifying or creating code in `apps/`, `targets/`, or `include/`, you MUST read the corresponding `SPECIFICATION.md` document.
3. **Create Spec First**: When creating a new application or driver, you MUST generate its `SPECIFICATION.md` first (using `python3 tools/create_app_spec.py`) before writing any C++ implementation.
4. **Traceability Mandate**: Every requirement in a specification must have a unique tag (`[SPEC-*]`), and the implementing C++ code must carry a matching `// @impl [SPEC-*] <file_path>` tag. Validate with `python3 tools/audit_specs.py`.

---

## 2. Freestanding C++20 Invariants (Zero Heap & No STL Containers)
All code under `include/`, `drivers/`, `apps/`, and `targets/` must remain freestanding-compatible for bare-metal dual-core MCUs:
* **Strictly Prohibited Headers & Calls**:
  - `<iostream>`, `<mutex>`, `<thread>`, `<condition_variable>`, `<vector>`, `<list>`, `<map>`, `<queue>`, `<string>`.
  - `operator new`, `operator delete`, `malloc()`, `free()`.
* **Permitted Primitives**:
  - `<coroutine>`, `<atomic>`, `<array>`, `<optional>`, `<variant>`, `<tuple>`, `<cstdint>`, `<cstddef>`, `<utility>`, `<cmath>`.
  - `etl::*` embedded template library containers (e.g. `etl::queue_spsc_isr`).
  - Statically pooled allocations (`SpscRingBuffer`, `AsyncQueue`, `SpscTlpRing`).

### Zero-Copy Data Plane `[SPEC-ARCH-08]`
* **Top-level rule: no memory copies** between a data producer and its transport. The producer borrows the transport's buffer (`acquire`), fills it in place, and hands the same buffer back (`commit`).
* **How is architecture-specific** and lives in each target's `SPECIFICATION.md` (E906: RPMsg buffers in SRAM; Pico 2 W / ESP32-P4: lwIP `PBUF_POOL` pbufs; Linux: static pool, kernel copy allowed). Write that per-target mapping *before* implementing, and do not add a `memcpy` or copy loop to a data path to make something work.

---

## 3. Execution Model: Simple Event Loop, Event-Driven Drivers & Hardware X-Fabric
The AbstractX execution model is grounded in two software basics and a symmetrical hardware X-fabric:
1. **Simple Poll Event Loop (`abstractx::step()`)**:
   - The cooperative execution context that continuously processes events and pumps the dispatcher.
   - **Sole context that calls `.resume()`.**
   - **NEVER** executes blocking I/O calls (`delay_ms`, `ioctl`, polling spinloops). Yields cooperatively via `co_await`.
2. **Completely Event-Driven Driver API (Zero Blocking, ISR / DMA)**:
   - Drivers dispatch transactions directly to hardware (DMA, ISR, PIO, DIO pin triggers) and yield execution.
   - **NEVER calls `.resume()` directly from ISRs or DMA workers.** Communicates exclusively by pushing completions/packets into lock-free SPSC rings and signaling doorbells.
3. **The host drives AbstractX; coroutine runtimes never mix** `[SPEC-ARCH-15]`:
   - AbstractX owns no loop, thread or OS timer. The host (Boost.Asio on Linux, a FreeRTOS task, the bare-metal `wfi` loop) calls `abstractx::step()` on an event or a deadline.
   - **Never mix Asio (or any other coroutine library) with AbstractX coroutines.** No `asio::awaitable`, `use_awaitable`, `co_spawn`, `asio::experimental::coro` or Boost.Cobalt anywhere. On Linux, Asio is only the host pump and the completion handlers inside driver awaiters (the Linux "ISR"). Checked by `tools/audit_coro_contracts.py`.
4. **Symmetrical Hardware FPGA X-Fabric**:
   - Synthesizable full-crossbar switch fabric (`asp_router.sv`) routing 64-byte TLPs to and from the bus, with hardware DMA and ISRs on physical DIO lines.

---

## 4. Zero Synchronous Bus I/O Mandate
1. Public HAL interfaces (`ISpi`, `II2c`, `IUart`, `ITimer`) and device drivers MUST NOT add new synchronous blocking transfer methods. Synchronous SPI bus methods (`transfer_sync`, `transfer_byte`) and driver sync `init()` have been eliminated. Any remaining synchronous fallbacks on other buses are tolerated **only for pre-scheduler bring-up** and MUST NOT be called from a coroutine or from `abstractx::step()`.
2. Driver lifecycles and register transactions MUST be asynchronous C++20 coroutines returning `coro::Task<bool>`:
   - `co_await dev.init_async()`
   - `co_await dev.read_reg_async(reg)`
   - `co_await dev.write_reg_async(reg, val)`
   - `co_await dev.next_sample_async()`

---

## 5. Multi-Rate Sensor Ingestion: The Primary-Paced Channel Pattern
When building applications that ingest multiple sensors running at different rates (e.g. 8 kHz IMU, 50 Hz Magnetometer, 10 Hz GPS):
* **BANNED**: Do NOT write fragmented state machines with tick counters or modulus prescalers (`if (++counter % 80 == 0)`).
* **MANDATED**: Use the **Primary-Paced Coroutine Channel Pattern**:
  1. Each sensor driver has a dedicated coroutine producer streaming into an `AsyncQueue<SampleType, N>`.
  2. The primary high-rate sensor (e.g. IMU DRDY) acts as the physical clock: the fusion loop awaits it with `co_await g_imu_channel.pop()`.
  3. Auxiliary lower-rate sensors (Mag, GPS, Baro) are drained non-blockingly on each tick using `while (g_mag_channel.try_pop(mag))`.
  4. The control flow is **100% linear**, readable, and free of race conditions.

---

## 6. Multi-Target Silicon Portability (Zero Application `#ifdef`s)
Applications written against `abstractx::` MUST compile and run identically across all supported platforms without target preprocessor conditionals:
1. **Raspberry Pi Pico 2 / Pico 2 W**: Dual ARM Cortex-M33 @ 150 MHz, hardware single-precision FPU. With Wi-Fi on (Pico 2 W): Core 1 runs AbstractX, Core 0 only Wi-Fi. With Wi-Fi off (Pico 2, or a Pico 2 W with the radio unused): a plain SDK program on Core 0, no CYW43 or lwIP (`ABSTRACTX_PICO_WIFI`, [SPEC-PICO-CFG-01]).
2. **Espressif ESP32-P4**: Dual RISC-V RV32IMAFDC @ 400 MHz, hardware FPU, Core 1 coroutines, Core 0 GDMA + Wi-Fi 6.
3. **Allwinner Cubie A5E (Pure Silicon / No FPGA)**: Quad AArch64 @ 1.4 GHz Linux + XuanTie E906 RISC-V coprocessor, shared SRAM rings + `sun6i-msgbox`, driving on-chip SPI1, TWI1, UART3 (the header ports, [SPEC-E906-HAL-04]).
4. **Allwinner Cubie A5E + FPGA (Hardware X-Fabric)**: Quad AArch64 @ 1.4 GHz + XuanTie E906 + FPGA over the TLP link: a Gowin FPGA (Tang Nano) runs the Wishbone fabric of [abstractx-fpga](https://github.com/tcmichals/abstractx-fpga); the Zynq-7020 runs `asp_router.sv` with pio2 (section 11).
5. **Desktop SITL**: Native Linux x86_64 / AArch64 under GDB/ASan with software loopback.

All platform-specific clock initialization, core allocation, and pinmux are handled autonomously inside `abstractx::init(config)`.

### Toolchain Standardization: `~/.tools`, xPack GNU GCC & newlib-nano
All bare-metal cross-compilation environments in AbstractX MUST adhere to the standardized toolchain layout:
1. **Toolchain Location Standard (`~/.tools/`)**:
   - ARM Cortex-M: `~/.tools/xpack-arm-none-eabi-gcc-*/bin/arm-none-eabi-`
   - RISC-V Bare-metal: `~/.tools/xpack-riscv-none-elf-gcc-*/bin/riscv-none-elf-`
   - Xtensa Bare-metal / DSP: `~/.tools/xtensa-esp-elf/bin/xtensa-esp32-elf-` / `xtensa-esp-elf-` / `~/.tools/xtensa-hifi4-gcc/`
   - Raspberry Pi Pico SDK: `~/.tools/pico/pico-sdk` (or `~/.tools/pico-sdk`)
   - FPGA Tools: `~/.tools/oss-cad-suite/bin`
2. **Nano Libc Mandate (`--specs=nano.specs`, `--specs=nosys.specs`)**:
   - All bare-metal ARM and RISC-V targets MUST link with `newlib-nano` (`--specs=nano.specs`) to eliminate bloated standard library I/O, heavy string formatting, and dynamic heap stubs.
   - Combined with `-fno-exceptions`, `-fno-rtti`, `-nostartfiles`, and freestanding C++20, this keeps binaries small; sizes are measured per build (`analyze_elf_size.sh`, e.g. `e906_repl_app` 141.9 KB of 192 KB `SRAM_FAST` on 2026-11-06), never promised. Zero heap is the rule, checked on the whole symbol table by `tools/track_memory_footprint.py` ([SPEC-AUDIT-19]; `nm -u` missed defined symbols until 2026-11-06). The E906 is strict and every E906 image passes since 2026-11-06 ([SPEC-E906-MEM-03]; the build fails otherwise); the Pico 2 W may link a heap (SDK, CYW43, lwIP) and is reported, not failed.

### Hardware Timer & Comparator Ownership (Single Authority Invariant) `[SPEC-E906-RTOS-03]`
On targets where AbstractX executes alongside or hosted by an RTOS kernel (e.g. FreeRTOS on the XuanTie E906), the hardware core timer comparator (e.g. RISC-V `mtimecmp` at `0xE0004000`) has strictly **one owner**: the RTOS kernel.
* **AbstractX MUST NOT reprogram `mtimecmp` directly when running under an RTOS.** Writing to `mtimecmp` from both the kernel and AbstractX corrupts the OS tick schedule and starves coroutine timers.
* Call `hal::Timer::use_external_tick()` before `abstractx::init()` to disable all hardware comparator writes by AbstractX.
* AbstractX coroutine sleeps are served in the AbstractX task: `step()` returns the next deadline and the shared FreeRTOS host (`hosts/freertos/`) waits until it ([SPEC-ARCH-15]); AbstractX does not take the application's tick hook by default. Resolution is 1 ms (one kernel tick). This is expected architectural behavior, not a timer defect.
* Finer sub-millisecond sleeps or sampling profilers on such dual-runtime targets MUST use dedicated auxiliary MCU hardware timers (e.g. Allwinner htimers 9–14 at `0x07123000`, CLIC IRQs 25–27/41–43), never the primary kernel comparator.

---

## 7. Telemetry & CTF 1.8 Dynamic Schema Compliance
* Real-time flight loops MUST NOT perform string formatting or synchronous socket writes.
* Fused state and sensor packets are emitted as 64-byte `Tlp64` binary frames into `g_telemetry_ring`.
* Every telemetry packet must map to the dynamic barectf/CTF 1.8 schema (`trace_schema.json` and `trace/barectf_config.yaml`).
* Visualizers and GUI tools (`flight_display.py`, `abstractx_studio.py`) load the schema dynamically to decode fields, units, and widgets without hardcoded offsets.

---

## 8. GUI Architecture Invariants: Studio Workbench vs. USER Floating Canvas
The AbstractX Visualizer architecture (`abstractx_studio.py` and `flight_display.py`) enforces a strict, permanent separation of concerns between Application Domain and Silicon/Firmware Observability:

### Invariant 1: The USER Window is Strictly a Single Floating Canvas
1. **Dedicated User Domain**: The USER window contains exclusively application-domain instruments (PFD artificial horizon, 3D attitude wireframe, motor demands, altitude, ground speed, GPS tracking, and IMU scope).
2. **Zero Firmware Diagnostic Bleed**: The USER window MUST NOT embed low-level firmware plumbing, TLP packet inspectors, system event logs, or coroutine watchdogs.
3. **Decoupled Floating Canvas**: The USER window is an independent floating canvas window that can be freely dragged, resized, layered on top of the Studio workbench, or moved to a second monitor.

### Invariant 2: AbstractX Studio is the Unified Engineering Workbench
1. **Unified Observability Foundation**: AbstractX Studio occupies the main desktop workbench, housing all silicon, C++20 coroutine, SPU FPGA switch fabric, and transport diagnostics.
2. **Tab-First by Default, One Copy Each**: diagnostic surfaces are tabs in `CoreStudioTabBar` (Coroutine Inspector, CPU Gauges & Topology, Flow Integrity, Simple Trace, Timeline, Source Code & RTL, FPGA Peripherals, MemBrowse CI, CLI). The TLP Bus Debugger and System Event Log are always-docked windows (bottom of the workbench, reopened from the View menu) and are **not** also tabs: no surface is shown twice.
3. **Pop-to-Canvas Movable Windows**: Any diagnostic tab can be popped out onto the desktop canvas via `🗖 Pop to Canvas` to allow simultaneous multi-window comparison (e.g., inspecting coroutine suspensions alongside TLP packet hex streams and CPU load).
4. **Anti-Clutter Single-Source State**: When a tool is popped out to the canvas, its Studio tab displays a placeholder pointing to the active floating window with a 1-click `🗗 Pop In (Dock to Studio)` button—preventing duplicate rendering, desync, or screen confusion.

---

## 9. SpecTrace: Anti-Drift Adversarial Review & Autonomous Learning Gate
AbstractX implements **SpecTrace** ([`docs/SPECTRACE.md`](docs/SPECTRACE.md)), an autonomous closed-loop architecture connecting aerospace requirement traceability with AI reflexive learning.

Whenever fixing a bug, addressing an algorithmic refinement, resolving a test failure, or implementing an architectural refactor:
1. **Engineering Log Chronicle (`engineering_log.md`)**:
   - Record the mistake / bug, root cause, and lesson learned:
     `python3 tools/log_mistake.py --title "<Title>" --target "<Subsystem>" --spec "<SpecFile>" --tag "<Tag>"`
2. **SpecTrace Anti-Drift Adversarial Audit**:
   - Evaluate proposed changes against the 6 adversarial stages across both Markdown Specifications and Code:
     - Stage 0: Specification Markdown & SSOT Anti-Drift (Requirement tags `[SPEC-*]`, Mermaid diagrams, zero-heap & async mandates, spec-to-code parity)
     - Stage 1: Freestanding C++20 & Hardirq Concurrency (No dynamic allocations, forbidden STL headers, or ISR resumes)
     - Stage 2: Non-Blocking HAL & Coroutine Lifecycle (No synchronous delays/spins, symmetric cancellation)
     - Stage 3: Subsystem Contracts (Primary-Paced Channel Pattern, zero modulus prescalers)
     - Stage 4: Hardware Interconnect, 64B TLP Framing & Endianness (Static assert 64B, posted writes flush)
     - Stage 5: Adversarial Gatekeeper & Anti-Drift Directives (Deduplication, severity ranking, and generating prompt directives to fix `SPECIFICATION.md`)
3. **Spec Markdown Drives Code (SSOT First)**:
   - Use the adversarial review findings to **update the Markdown specification (`SPECIFICATION.md`) FIRST** with explicit `[SPEC-*]` requirements and diagrams so the mistake can never repeat.
   - NEVER modify C++ or RTL code until the spec reflects the design/bugfix decision.
4. **Traceable Code Implementation (Grand Traceability)**:
   - Implement the freestanding C++20 or RTL changes, tagging every modified block with `// @impl [SPEC-*] <file_path>` so algorithms can be mathematically traced and validated against the spec.
5. **Verification Gate**:
   - Run `python3 tools/audit_specs.py` to confirm 100% spec-to-code traceability.
   - Run the canonical review entry point `python3 tools/spectrace.py --review` (`--module <module>` for changed work; `--base-ref origin/main` for branch diffs; `--all-modules` only for an intentional full maintained-module sweep). Linux host code is excluded unless explicitly selected, and generated/vendor output is pruned.
   - Run `tools/gate.sh` (host suites, sanitizers, static analysis, boundary review) and the cocotb suites; report the numbers they print.

---

## 10. Behavioural Verification Gates (Traceability Is Not Correctness)
`audit_specs.py` only proves that tags exist. It found nothing wrong while four runtime bugs were present (see `engineering_log.md`, 2026-10-13). The following gates are mandatory in addition to Section 9:

1. **No unverified claims.** Never write "100% passing", "N/N tests", "verified", "formally verified", cycle counts, byte counts or footprint numbers into any Markdown unless the same change ran the command that produced them. Quote the command and its output in the commit message. If you did not run it, say "not verified".
2. **Run the real suite: plain, ASan/UBSan and TSan.** Before any commit touching `include/`, `src/`, `targets/linux/`, `tests/` or `sim/`, run `tools/gate.sh` (all three; a build error stops it before ctest, so a stale binary cannot pass; `--quick` = plain only, used by the opt-in pre-push hook). It runs these commands:
   ```bash
   cmake -S . -B build_host -DABSTRACTX_TARGET=host && cmake --build build_host -j && ctest --test-dir build_host
   cmake -S . -B build_asan -DABSTRACTX_TARGET=host -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer" \
         -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" && cmake --build build_asan -j && ctest --test-dir build_asan
   cmake -S . -B build_tsan -DABSTRACTX_TARGET=host -DCMAKE_CXX_FLAGS="-fsanitize=thread -O1 -g" \
         -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" && cmake --build build_tsan -j && setarch -R ctest --test-dir build_tsan
   ```
   A sanitizer report is a failing test, even if the binary exits 0. `setarch -R` (ASLR off) is required on kernels with a large `vm.mmap_rnd_bits`: without it TSan aborts at start at random with `FATAL: ThreadSanitizer: unexpected memory mapping` (exit 66), which is not a race (2026-11-04). `-fno-sanitize-recover=all` makes UBSan abort so ctest sees it; without it UBSan only prints and the test still "passes" (this hid misaligned coroutine frames until 2026-10-14).
3. **Lifetime review for every span/pointer handed across a boundary.** Any `std::span`, raw pointer or reference stored in a request that is completed later (DMA, ISR, worker thread, other core) MUST point at storage that outlives the completion: a member buffer or the awaiting coroutine frame, never a loop-local or a temporary. State the owner in a comment.
4. **Awaiter contract.** Every awaiter must (a) receive *its own* completion via `request.result_slot` (never pop "the next" result from a shared queue), (b) return `false` from `await_suspend` on submit failure instead of resuming inline, and (c) bind spans to its own members inside `await_suspend`, not the constructor.
5. **Steady-state tests.** Any change to coroutine, allocator, queue or driver code needs a test that runs the path at least 1000 times and asserts that `coro::coro_pool_high_water()`, queue depth and `Dispatcher::dropped_resumes()` do not grow. One-shot tests do not catch leaks.
6. **Tests drive coroutines like production does.** Unit tests must start a task once and then pump `Dispatcher::process()` (as `abstractx::step()` does). Calling `.resume()` on an outer task that is awaiting a child is undefined behaviour and is forbidden.
7. **Rules must match the code.** If a rule in this file contradicts existing code, fix one of them in the same change and record which in `engineering_log.md`. Never leave a known contradiction in place.
8. **Requirements, skills, evidence (`docs/SPECTRACE.md` Stage 2b).** Requirements (what/why) live in `*SPECIFICATION.md`; how things are checked lives in `.agents/skills/<name>/SKILL.md` (Claude Code reads the same files through the `.claude/skills` symlink; `python3 tools/spectrace_matrix.py --check-skills` checks the layout). Every requirement names its skills in a `* **Verified by**:` line. Before committing, run `python3 tools/spectrace_matrix.py --changes` (add `--prompt` for the review bundle; the opt-in hook `git config core.hooksPath tools/git-hooks` runs it on staged changes): every changed hunk must map to a requirement, and the listed skills must be re-run. "Complete" means `VERIFIED` in `python3 tools/spectrace_matrix.py --matrix`, never tag presence alone.
9. **Review layers ([SPEC-AUDIT-15], `docs/SPECTRACE.md`).** Besides tests and sanitizers: first-party C++ builds with `-Wall -Wextra -Wshadow -Wconversion -Wsign-conversion` (`-DABSTRACTX_WERROR=ON` to fail on them); run `static-analysis` (`tools/run_static_analysis.py`), `boundary-race-review` (`tools/boundary_review.py --check`, plus its checklist for every ISR, cross-core or cross-processor change), `ipc-transport-audit` for transports, and `spectrace_matrix.py --check-verifies` so no test claims a requirement it never exercises.
10. **Full audit ([SPEC-AUDIT-17]).** Periodically, before a release, and after any miss no check caught: run the `full-audit` skill (`python3 tools/full_audit.py`). It includes hosting on and comparison with FreeRTOS, Zephyr, ChibiOS and Linux. A stage that did not run is reported SKIPPED, never PASS.
11. **Report what you did not check.** End every agent summary with a short list of what was *not* built or tested (e.g. cross-compiled targets, RTL, hardware).
12. **Use our own profiler first (owner, 2026-12-23).** A stall, a latency or a CPU load problem is looked for and proven with AbstractX's own data before anyone writes a test program: live status ([SPEC-TRACE-08]), profiler ([SPEC-TRACE-09]), timeline ([SPEC-TRACE-10]), read in Studio or with `python3 tools/profile_report.py --elf FIRMWARE.elf`. Show the report before and after the fix. If it cannot show the problem, that is a defect of AbstractX: fix it, or record it in `TODO.md` in the same change.


---

## 11. RTL, Interface and Code Conventions
* **RTL naming**: SystemVerilog files and top modules use the `asp_` prefix (`asp_foo.sv` contains `module asp_foo`).
* **Every `.sv` change has a cocotb testbench** in `sim/cocotb/test_<module>_cocotb.py`, registered in `sim/CMakeLists.txt` (unregistered tests never run). AXI-Stream testbenches use randomised backpressure (toggling `tready`) and check `tlast` framing.
* **Interfaces**: physical SPI logic stays in its front end (`asp_spi_frontend.sv`); data plane is AXI-Stream (`tdata/tvalid/tready/tlast`); control plane is AXI4-Lite. **No Wishbone in this repository's RTL** (owner decision 2026-11-05; pio2 is AXI-only too): control TLPs become AXI4-Lite in `asp_tlp_axil_master`, behind a Forencich `axil_crossbar` ([SPEC-TLP-04], [SPEC-TLP-07]). TLP field positions come only from `rtl/asp_tlp_pkg.sv`. Every `always_ff`-driven register has exactly one driver (checked by `check-rtl-synth`).
* **Which FPGA uses what** (owner decision 2026-11-11, flight `[SPEC-FLIGHT-08]`): pio2 (`rtl/pio`) is used only on the QMTech Zynq-7020 (AXI4-Lite control plane, pio2's own DMA over HP0, [SPEC-ZYNQ-07]). The Tang Nano 9K / 20K and every other non-Zynq FPGA use the Wishbone framework in [abstractx-fpga](https://github.com/tcmichals/abstractx-fpga) (TLP router, `asp_wishbone_master`, fixed-function cores), because pio2 does not fit them; new non-Zynq FPGA work goes there. `rtl/asp_top.sv`, `rtl/spi/` and the non-Zynq board tops in `hw/` are superseded and kept until the owner approves their removal: do not delete them, and do not extend them.
* **Host tools** are Python; prefer user-space interfaces (`spidev`, `rpmsg_char`, UIO) over new kernel code.
* **Comments**: short, and point to the requirement (`// @impl [SPEC-*] <spec file>`); architecture explanations live in the Markdown specs, not in code headers.
* **Licensing**: dual GPLv3 / commercial; never copy code under a license that conflicts with that.

## 12. Git Identity and Commit Metadata
* Every commit uses `Tim Michals <tcmichals@gmail.com>` (never an `@verityinst.com` address).
* Commits never include `Co-Authored-By` trailers for AI assistants or any other AI metadata (same rule as cubie-a5e; decided 2026-10-15). Earlier commits that carry one are left as they are.
* Work happens on more than one PC: commit and push `main` when a piece of work is done.

## 13. Driver & Target Extensibility Mandate (Polymorphic OOP & Zero Heap)
To ensure code is reusable across bare-metal MCUs, FPGA offloads, and Linux hosts:
* **Sensor Driver Abstraction**:
  - All hardware IMU drivers MUST inherit from `IImuDriver` (`include/abstractx/sensor/sensor_interface.hpp`) and implement `coro::Task<bool> init_async()` and `coro::Task<imu::ImuSample> next_sample_async()`.
  - All Magnetometer drivers MUST inherit from `IMagDriver` and implement `coro::Task<mag::MagSample> read_sample_async()`.
  - All GPS/GNSS drivers MUST inherit from `IGpsDriver` and implement `coro::Task<gps::GpsFix> next_fix_async()`.
  - Application fusion loops MUST ingest sensors via abstract references (`IImuDriver&`), enabling transparent sensor failover and SITL mocking without application `#ifdef`s.
* **Target I/O Processor Abstraction**:
  - Target I/O processors MUST implement `IIoProcessor` (`include/abstractx/hal/io_processor.hpp`).
* **Python Visualizer SDK**:
  - All domain instruments and visualizer tools in Python MUST inherit from `AbstractXStudioPlugin` (`tools/visualizer/sdk/plugin.py`).
* **Automated Audit**:
  - Run `python3 tools/audit_interfaces.py` to confirm 100% compliance.

## 14. Core Framework vs. Application Library Boundary Mandate (`applib/`)
AbstractX enforces a strict separation between the Core Framework and the Application Library (`applib/`):
* **AbstractX Core (`include/abstractx/`, `src/`, `targets/`, `rtl/`)**:
  - Delivers strictly framework primitives: coroutines, dispatcher, event reactors, memory pools, TLP crossbar switch fabric, and pure abstract HAL interfaces (`ISpi`, `II2c`, `IUart`, `IImuDriver`, `IIoProcessor`).
  - **STRICTLY PROHIBITED**: Concrete peripheral chip implementations (e.g. ICM-42688-P, QMC5883L, U-Blox GPS, BMP388). No concrete off-chip sensor code may be committed to Core or `targets/`.
* **Application Library (`applib/`)**:
  - Holds **prototype** chip drivers (C++ in `applib/include/applib/drivers/`, MicroPython in `applib/python/drivers/`) for the examples, bench tests and board bring-up in this repository.
  - **The IMU driver here is an example**, like every chip driver in `applib/`. Flight code never uses them: inav has its own chip drivers. Who owns what is written once, in `[SPEC-FLIGHT-05]` (`tcmichals/flight`). Do not restate it, add flight features to an `applib/` driver, or move inav's chip drivers here.
  - Built as a separate library (`abstractx_applib`) that links against `abstractx_core`.
* **Flight stacks live in their own repositories**: INAV (`tcmichals/inav`, `flightcode/inav`) and other flight-control applications consume AbstractX as a submodule; their apps, firmware and schemas are not committed here. If a flight stack needs a target capability (a UART or I2C port, a transport), add it to AbstractX as a generic driver or app. `apps/` holds only generic examples and bring-up tools (decided 2026-10-27, after `apps/inav_e906_app` was removed).
* **Automated Boundary Gate**:
  - Run `python3 tools/audit_boundaries.py` to confirm 100% core purity.
