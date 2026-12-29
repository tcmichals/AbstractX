# AbstractX Documentation

Every document is listed here once. If two documents disagree, a `[SPEC-*]` requirement in a `SPECIFICATION.md`
wins over everything else. Old designs are deleted, not kept here: git has them (removed 2026-12-29).

![Documentation tiers: tier 1 vision and invariants govern tier 2 system contracts, which are implemented by tier 3 target BSPs, hardware and applications](assets/readme-doc-tiers.svg)

## 1. How AbstractX Works: Read in This Order

| | Document | Answers |
| :--- | :--- | :--- |
| 1 | [`../README.md`](../README.md) | What is it for, what is built and measured |
| 2 | [`../AbstractX.md`](../AbstractX.md) | The idea: I/O accelerators, 64-byte packets, coroutines |
| 3 | [`tier1_vision/SYSTEM_INVARIANTS.md`](tier1_vision/SYSTEM_INVARIANTS.md) | The rules that never change |
| 4 | [`../targets/SPECIFICATION.md`](../targets/SPECIFICATION.md) | How it runs on a chip: start-up, the loop, sleep and wake, who owns the buses, how to add a target |
| 5 | [`tier2_contracts/HAL_INTERFACES.md`](tier2_contracts/HAL_INTERFACES.md) | What a driver offers to the application |
| 6 | [`ARCHITECTURE_AND_EXTENSIBILITY.md`](ARCHITECTURE_AND_EXTENSIBILITY.md) | How to add a driver, a sensor or a plugin |

## 2. Specifications (What Must Be True)

**Core**: [`DESIGN_SPECIFICATION.md`](DESIGN_SPECIFICATION.md) has the requirements of the runtime, drivers, packets and trace.

**Targets**

| Target | Specification | Guides |
| :--- | :--- | :--- |
| All | [`targets/SPECIFICATION.md`](../targets/SPECIFICATION.md) | |
| Linux | [`targets/linux`](../targets/linux/SPECIFICATION.md) | |
| E906 (Cubie A5E) | [`targets/allwinner_e906`](../targets/allwinner_e906/SPECIFICATION.md) | [guide](../targets/allwinner_e906/GUIDE.md), [overview](tier3_targets/bsp/E906_COPROCESSOR_ARCHITECTURE.md), [GPS and compass wiring](tier3_targets/hardware/CUBIE_A5E_NEO_M8N_GPS_GUIDE.md), [schematics](tier3_targets/hardware/schematics/README.md) |
| E902 (Cubie A7Z) | [`targets/allwinner_e902`](../targets/allwinner_e902/SPECIFICATION.md) | [wiring](tier3_targets/hardware/CUBIE_A7Z_E902_WIRING.md) |
| Pico 2 / 2 W | [`targets/pico2w_rp2350`](../targets/pico2w_rp2350/SPECIFICATION.md) | [how-to](../targets/pico2w_rp2350/HOWTO.md), [hardware debugging](tier3_targets/hardware/HARDWARE_DEBUGGING_PICO2W_ESP32P4.md) |
| ESP32-P4 (stub) | [`targets/esp32p4`](../targets/esp32p4/SPECIFICATION.md) | [board and errata](tier3_targets/hardware/ESP32P4_WAVESHARE_WIFI6_AND_ERRATA_SPEC.md) |
| Zynq-7000 | [shared](../hw/zynq7000/SPECIFICATION.md), [QMTech](../hw/zynq7000/qmtech_zynq7020/SPECIFICATION.md), [ALINX](../hw/zynq7000/alinx_ac7020c/SPECIFICATION.md) | [overview](../hw/zynq7000/README.md), [device tree](../hw/zynq7000/DEVICE_TREE_CONFIGURATION.md), [QMTech board](../hw/zynq7000/qmtech_zynq7020/README.md) and [its RTL](../hw/zynq7000/qmtech_zynq7020/rtl/README.md), [ALINX board](../hw/zynq7000/alinx_ac7020c/README.md) and [its RTL](../hw/zynq7000/alinx_ac7020c/rtl/README.md) |
| Zynq IMU test | [specification](../hw/zynq7000/testApps/imu_backend_validation_poc/SPECIFICATION.md) | [readme](../hw/zynq7000/testApps/imu_backend_validation_poc/README.md) |
| Tang Nano 20K | [`hw/tang_nano20k`](../hw/tang_nano20k/SPECIFICATION.md) | [Tang 9K pins](tier3_targets/hardware/TANG9K_PINOUT.md), [Primer 20K pins](tier3_targets/hardware/PRIMER20K_PINOUT.md); new work is in [abstractx-fpga](https://github.com/tcmichals/abstractx-fpga) |
| CYC1000 | `[SPEC-TARGET-01]` in the core specification | [pins](tier3_targets/hardware/CYC1000_PINOUT.md), [with the Cubie A5E](tier3_targets/hardware/CUBIE_A5E_CYC1000_INTEGRATION.md) |

**Packets and links**: [64-byte packets](tier2_contracts/TLP_BUS_SPECIFICATION.md), [packets over RPMsg](tier2_contracts/TLP_OVER_RPMSG_ROUTING.md),
[open and close](tier2_contracts/LIFECYCLE_OPEN_CLOSE_CONTRACT.md), [FPGA fabric](../rtl/README.md).

**Applications** ([overview](../apps/README.md))

| Application | Specification | Guides |
| :--- | :--- | :--- |
| `gps_imu_app` | [specification](../apps/gps_imu_app/SPECIFICATION.md) | [readme](../apps/gps_imu_app/README.md); [E906](../apps/gps_imu_app/platforms/allwinner_e906/HOWTO.md), [Linux](../apps/gps_imu_app/platforms/linux/HOWTO.md), [Pico 2 W](../apps/gps_imu_app/platforms/pico2w/HOWTO.md), [ESP32-P4](../apps/gps_imu_app/platforms/esp32p4/HOWTO.md) |
| `e906_repl_app` | [specification](../apps/e906_repl_app/SPECIFICATION.md) | [readme](../apps/e906_repl_app/README.md), [guide](../apps/e906_repl_app/GUIDE.md), [tests](../apps/e906_repl_app/README_TESTS.md), [results](../apps/e906_repl_app/TEST_RESULTS.md), [log](../apps/e906_repl_app/engineering_log.md) |
| `serial_loopback_app` | [specification](../apps/serial_loopback_app/SPECIFICATION.md) | [E906](../apps/serial_loopback_app/platforms/allwinner_e906/HOWTO.md), [Linux](../apps/serial_loopback_app/platforms/linux/HOWTO.md), [Pico 2 W](../apps/serial_loopback_app/platforms/pico2w/HOWTO.md), [ESP32-P4](../apps/serial_loopback_app/platforms/esp32p4/HOWTO.md) |
| `e906_bench` | [specification](../apps/e906_bench/SPECIFICATION.md) | |
| `e906_freertos_app` | [specification](../apps/e906_freertos_app/SPECIFICATION.md) | |
| `e902_bringup_app` | [specification](../apps/e902_bringup_app/SPECIFICATION.md) | |
| `imu_latency_app` | [specification](../apps/imu_latency_app/SPECIFICATION.md) | |
| `fpga_link_app` | [specification](../apps/fpga_link_app/SPECIFICATION.md) | |

**Trace and Studio**: [Studio](../tools/visualizer/SPECIFICATION.md), [user plugins](../tools/visualizer/USER_PLUGIN_SPECIFICATION.md),
[schema](tier2_contracts/OBSERVABILITY_SCHEMA.md), [tool guide](tier2_contracts/observability/README.md),
[trace format](tier2_contracts/observability/BARECTF_AND_LIVE_VISUALIZER_ARCHITECTURE.md),
[ping-pong trace how-to](tier2_contracts/observability/HOW_TO_CTF_PING_PONG_TRACING.md).

## 3. How the Project Is Checked

* Rules for people and AI tools: [`AGENTS.md`](../AGENTS.md), used by [`CLAUDE.md`](../CLAUDE.md) and [`GEMINI.md`](../GEMINI.md).
* Requirements and checks: [guide](SPECTRACE_GUIDE.md), [requirements of the tools](SPECTRACE.md), [matrix](verification/TRACEABILITY_MATRIX.md) (generated),
  [template for a new specification](SPEC_TEMPLATE.md), [tools](TOOLING.md).
* Build and test: [build](verification/BUILD.md), [end to end](verification/E2E_VERIFICATION.md), [cocotb](../sim/cocotb/README.md),
  [AXI-Stream tests](verification/AXIS_TESTING_FRAMEWORK.md), [adversarial review](verification/SASHIKO_ADVERSARIAL_REVIEW_AND_CPPUTEST_GUIDE.md),
  [evidence](verification/evidence/validation/README.md).
* What went wrong and what is open: [engineering log](../engineering_log.md), [to do](../TODO.md).
* [Third-party code](THIRD_PARTY.md).

## 4. Articles

Explanations, not requirements: [list of all articles](articles/README.md).

* On the T527: [first sensor](articles/INTRO_ABSTRACTX_HETEROGENEOUS_DEVELOPMENT.md), [Linux, FreeRTOS, AbstractX compared](articles/linux-vs-freertos-vs-abstractx/README.md),
  [MicroPython](articles/micropython-on-e906/README.md), [where the IMU should be](articles/sensor-placement-t527/README.md)
* On the A733: [a faster IMU path](articles/A7Z_IMU_LATENCY.md)
* On the Pico 2 W: [two sensors, two buses](articles/gps-compass-straight-line-async/README.md)
* FPGA: [lessons from PCIe](articles/PCIE_AXI_STREAMING_ARCHITECTURAL_LESSONS.md), [small to large](articles/SCALABLE_X_FABRIC_4K_TO_BIG.md)
* Method: [AI and requirements](articles/AGENTIC_AI_AND_RAG_COMPARISON.md), [observability with GitHub](articles/GITHUB_NATIVE_EMBEDDED_OBSERVABILITY.md),
  [strengths, weaknesses, other RTOSes](PROS_CONS.md), [coroutines and RTOS tasks](tier2_contracts/observability/RTOS_VS_CPP20_COROUTINES_OBSERVABILITY.md)

## 5. Design Notes and Reviews

True on their date, not updated since: [bus transactions](design/bus-transaction-model.md), [MicroPython trace](design/micropython-trace-and-debug.md),
[file audit](design/repo-file-audit.md), [queue names](QUEUE_CONCURRENCY_NAMING_HANDOFF.md).
Results: [validation of 2026-08-19](verification/evidence/validation/2026-08-19-validation-summary.md), [running profile](verification/RUNNING_PROFILE.md) (written by a tool).
Reviews: [2026-10-22](reviews/2026-10-22-system-review.md) and [its to-do](reviews/2026-10-22-handoff-todo.md), [2026-11-04](reviews/2026-11-04-core-review.md),
[2026-11-06](reviews/2026-11-06-full-audit.md), [platforms](reviews/2026-11-06-platforms.md), [2026-11-11](reviews/2026-11-11-full-audit.md).
