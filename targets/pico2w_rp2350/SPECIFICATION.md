# Raspberry Pi Pico 2 W (RP2350) Target Specification

This document is the **authoritative hardware and BSP specification** for the **Raspberry Pi Pico 2 W (RP2350 SoC)** target (`targets/pico2w_rp2350/`). It provides the exact pin mappings, Pico SDK APIs, DMA channel recipes, and interrupt wiring required for AI agents and developers to implement the target HAL.

---

## 1. Target Overview & Silicon Architecture

* **SoC**: Raspberry Pi RP2350 (Dual ARM Cortex-M33 @ 150 MHz with DSP & FPU)
* **Wireless**: Infineon CYW43439 (Wi-Fi 4 802.11n + Bluetooth 5.2) connected via internal SPI/PIO, on the Pico 2 W only.
  The same target builds for the Pico 2 (no radio) and for a Pico 2 W with Wi-Fi off (`[SPEC-PICO-CFG-01]`).
* **SRAM**: 520 KB on-chip SRAM in 10 banked stripes (ideal for lock-free multi-core SPSC rings)
* **Flash**: 4 MB QSPI Flash

```mermaid
graph LR
    subgraph Core1["Core 1: all of AbstractX"]
        C1_App["app main(), coroutines, dispatcher (abstractx::step)"]
        C1_IO["PicoIoProcessor + HAL drivers<br/>SPI1 DMA, I2C0, UART0, GPIO DRDY (IRQs on Core 1)"]
        C1_App --> C1_IO
    end
    subgraph Core0["Core 0: Wi-Fi only"]
        C0_Net["CYW43 poll, WifiJoinMachine, lwIP, UDP :9870"]
    end
    C1_App -->|"g_trace_ring (FrameRing 8 x 1 KB)"| C0_Net
    C1_App -->|"g_telemetry_ring_out (FrameRing 32 x 128 B)"| C0_Net
```

The core split is `[SPEC-PICO-CORE-01]` (section 4) and `[SPEC-ARCH-05]`
(`docs/DESIGN_SPECIFICATION.md`). Until 2026-11-03 this section described Core 0 as the I/O
processor with request/completion rings and an SIO FIFO doorbell to Core 1; that design was never
running (Core 1 was not launched) and is superseded.

### 1.1 The `ioProcessor` on Core 1

1. **ISRs never resume coroutines**: SPI DMA, UART, GPIO DRDY and I2C interrupts (all on Core 1)
   push completions into queues; only `abstractx::step()` resumes handles.
2. **Same core, no doorbell**: the I/O processor and the dispatcher share Core 1, so completions do
   not cross cores and `notify_host()` does nothing; the interrupt wakes `__wfe()`.
3. **Autonomous Sensor HW Fusion**: in Auto-DMA mode the GP20 DRDY interrupt starts the SPI1 DMA
   burst; the DMA ISR pushes the 64-byte `DMA_Stream` TLP. (Not delivering samples on 2026-11-03:
   all IMU samples took the polled path; see TODO.md.)
4. **Bus Lockout Invariant**: while Auto-DMA is active, manual SPI1 requests are rejected with
   `ASP_STATUS_BUS_LOCKED` (0x05).

---

## 2. Hardware Pinout & Peripheral Assignments

The Pico 2 W HAL assigns hardware peripherals to the following GPIO pins:

| Peripheral | Signal | Pico 2 W Pin (GPIO) | Architectural Function |
| :--- | :--- | :--- | :--- |
| **SPI1 (IMU Bus)** | `SPI1_SCK` | **GP10** (Pin 14) | SPI Serial Clock to ICM-42688-P (10–20 MHz) |
| | `SPI1_TX` (MOSI) | **GP11** (Pin 15) | Master Out Slave In |
| | `SPI1_RX` (MISO) | **GP12** (Pin 16) | Master In Slave Out |
| | `SPI1_CS_N` | **GP13** (Pin 17) | Active-Low Hardware Chip Select |
| **IMU Interrupt** | `IMU_DRDY` | **GP20** (Pin 26) | Data-Ready Rising Edge Interrupt from IMU |
| **I2C0 (Sensor Bus)**| `I2C0_SDA` | **GP4** (Pin 6) | I2C Serial Data (Barometer / Magnetometer) |
| | `I2C0_SCL` | **GP5** (Pin 7) | I2C Serial Clock (400 kHz Fast Mode) |
| **UART0 (GPS Bus)**| `UART0_TX` | **GP0** (Pin 1) | Transmits configuration commands to GPS |
| | `UART0_RX` | **GP1** (Pin 2) | Receives UBX binary frames (115200–921600 baud) |
| **UART1 (Console)**| `UART1_TX` | **GP8** (Pin 11) | `printf` / stdio text console, 115200 8N1 ([SPEC-PICO-HAL-03]) |
| | `UART1_RX` | **GP9** (Pin 12) | Console input |
| **CYW43 Wi-Fi** | Internal | **Internal WL_REG_ON** | Managed exclusively by `pico_cyw43_arch` on Core 0 |

---

## 3. Pico SDK API Recipe for HAL Implementations

When implementing HAL drivers under `targets/pico2w_rp2350/src/`, AI agents must use standard **Pico C/C++ SDK** APIs:

### 3.1 SPI Master & Full-Duplex DMA Burst (`hal_spi.cpp`)
* **Headers**: `#include "hardware/spi.h"` and `#include "hardware/dma.h"`
* **Initialization**:
  ```c
  spi_init(spi1, config.frequency_hz);
  spi_set_format(spi1, 8, SPI_CPOL_1, SPI_CPHA_1, SPI_MSB_FIRST); // Mode 3 for ICM-42688-P
  gpio_set_function(10, GPIO_FUNC_SPI); // SCK
  gpio_set_function(11, GPIO_FUNC_SPI); // MOSI
  gpio_set_function(12, GPIO_FUNC_SPI); // MISO
  gpio_init(13);                        // CS
  gpio_set_dir(13, GPIO_OUT);
  gpio_put(13, 1);
  ```
* **Full-Duplex DMA Channel Setup (INAV/Linux Style)**:
  ```c
  int rx_chan = dma_claim_unused_channel(true);
  int tx_chan = dma_claim_unused_channel(true);

  // Configure RX DMA
  dma_channel_config c_rx = dma_channel_get_default_config(rx_chan);
  channel_config_set_transfer_data_size(&c_rx, DMA_SIZE_8);
  channel_config_set_dreq(&c_rx, spi_get_dreq(spi1, false)); // false = RX
  channel_config_set_read_increment(&c_rx, false);
  channel_config_set_write_increment(&c_rx, true);
  dma_channel_configure(rx_chan, &c_rx, rx_buffer, &spi_get_hw(spi1)->dr, len, false);

  // Configure TX DMA
  dma_channel_config c_tx = dma_channel_get_default_config(tx_chan);
  channel_config_set_transfer_data_size(&c_tx, DMA_SIZE_8);
  channel_config_set_dreq(&c_tx, spi_get_dreq(spi1, true)); // true = TX
  channel_config_set_read_increment(&c_tx, true);
  channel_config_set_write_increment(&c_tx, false);
  dma_channel_configure(tx_chan, &c_tx, &spi_get_hw(spi1)->dr, tx_buffer, len, false);

  // Trigger simultaneous transfer
  dma_start_channel_mask((1u << rx_chan) | (1u << tx_chan));
  ```

### 3.2 I2C Repeated-Start Master (`hal_i2c.cpp`)
* **Header**: `#include "hardware/i2c.h"`
* **Initialization**:
  ```c
  i2c_init(i2c0, 400 * 1000); // 400 kHz Fast Mode
  gpio_set_function(4, GPIO_FUNC_I2C);
  gpio_set_function(5, GPIO_FUNC_I2C);
  gpio_pull_up(4);
  gpio_pull_up(5);
  ```
* **Repeated-Start Transfer (`write_read_sync`)**:
  ```c
  // Write register offset without issuing STOP, then read data
  i2c_write_blocking(i2c0, slave_addr, tx_data, tx_len, true);  // true = Repeated Start (no STOP)
  i2c_read_blocking(i2c0, slave_addr, rx_data, rx_len, false);  // false = Emit STOP
  ```

### 3.3 GPIO & Pin Interrupt Controller (`hal_gpio.cpp`)
* **Headers**: `#include "hardware/gpio.h"`, `#include "hardware/irq.h"`, `#include "hardware/structs/sio.h"`
* **Pin Configuration (Output / Input)**:
  ```c
  gpio_init(pin);
  if (mode == PinMode::Output) {
      gpio_set_dir(pin, GPIO_OUT);
  } else {
      gpio_set_dir(pin, GPIO_IN);
      if (pull == PinPull::PullUp) gpio_pull_up(pin);
      else if (pull == PinPull::PullDown) gpio_pull_down(pin);
  }
  ```
* **Single-Cycle Atomic Output Operations (Set, Xor, Clear) via SIO Hardware**:
  RP2350 provides dedicated single-cycle hardware atomic registers in the Single-cycle IO (SIO) block:
  ```c
  // Atomic SET (drive HIGH)
  sio_hw->gpio_set = (1u << pin);

  // Atomic CLEAR (drive LOW)
  sio_hw->gpio_clr = (1u << pin);

  // Atomic XOR (toggle state)
  sio_hw->gpio_togl = (1u << pin);
  ```
* **Attaching Edge ISRs (Positive / Rising, Negative / Falling, Both)**:
  ```c
  uint32_t event_mask = 0;
  if (trigger == EdgeTrigger::Rising)  event_mask = GPIO_IRQ_EDGE_RISE;
  if (trigger == EdgeTrigger::Falling) event_mask = GPIO_IRQ_EDGE_FALL;
  if (trigger == EdgeTrigger::Both)    event_mask = GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL;

  gpio_set_irq_enabled_with_callback(pin, event_mask, true, &target_gpio_irq_handler);
  ```
* **Ingress TLP Event Generation in Top-Half ISR**:
  When an edge occurs, the top-half ISR:
  1. Captures monotonic nanoseconds: `uint64_t ts_ns = time_us_64() * 1000ULL;`
  2. Constructs a 64-byte `ASP_CHANNEL_GPIO_BRIDGE` event TLP (`Tlp64::make_gpio_event(pin, level, edge, ts_ns)`).
  3. Pushes into `ingress_rx_ring`.
  4. Zero polling / zero coroutine calls in top-half ISR!

### 3.4 UART Streaming (`hal_uart.cpp`)
* **Header**: `#include "hardware/uart.h"`
* **Initialization**:
  ```c
  uart_init(uart0, baud_rate);
  gpio_set_function(0, GPIO_FUNC_UART); // TX
  gpio_set_function(1, GPIO_FUNC_UART); // RX
  uart_set_hw_flow(uart0, false, false);
  uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
  ```
* **Receive interrupt, ring, end of frame and errors**: `[SPEC-PICO-HAL-05]`. The SDK's
  `uart_set_irqs_enabled()` is not used: each call rewrites the whole `UARTIMSC` and the receive
  FIFO trigger level.

### 3.5 Monotonic Hardware Timer (`hal_timer.cpp`)
* **Header**: `#include "hardware/timer.h"`
* **Timestamping**:
  ```c
  uint64_t get_time_ns() {
      return time_us_64() * 1000ULL; // Microseconds to Nanoseconds
  }
  ```

### 3.6 Inter-Core Multicore Launch & Wake
* **Headers**: `#include "pico/multicore.h"` and `#include "hardware/sync.h"`
* **Launching Core 1**:
  ```c
  multicore_launch_core1(core1_coroutine_entry);
  ```
* **Signaling the other core**: `__sev()` ends its `wfe` (`[SPEC-PICO-CORE-01]`). The SIO FIFO is not used
  as a doorbell: drivers, their interrupts and the dispatcher run on the same core.

### [SPEC-PICO-TRACE-01] Zero-Copy Trace & Telemetry over UDP
The Pico side of `[SPEC-TRACE-07]` (`docs/DESIGN_SPECIFICATION.md`): no memcpy happens
between the trace engine and lwIP. **The firmware uses the frame ring of `[SPEC-PICO-CORE-01]`**: the
tracer fills a static ring slot on Core 1 and Core 0 sends that slot as a `PBUF_REF` pbuf. The
acquire / commit rules below are for `PicoUdpTraceTransport` (`PBUF_POOL`), the single-core
alternative where the trace packet buffer is itself the pbuf.
* **Goal**: zero memory copies between the trace engine and the lwIP UDP network stack on Pico 2 W.
* **acquire**: `pbuf_alloc(PBUF_TRANSPORT, max_bytes, PBUF_POOL)` from the static
  `memp` pool. `PBUF_POOL_BUFSIZE` (lwIP default ≈ `TCP_MSS` + headers ≈ 1.5 KB
  with `TCP_MSS = 1460` in `include/lwipopts.h`) MUST hold one full packet plus
  UDP/IP/link headers, so the payload is a single contiguous pbuf (`p->next == NULL`;
  otherwise treat as acquire failure). Returns `p->payload` as the span.
* **commit**: `pbuf_realloc(p, used)`, `udp_sendto(pcb, p, &dest, 9870)`, `pbuf_free(p)`.
  lwIP holds its own reference until the frame leaves the CYW43 driver.
* **Not allowed**: `PBUF_RAM` (lwIP heap, `MEM_SIZE`), and `PBUF_REF` over a buffer that is reused
  before `udp_sendto()` has returned. `PBUF_REF` over a frame-ring slot is allowed and is what
  `drain_ring()` in `hal_platform.cpp` does: the slot is released only after `udp_sendto()` returns,
  and lwIP copies `PBUF_REF` data it has to queue. `platform_send_telemetry()` pushes into a frame
  ring; it no longer uses `PBUF_RAM`.
* **Pool sizing**: `PBUF_POOL_SIZE` (24 today) is shared with RX; reserve at
  least 2 for trace so a full pool drops trace, not network RX. Trace never
  blocks: on acquire failure events are counted as discarded.
* **Context**: lwIP calls (`pbuf_alloc`, `udp_sendto`) run only on Core 0, which owns lwIP and
  `cyw43_arch_poll()` (`pico_cyw43_arch_lwip_poll` is not thread-safe). Since 2026-11-03 trace
  frames are produced on Core 1 into a frame ring and sent by Core 0 (`[SPEC-PICO-CORE-01]`);
  `PicoUdpTraceTransport` is kept for a single-core build and its host test.
* **Static Pool Elision**: `platform_trace_transport()` provides a zero-copy
  transport (the frame ring), so `ABSTRACTX_STATIC_TRACE_PACKETS = 0` elides the fallback
  static trace pool on Pico 2 W (`[SPEC-TRACE-07]`).
* **Refines**: `[SPEC-TRACE-07]`
* **Method**: `Test`
* **Verified by**: `host-tests` (`sim/test_pico_zero_copy_trace.cpp`: pointer identity and single-pbuf invariants), `memory-footprint` (0 `_Unwind_*` symbols in Pico ELF)
* **Implementation Target**: `targets/pico2w_rp2350/include/hal/pico_trace_transport.hpp`, `targets/pico2w_rp2350/src/hal_platform.cpp`, `cmake/toolchains/arm-none-eabi.cmake`

### [SPEC-PICO-HAL-01] SPI / I2C / Timer Completion, SPI Mode and Interrupt-Driven I2C
The Pico side of `[SPEC-HAL-01]` (`docs/DESIGN_SPECIFICATION.md`).
* **Goal**: every async request on Pico 2 W completes exactly once, with its own result, and the
  bus is configured the way the caller asked.
* **Requirement (one start per completion)**: the SPI DMA completion and the I2C interrupt
  complete the finished request with `push_completion_from_isr(active_req_, result)` and then call
  `set_hardware_idle_from_isr()` **only**. That call already pops and starts the next queued
  request; popping and starting another one afterwards overwrites `active_req_` and loses a
  completion.
* **Requirement (timer, 2026-11-04)**: `PicoTimer` is `Polled` (`[SPEC-HAL-05]`): `arm_alarm`
  replaces its one SDK alarm (`add_alarm_at`, fire-if-past) with one at the earliest sleep deadline,
  and the alarm callback only calls `__sev()` so a `wfe` idle wakes; the sleeps expire in `step()`.
  If no SDK alarm is available, `arm_alarm` returns `Unsupported` and the sleep completes with
  `TimerStatus::Error`. `PicoIoBackend` submits both SPI and I2C transfers
  asynchronously through `PicoSpi::submit_request` and ` get_pico_i2c().submit_request`, and
  `PicoUart::write_byte` guards its FIFO-or-queue decision with `InterruptGuard` so `UART0_IRQ`
  cannot reorder bytes.
* **Requirement (SPI mode)**: `PicoSpi::init` programs CPOL/CPHA from `SpiConfig::mode`
  (Mode0 = CPOL0/CPHA0 ... Mode3 = CPOL1/CPHA1) with `spi_set_format`. The RP2350 PL022 only
  shifts MSB first (Pico SDK `spi_set_format` asserts `SPI_MSB_FIRST`), so `lsb_first = true` is
  refused: `init` returns `false` without touching the bus.
* **Requirement (I2C interrupt state machine)**: `PicoI2c` runs an async request entirely from the
  `I2C0_IRQ` handler, which `init` installs once. Start: disable, program `IC_TAR`, enable, unmask
  `TX_EMPTY`, `RX_FULL`, `STOP_DET`, `TX_ABRT` (`IC_TX_TL = IC_RX_TL = 0` from `i2c_init`). The
  handler queues one `IC_DATA_CMD` word per byte: the `tx_data` bytes, then one read command per
  `rx_data` byte (`RESTART` on the first read after a write, `STOP` on the last word), never more
  read commands in flight than the 16-entry RX FIFO holds; it drains `IC_DATA_CMD` into `rx_data`
  on `RX_FULL` and masks `TX_EMPTY` once every word is queued. The request completes on
  `STOP_DET` (status `Ok`) or `TX_ABRT` (`ABRT_7B_ADDR_NOACK` -> `NackAddress`,
  `ABRT_TXDATA_NOACK` -> `NackData`, anything else -> `BusError`, `transferred_bytes = 0`); the
  handler then masks all I2C interrupts, clears `TX_ABRT` / `STOP_DET` and completes as above.
  Register usage follows the Pico SDK `i2c_write_blocking_internal` /
  `i2c_read_blocking_internal` (`src/rp2_common/hardware_i2c/i2c.c`).
* **Requirement (I2C deadline, 2026-11-06, full-audit buses finding 4)**: an async request has a
  deadline ([SPEC-HAL-09]): `I2cRequest::timeout_us` (0 = `kI2cDefaultTimeoutUs`) from its start. The
  start sets one SDK alarm at the deadline whose callback only calls `__sev()` (a `wfe` idle wakes, as
  for the timer); `platform_poll_network()` (every `step()`) calls `poll_pico_i2c_timeouts()`, which,
  under `InterruptGuard`, aborts a late transfer (`IC_ENABLE.ABORT`: the controller flushes and sends
  STOP), masks the I2C interrupts and completes it with `Timeout`, `transferred_bytes = 0`. The guard
  makes the timeout and the completion interrupt mutually exclusive: the request completes once. The
  next start disables and re-enables the controller, which clears the abort. No SDK alarm free: the
  request still runs and completes from the interrupt, with no deadline.
* **Requirement (UART send queue, 2026-11-06, full-audit buses finding 5)**: `PicoUart` never reports
  a byte it did not take. A byte that fits neither the hardware FIFO nor the 512-byte send queue is
  dropped and counted (`tx_dropped()`); `write()` returns the bytes it took and stops at the first
  that did not fit; the async write (`UartTxRequest`) completes with those bytes and `QueueFull` when
  not all fit, `Ok` otherwise. It completes when the bytes are queued, not when they leave the pin.
* **Requirement (SPI start that cannot run, 2026-11-06, full-audit buses finding 10)**: when the SPI
  transfer cannot start (no DMA channel claimed, or no hardware in a non-device build), the request
  completes at once with `DmaError`, `transferred_bytes = 0`, and the driver goes idle, so later requests
  run. Before, the start returned with the driver marked busy and nothing ever completed it.
* **Not yet covered**: not run on hardware.
* **Refines**: `[SPEC-HAL-01]`, `[SPEC-HAL-02]`
* **Method**: `Inspection` (SPI, I2C, timer: cross-build only, no board run yet), `Test` (UART send queue)
* **Verified by**: `memory-footprint` (Pico cross-build `cmake --build build_pico2w`), `host-tests`
  (`sim/test_pico_uart_rx.cpp`: UART send queue), `board-bringup` (not run)
* **Implementation Target**: `targets/pico2w_rp2350/src/hal_spi.cpp`, `targets/pico2w_rp2350/src/hal_i2c.cpp`, `targets/pico2w_rp2350/include/abstractx_pico.hpp`

---

## 4. Execution Workflow & Step-by-Step Contract

### [SPEC-PICO-HAL-02] GPIO-Edge Auto Channel: One GPIO Callback, Wired Chip Select Only
* **Why**: the pico-sdk keeps one GPIO interrupt callback per core, and the last
  `gpio_set_irq_enabled_with_callback` wins. Until 2026-10-30 the I/O back end registered its own
  callback for DRDY, so either DRDY or every `PicoGpio` pin interrupt was silently lost. The back
  end also used GP13 for every channel whatever its `cs_pin` said.
* **Requirement**: a `GpioEdge` channel arms its pin through `hal::get_gpio().configure_interrupt()`
  (`PicoGpio`'s per-pin table, the only SDK callback). The handler runs on the core that armed the pin
  (Core 1 with Wi-Fi on, `[SPEC-PICO-CORE-01]`; Core 0 with Wi-Fi off, `[SPEC-PICO-CFG-01]`), stamps the edge with `now_ns()` and calls `IoEngine::on_trigger`; it never resumes a coroutine.
* **Requirement**: `PicoSpi` drives one chip select (GP13, `cs_pin` 0). A SPI channel with another
  `cs_pin` is refused by `init_channel` instead of reading the wrong device.
* **Requirement** (2026-11-03): there is exactly one `PicoSpi` for SPI1 (`hal::get_pico_spi()`,
  the instance behind `get_spi_driver()`). The I/O back end submits auto-channel transfers to that
  instance; it never owns a second one. `PicoSpi::init()` on a second instance returns `false`
  and leaves the first one in charge. **Why**: the DMA interrupt delivers completions to one
  registered instance. The back end had its own `PicoSpi`; the IMU driver's later `init()` took
  the registration, so every auto-DMA transfer completed on the wrong instance, its job never
  finished and `g_sensor_ring` stayed empty (found on the board 2026-11-03).
* **Requirement** (2026-12-22): with Wi-Fi on, the I/O back end refuses GPIO commands for pins 23, 24, 25
  and 29 (the CYW43's power, data, chip select and clock, used by Core 0). The LED register drives
  `PICO_DEFAULT_LED_PIN` and does nothing on a board without one. **Why**: it wrote GPIO 25, which on the
  Pico 2 W is the CYW43's chip select, not the LED.
* **Verified by**: `host-tests` (build only on the host), `board-bringup` (DRDY edges counted on
  GP20; auto-DMA TLPs reach `g_sensor_ring`; IMU rate equals the configured ODR)
* **Implementation Target**: `targets/pico2w_rp2350/src/io_processor.cpp`, `targets/pico2w_rp2350/src/hal_spi.cpp`, `targets/pico2w_rp2350/src/hal_platform.cpp`

### [SPEC-PICO-HAL-03] Text Console on UART1, GPS Owns UART0
* **Why**: the pico-sdk default stdio UART is UART0 on GP0/GP1, which is also the GPS bus
  (`PicoUart`). Until 2026-11-03 every `printf` was transmitted into the GPS receiver's RX pin,
  and a console probe could not be wired without disconnecting the GPS.
* **Requirement**: stdio uses UART1, TX on GP8 (pin 11), RX on GP9 (pin 12), 115200 8N1
  (`PICO_DEFAULT_UART=1`, `PICO_DEFAULT_UART_TX_PIN=8`, `PICO_DEFAULT_UART_RX_PIN=9` on
  `abstractx_target_pico2w`). UART0 (GP0/GP1) carries only GPS traffic.
* **Verified by**: `board-bringup` (over SWD: UART1 enabled at 115200 and GP8/GP9 muxed to UART;
  UART0 transmits no console text)
* **Implementation Target**: `targets/pico2w_rp2350/CMakeLists.txt`

### [SPEC-PICO-HAL-04] Port Table and Port List (`[SPEC-HAL-15]`, EL-1027-33)
* **Requirement**: the controller instances and pins the drivers use live in one header,
  `targets/pico2w_rp2350/include/hal/ports.hpp` (instance number, pins, IRQ, name); `hal_uart.cpp`,
  `hal_i2c.cpp` and `hal_spi.cpp` take them from there, never as literals.
* **Port list** (`get_*_port`):

  | Call | Port | Pins |
  | :--- | :--- | :--- |
  | `get_uart_port(0)`, `get_uart_driver()` | UART0 (GPS, [SPEC-PICO-HAL-03]) | GP0 TX / GP1 RX |
  | `get_i2c_port(0)`, `get_i2c_driver()` | I2C0 | GP4 SDA / GP5 SCL |
  | `get_spi_port(0)`, `get_spi_port(1)`, `get_spi_driver()` | SPI1 | GP10 SCK / GP11 MOSI / GP12 MISO, CS GP13 ([SPEC-PICO-HAL-02]) |

  Any other number returns `nullptr`. UART1 (GP8/GP9) is the stdio console ([SPEC-PICO-HAL-03]), not a port.
* **Verified by**: `memory-footprint` (the Pico build links), `hw-sw-register-parity`
* **Implementation Target**: `targets/pico2w_rp2350/include/hal/ports.hpp`, `targets/pico2w_rp2350/src/hal_platform.cpp`

### [SPEC-PICO-HAL-05] UART0 Receive Ring, Filled by the Receive Interrupt
The Pico side of `[SPEC-HAL-10]`.
* **Why (2026-12-22)**: `PicoUart` had no `rx_ring()`, so `read_async()` answered `NotSupported`, and
  `UbloxGps` (`[SPEC-GPS-02]`), which reads through the ring, got no bytes on this target.
* **Requirement (ring)**: `rx_ring()` returns the driver's `UartRxRing<64, 8>` (512 bytes, the size of the
  polled queue it replaces). `UART0_IRQ` copies the FIFO into it and calls `produced_from_isr()`. No DMA:
  one interrupt per 7 bytes at 115200 baud is about 1650 per second.
* **Requirement (interrupts)**: unmasked are the receive level (`RXIM`, trigger 1/4 = 8 of 32 bytes), the
  receive time-out (`RTIM`: FIFO not empty and nothing received for 32 bit periods, 0.28 ms at 115200,
  3.3 ms at 9600) and the overrun (`OEIM`). The transmit path changes only `TXIM`.
* **Requirement (end of frame)**: only the time-out ends a frame. The time-out needs a byte in the FIFO, so
  the level interrupt takes 7 bytes (trigger - 1) and always leaves at least one; if it emptied the
  FIFO, a frame whose last byte it took would never get its end of frame and a reader waiting for more
  bytes would hang. If the FIFO is still at the trigger, the interrupt is still pending and runs again.
  The time-out clears `RTIC` first, then takes at most 32 bytes and passes `end_of_frame`; bytes that
  arrive meanwhile raise their own interrupt. No interrupt loops without a bound.
* **Requirement (line errors)**: framing, parity and break come from the status bits read with each byte
  (`UARTDR`); a break counts as a break only, not also as framing or parity. The byte stays in the ring, as
  on the E906. An overrun is counted from `UARTRIS.OERIS` (then cleared), once per event, not from
  `UARTDR.OE`, which the hardware reports only with a later byte. The hardware does not say how many bytes
  an overrun lost. Errors are flagged before the bytes, so the view that has the bytes has the flag.
* **Requirement (one consumer)**: until a coroutine reads the ring, `read_byte()` / `read()` take bytes
  from it (under `InterruptGuard`, at most 64 bytes per lock). After the first accepted `read_async()`
  (`claimed()`) they return nothing. A full ring overwrites the oldest bytes and counts them
  (`rx_stats().dropped_bytes`, `rx_dropped()`); the polled queue used to drop the newest.
* **Requirement (core)**: `init()` enables `UART0_IRQ` on the core that calls it. The reader, the polled
  calls and `init()` run on that same core: Core 1 with Wi-Fi on (`[SPEC-PICO-CORE-01]`), Core 0 with
  Wi-Fi off.
* **Requirement (init again)**: `init()` disables `UART0_IRQ` while it resets the UART. It discards unread
  bytes if no coroutine reads the ring; it never resets the ring, so a read that is waiting survives a
  baud change.
* **Requirement (read deadline)**: the ring's deadline hook stores the deadline and sets one SDK alarm that
  only wakes a `wfe` idle (it runs on the alarm pool's core, Core 0). `platform_poll_network()` (every
  `step()`) calls `poll_deadline()`, which pends `UART0_IRQ` once the time has passed, and the handler calls
  `deadline_from_isr()`: interrupt context, as `post_from_isr()` requires (`[SPEC-ARCH-16]`), and never at
  the same time as the receive path. With no SDK alarm free, the deadline ends the read at the first
  `step()` after it.
* **Requirement (baud change, 2026-12-22)**: `set_baud_rate()` changes the rate of a UART that `init()` has
  started and nothing else: interrupts, FIFO levels, the ring and a waiting read stay. Before `init()`
  and for 0 it returns false. Bytes still being sent are damaged: wait for the line first. Until this
  date it was the base class default, which returned true and changed nothing.
* **Not yet covered**: not run on hardware; no receive DMA.
* **Refines**: `[SPEC-HAL-10]`
* **Method**: `Test`
* **Verified by**: `host-tests` (`sim/test_pico_uart_rx.cpp`: the real `hal_uart.cpp` against a PL011 and SDK
  model, `sim/pico_shim/`), `boundary-race-review`, `memory-footprint` (Pico cross-build),
  `board-bringup` (not run)
* **Implementation Target**: `targets/pico2w_rp2350/include/abstractx_pico.hpp`,
  `targets/pico2w_rp2350/src/hal_uart.cpp`, `targets/pico2w_rp2350/src/hal_platform.cpp`

### [SPEC-PICO-NET-01] Non-Blocking Wi-Fi Join with Retry; LED Shows Link State
* **Why**: until 2026-11-03 `platform_init()` made one blocking 15 s
  `cyw43_arch_wifi_connect_timeout_ms()` call and never tried again. On the bench
  (NETGEAR69, WPA2, correct password) it joined on 1 of 3 boots (`CYW43_LINK_BADAUTH`
  once, `link fail` once), so one failed join left the board offline until reset and
  boot stalled for 15 s. The on-board LED (CYW43 `WL_GPIO0`, not RP2350 GPIO 25)
  was never driven, so link state was invisible without a console.
* **Requirement**: the Core 0 Wi-Fi loop starts the join with `cyw43_arch_wifi_connect_async()`
  and returns. The Core 0 Wi-Fi loop (`[SPEC-PICO-CORE-01]`) feeds
  `cyw43_tcpip_link_status()` to `WifiJoinMachine` (`include/hal/wifi_join.hpp`, no
  pico-sdk dependency) at most every 100 ms and applies its actions:
  * a negative status (`FAIL`, `NONET`, `BADAUTH`), or no `UP` within 20 s of starting an
    attempt, leaves the network (`cyw43_wifi_leave`) and starts a new attempt after 2 s;
  * a link that drops from `UP` (status `DOWN` or negative) is treated the same way;
  * attempts never stop while credentials are compiled in.
* **Requirement**: LED (`cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, ...)`): on while the
  link is `UP`, toggles every 500 ms while joining or waiting to retry, off when Wi-Fi is
  not running. The LED is written only when its state changes.
* **Requirement**: nothing in the join path blocks; log lines (`printf`) are emitted only on
  state changes (joined, attempt failed, link lost).
* **Method**: `Test`
* **Verified by**: `host-tests` (`sim/test_pico_wifi_join.cpp`: join, each failure status,
  attempt timeout, link loss, poll rate limit, LED blink, `uint32_t` ms wraparound),
  `board-bringup` (console over UART1 across repeated SWD resets; LED observed)
* **Implementation Target**: `targets/pico2w_rp2350/include/hal/wifi_join.hpp`,
  `targets/pico2w_rp2350/src/hal_platform.cpp`

### [SPEC-PICO-CORE-01] Core 1 Runs AbstractX, Core 0 Runs Only Wi-Fi
* **Why**: see `[SPEC-ARCH-05]` (`docs/DESIGN_SPECIFICATION.md`).
* **Scope**: builds with Wi-Fi on (`ABSTRACTX_PICO_WIFI=ON`, `[SPEC-PICO-CFG-01]`). With Wi-Fi off there is no
  network core and none of this section applies.
* **Boot**: the target links with `-Wl,--wrap=main`. The SDK starts `__wrap_main` on Core 0, which
  calls `stdio_init_all()` (UART1 console, both cores print through the SDK stdout mutex), starts
  Core 1 with `multicore_launch_core1_with_stack()` on a 16 KB static stack, then runs the Wi-Fi
  loop and never returns. Core 1 calls the application's `main()` (`__real_main`), so the
  application, `abstractx::init()` and every driver `init` run on Core 1 and their interrupts are
  enabled on Core 1. Applications are unchanged (no `#ifdef`).
* **Core 0 loop**: `cyw43_arch_init()`, STA mode, `WifiJoinMachine` (`[SPEC-PICO-NET-01]`), drain
  the frame rings, `cyw43_arch_wait_for_work_until()` (at most 1 ms). Nothing else.
* **Crossing** (`include/hal/frame_ring.hpp`, `FrameRing<SlotBytes, Slots>`): single producer
  (Core 1, thread context only, never an ISR), single consumer (Core 0). The producer writes a
  slot in place (`acquire` / `commit`); `commit` publishes with a release store of `head` and
  `__sev()` wakes Core 0; the consumer reads with an acquire load, sends, then releases the slot
  with a release store of `tail`. A full ring drops the frame and counts it; it never blocks
  Core 1. Two rings, because the tracer holds its buffer across many events while telemetry
  sends one frame at a time:
  * trace: 8 slots x 1024 B (`platform_trace_transport()`), filled in place by the tracer;
  * telemetry: 32 slots x 128 B (`platform_send_telemetry()`, one frame per slot; the caller's
    buffer is copied into the slot, the same one copy the old pbuf path made).
* **Zero copy on Core 0** (`[SPEC-ARCH-08]`): Core 0 wraps the slot in a `PBUF_REF` pbuf (no
  copy) and calls `udp_sendto()` to 255.255.255.255:9870; the slot is released after
  `udp_sendto()` returns (lwIP copies `PBUF_REF` data if it has to queue it). Frames produced
  before the link is up are dropped and released, so the rings never stall.
* **Doorbell**: the I/O processor's `notify_host()` no longer writes the SIO FIFO (its reader was
  Core 1 under the old plan); completions and the dispatcher are on the same core, so the
  interrupt itself wakes `wfe` (Armv8-M sets the event register when an interrupt is taken).
* **Wake from Core 0 (2026-11-04)**: a post from Core 0 sets no event on Core 1, so a Core 1 `wfe`
  could sleep through it (review 2026-11-04 T-6). `platform_init()` registers `__sev()` as the
  default wake hooks (`set_wake`), so every `post()` / `post_from_isr()` signals an event; a `wfe`
  after any post, on either core, returns at once. One instruction per post. A host that registers its
  own hooks replaces this. Not measured on the board.
* **Method**: `Test`
* **Verified by**: `host-tests` (`sim/test_pico_frame_ring.cpp`: two threads, order and content,
  full-ring drops, wraparound, 100000 frames), `thread-sanitizer` (same test under TSan),
  `boundary-race-review` (ring indices), `board-bringup` (both cores' PCs sampled over SWD: Core 0
  only in CYW43/lwIP/loop code, Core 1 in AbstractX; IMU rate with Wi-Fi joined; UDP :9870 count)
* **Implementation Target**: `targets/pico2w_rp2350/src/hal_platform.cpp`,
  `targets/pico2w_rp2350/include/hal/frame_ring.hpp`, `targets/pico2w_rp2350/CMakeLists.txt`,
  `targets/pico2w_rp2350/src/io_processor.cpp`

### [SPEC-PICO-CFG-01] Board and Wi-Fi Are Build Options
* **Why (2026-11-14)**: the target always linked `pico_cyw43_arch_lwip_poll` and wrapped `main`, and
  `hal_platform.cpp` always included `pico/cyw43_arch.h`. So it could not build for a Pico 2 (no
  CYW43439), and a Pico 2 W used as an I/O companion with the radio unused still carried the CYW43
  driver, lwIP and a core given over to Wi-Fi. A project that added AbstractX with `PICO_BOARD=pico2`
  failed to build this target.
* **Requirement (options)**: the board is the Pico SDK's `PICO_BOARD` (`pico2` or `pico2_w`). Wi-Fi is
  the cache option `ABSTRACTX_PICO_WIFI` (BOOL). Its default is the board's `PICO_CYW43_SUPPORTED`:
  ON for `pico2_w`, OFF for `pico2`. `ABSTRACTX_PICO_WIFI=ON` on a board without the CYW43 stops
  configuration with an error naming the board. `WIFI_SSID` / `WIFI_PASSWORD` given with Wi-Fi off
  are not compiled in, and configuration prints that they are ignored. The library keeps its name
  (`abstractx_target_pico2w`, `ABSTRACTX_TARGET=pico2w`) for every board and option, and carries the
  choice to C++ as `ABSTRACTX_PICO_WIFI=1` or `0` (PUBLIC). Applications need no `#ifdef`.
* **Requirement (Wi-Fi on)**: as today: `[SPEC-PICO-CORE-01]`, `[SPEC-PICO-NET-01]`, `[SPEC-PICO-TRACE-01]`.
* **Requirement (Wi-Fi off)**:
  * the target links no `pico_cyw43_arch*`, `pico_cyw43_driver` or `pico_lwip*` library, and no file of
    the target includes a CYW43 or lwIP header. A linked application has no `cyw43_`, `pbuf_`,
    `udp_` or `netif_` symbol;
  * no `-Wl,--wrap=main`: the application's `main()` runs on Core 0 as a plain Pico SDK program, its
    interrupts are enabled on Core 0, and Core 1 is free (`platform_launch_processing_domain()`);
  * `platform_init()` calls `stdio_init_all()` (the console stays on UART1, `[SPEC-PICO-HAL-03]`) and
    registers the `__sev()` wake hooks, as with Wi-Fi on;
  * there is no network: `platform_trace_transport()` returns `nullptr` (the tracer falls back to its
    static pool, 0 packets on this target, so trace events are dropped) and `platform_send_telemetry()`
    drops the frame.
* **Requirement (presets)**: `CMakePresets.json` has `pico2w` (Pico 2 W, Wi-Fi on, as today),
  `pico2w-nowifi` (Pico 2 W, Wi-Fi off) and `pico2` (Pico 2, Wi-Fi off).
* **Verified by**: `pico-build` (`tools/check_pico_build.py`: builds the three presets; each ELF exists
  and is not empty; the Wi-Fi-on image has CYW43 symbols and `__wrap_main`, the two Wi-Fi-off images
  have none of either; `pico2` with `ABSTRACTX_PICO_WIFI=ON` fails to configure), `host-tests`
  (`tests/test_check_pico_build.py`: the symbol checks fail on a Wi-Fi-linked symbol list),
  `board-bringup` (a Pico 2 W running a Wi-Fi-off image: console on UART1, app on Core 0)
* **Implementation Target**: `targets/pico2w_rp2350/CMakeLists.txt`, `targets/pico2w_rp2350/src/hal_platform.cpp`,
  `CMakePresets.json`, `tools/check_pico_build.py`
* **Not implemented yet**: trace and telemetry over USB or UART with Wi-Fi off; the board run
  (`board-bringup`) of a Wi-Fi-off image.

### 4.1 IMU Auto-Sample Pipeline
Every step runs on the application's core: Core 1 with Wi-Fi on (`[SPEC-PICO-CORE-01]`), Core 0 with Wi-Fi off.
1. **ICM-42688-P asserts `DRDY` (GP20 / Pin 26)**:
   - Hardware triggers the GPIO interrupt.
   - The ISR latches `uint64_t timestamp_ns = hal::get_timer().get_time_ns()`.
2. **The ISR Triggers the Full-Duplex DMA Burst**:
   - Asserts CS (`GP13 = 0`).
   - Starts simultaneous 15-byte SPI1 TX/RX DMA burst (`TEMP_DATA1` through `GYRO_DATA_Z0`).
3. **DMA Completion ISR**:
   - De-asserts CS (`GP13 = 1`).
   - Formats a 64-byte `DMA_Stream` TLP (`Channel = 0x02`, `Tag = 0x01`, latched `timestamp_ns`, 15-byte payload).
   - Enqueues into `g_sensor_ring.push_from_isr(tlp)`.
4. **Coroutine Execution**:
   - The interrupt itself ends the core's `wfe`; there is no SIO FIFO doorbell.
   - `abstractx::step()` pops the TLP from `g_sensor_ring`, matches the awaiting coroutine, and resumes `imu_task`.

---

## 5. Build & Target Artifacts

Compiling for Pico 2 W generates the deployable UF2 binary:
```bash
cmake --preset pico2w
cmake --build build_pico2w
# Generates build_pico2w/apps/gps_imu_app/gps_imu_app.uf2
```
To flash, hold the **BOOTSEL** button on the Pico 2 W, connect USB, and copy `gps_imu_app.uf2` to the `RPI-RP2` volume.
