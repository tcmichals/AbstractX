# Unified Linux Target Specification (`targets/linux`)

* **Architecture**: POSIX / Linux Character Device Driver Model (ARM64, x86_64, RISC-V Linux)
* **Kernel Interfaces**: `spidev`, `i2c-dev`, `termios2`, `libgpiod v2`, `eventfd`, `epoll`
* **Status**: Complete & Verified

---

## 1. Architectural Overview

The unified Linux target (`targets/linux/`) provides production-ready, POSIX/Linux-native HAL implementations designed for both embedded Linux Single Board Computers (SBCs, such as Allwinner A5E, Raspberry Pi CM4/5, BeagleBone) and workstation desktop SITL simulation.

### The Hybrid Reactor + Dedicated Worker Pattern
On Linux, kernel `/dev/spidev*` and `/dev/i2c-*` drivers are **strictly synchronous blocking `ioctl()` calls** (`SPI_IOC_MESSAGE` and `I2C_RDWR`) that do not support non-blocking `epoll()`. Running them on the reactor thread would stall the event loop for milliseconds. Conversely, `termios2` serial, `libgpiod` v2 GPIO lines, and inter-thread `eventfd` doorbells **natively support `epoll()`**.

AbstractX splits Linux responsibilities cleanly:
1. **The Signaling Plane**: Linux **`epoll`** and **`eventfd`** manage thread sleep and instant wakeups with zero CPU busy-spinning.
2. **The Data Plane**: **ETL (Embedded Template Library)** provides lock-free, zero-heap SPSC rings (`etl::queue_spsc_isr`) and type-safe delegates (`etl::delegate`).
3. **Dedicated Bus Workers**: Independent background worker threads (`SpiWorker`, `I2cWorker`) execute blocking bus `ioctl()`s without contending with or stalling each other.

![Linux hybrid reactor: the main epoll reactor hands requests to the SPI and I2C worker threads through etl::queue_spsc_isr rings and eventfd notifies; the workers run blocking ioctl()s in parallel and complete through request.complete(), which writes the awaiter's result slot and posts its coroutine to the Dispatcher; the post writes the host's eventfd, so the host thread wakes and step() resumes the coroutine](assets/specification-reactor-workers.svg)

### 1.1 Industrial IIO Subsystem Model & Seamless Hardware Offload

`targets/linux/` operates conceptually as a **user-space Industrial I/O (IIO)** subsystem:
1. **Triggered Streaming Data Plane**:
   - Equivalent to Linux `/dev/iio:deviceX` trigger buffers.
   - Hardware events (e.g., `libgpiod` Pin 3 IMU `DRDY` rising edge interrupt) trigger instant autonomous sampling, packaging samples into 64-byte `DMA_Stream` TLPs stamped with 64-bit nanosecond kernel timestamps (`gpiod_edge_event_get_timestamp_ns()`).
2. **Split-Transaction Control Plane**:
   - Equivalent to Linux IIO `sysfs` channel attributes.
   - Non-blocking `MemRd`, `MemWr`, and `IOCTL` TLPs perform runtime sensor configuration (scale, filter cutoff, calibration) and return asynchronous `Cpl`/`CplD` packets without blocking coroutine execution.

#### Seamless Offload to Coprocessor or FPGA
While `targets/linux/` executes this pipeline entirely within Linux user-space via POSIX character devices (`spidev`, `i2c-dev`, `termios2`, `libgpiod` v2), the **Application Coroutine Domain remains 100% decoupled from the physical bus drivers**.

For mission-critical industrial applications where Linux kernel scheduling jitter or CFS latencies cannot be tolerated at high sampling rates (e.g. 1 kHz to 8 kHz IMU loops), **the `ioProcessor` can be relocated to a dedicated real-time coprocessor or FPGA without changing a single line of application code**:
* **Real-Time Coprocessor Offload (AMP)**: Moving `ioProcessor` to an RP2350 (Pico 2 W Core 0), Allwinner E906 RISC-V, STM32MP1 Cortex-M4, or ESP32-P4 connects physical sensor interrupts directly to bare-metal ISRs with deterministic sub-microsecond latency, streaming TLPs over shared SRAM or mailbox rings to Linux.
* **FPGA Hardware Offload**: Moving `ioProcessor` to an FPGA (Zynq, Cyclone V, or PCIe accelerator card) moves bus clocking and timestamp latching into hardware logic (< 10 ns jitter), streaming 64-byte TLPs across AXI DMA or PCIe MSI-X directly into Linux host RAM.

### 1.2 Sensor HW Fusion Engine on Linux

`targets/linux/src/io_processor.cpp` provides the native Linux implementation of the **Sensor HW Fusion API**:
1. **Trigger Handling (`epoll` Integration)**:
   - **Physical ISR Trigger**: `libgpiod` v2 edge detection (`gpiod_line_request_get_fd()`) is registered in the `epoll` of the worker thread of the sensor's bus. No extra thread is needed.
   - **Periodic Auto-Trigger**: POSIX `timerfd` can be registered directly in `epoll_wait()` to drive periodic sensor sweeps.
2. **Autonomous ASAP Read & Forward**:
   - On trigger, the bus worker takes the nanosecond kernel timestamp (`gpiod_edge_event_get_timestamp_ns()`) and makes the transfer itself, with no thread switch in between.
   - On bus completion, the payload is wrapped into a 64-byte `DMA_Stream` TLP stamped with the kernel timestamp and pushed into the I/O processor's ingress ring (`ingress_rx_ring`, `io_processor.yaml`); `notify_host()` then signals the RX doorbell eventfd and calls `abstractx::wake()`.
3. **Bus Lockout Invariant (`ASP_STATUS_BUS_LOCKED`)**:
   - When Auto-DMA is armed (`auto_mode == true`), the bound bus is locked exclusively for autonomous streaming.
   - Any manual transfer request (`make_spi_transfer`) arriving on `g_tx_ring` is immediately rejected with completion status `ASP_STATUS_BUS_LOCKED` (`0x05`).
   - The application disarms auto-mode via `make_hw_fusion_control(ch, false)` to unlock the bus for manual register configuration, calibrations, or diagnostics.

---

## 2. Hardware Peripheral Subsystems

### 2.1 SPI Subsystem (`spidev` & `SpiWorker`)
* **Interface**: Linux kernel `/dev/spidevX.Y` via `<linux/spi/spidev.h>`.
* **Execution**: Dedicated `SpiWorker` background thread.
* **Transfer API**: Full-duplex simultaneous TX/RX via `struct spi_ioc_transfer`.
* **Dynamic Speed Control**: `ioctl(fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed_hz)`.
* **Lock-Free Concurrency**: Dedicated `etl::queue_spsc_isr<SpiRequest, 16>` ensures strict FIFO hardware serialization with zero mutex locks.
* **Workstation Fallback**: If `/dev/spidev*` is absent, automatically simulates sensor responses (e.g. ICM-42688 WHO_AM_I = 0x47) for desktop CTest validation.

### `[SPEC-LINUX-SPI-01]` Linux SPI Bridge Request Correlation & Pipelined Completions
The Linux target `LinuxIoProcessor` bridge SPI path forwards manual SPI transactions received via egress TLPs to `SpiWorker`.
* **Goal**: Support pipelined and back-to-back asynchronous SPI requests on the Linux SPI bridge without tag corruption, channel mismatch, or buffer clobbering.
* **Requirement**:
  - `LinuxIoProcessor` MUST maintain an array of in-flight transaction descriptors (`BridgeSpiSlot`, capacity 16 matching `SpiWorker::RequestQueue`).
  - Each descriptor holds its own dedicated TX buffer (64B), dedicated RX buffer (64B), request tag, and channel.
  - The completion callback MUST be bound directly to the descriptor instance via `etl::delegate` so that the completion TLP is constructed with the exact tag, channel, and RX payload corresponding to the request.
  - If all slots are in use or `SpiWorker`'s queue is full, the request MUST be rejected immediately with `ASP_STATUS_QUEUE_FULL` (`0x04`) rather than overwriting in-flight transactions.
  - On completion, the descriptor MUST be returned to the pool for reuse.
* **Refines**: `[SPEC-ARCH-01]`
* **Method**: `Test`
* **Verified by**: `host-tests` (`sim/test_io_processor.cpp`), `sanitizer-gate`, `thread-sanitizer`
* **Implementation Target**: `targets/linux/src/io_processor.cpp`


### 2.2 I2C Subsystem (`i2c-dev` & `I2cWorker`)
* **Interface**: Linux kernel `/dev/i2c-X` via `<linux/i2c-dev.h>` and `<linux/i2c.h>`.
* **Execution**: Dedicated `I2cWorker` background thread.
* **Transfer API**: `ioctl(fd, I2C_RDWR, &rdwr_data)`.
  - **Repeated-Start (Write-then-Read)**: Two messages in one atomic ioctl (`msgs[0]` write register, `msgs[1]` read bytes).
  - **Write Burst**: Single write message with data payload.
  - **Read Burst**: Single read message.
* **Workstation Fallback**: If `/dev/i2c-*` is absent, automatically simulates barometer calibration/pressure bytes.

### `[SPEC-LINUX-HAL-01]` Linux SPI / I2C Driver Completion Delivery and Refused Submits
`LinuxSpiDriver` and `LinuxI2cDriver` (also built for Zynq) are the `ISpi` / `II2c` implementations
on Linux. They hand each request to `SpiWorker` / `I2cWorker`, whose thread runs the ioctl.
* **Goal**: an awaiter sees the real outcome of its own transfer (an ioctl failure is an error,
  never `Ok` with 0 bytes), and a request the worker cannot take never leaves a coroutine waiting.
* **Requirement**:
  - The worker MUST deliver every completion through the owning driver's
    `AsyncDriverBase::push_completion_from_isr` (a completion sink bound by the driver). A worker
    without a bound sink (the I/O processor bridge) MUST call `request.complete()` itself. Both end
    in `request.complete()`, the one completion path ([SPEC-ARCH-16] item 8): it runs the request
    callback, writes `result_slot`, posts the coroutine handle to the Dispatcher and marks the
    request Done, and skips an abandoned request. There is no shared result ring: the Dispatcher's
    ready queue is the only ring back to the coroutine thread, and the host's eventfd wakes it
    (`hosts/posix`).
  - A failing `SPI_IOC_MESSAGE` / `I2C_RDWR` ioctl MUST complete with a non-`Ok` status
    (`SpiStatus::DmaError`, `I2cStatus::NackAddress`) and `transferred_bytes = 0`.
  - `SpiWorker::submit` / `I2cWorker::submit` MUST return `false` when the worker thread is not
    running or its queue is full, and MUST synchronize the `running_` check and queue enqueue with
    `stop()` so no request can be enqueued after `stop()` drains the queue. The driver MUST then
    complete a refused request at once through `push_completion_from_isr` with
    `SpiStatus::QueueFull` / `I2cStatus::QueueFull`.
  - **No silent simulation (2026-11-06, full-audit buses finding 8)**: when the device did not open,
    a transfer fails (`SpiStatus::BusError` / `I2cStatus::BusError`, `transferred_bytes = 0`). The
    synthetic data (ICM WHO_AM_I and flight dynamics, compass vector, byte patterns) is produced only
    when the process asked for it with `ABSTRACTX_SIM_BUS=1` (host tests and SITL set it); before, a
    missing device returned invented data with `Ok`, so a wiring or permission fault looked like a
    working sensor.
  - The device path is a constructor argument of the driver class (default `/dev/spidev1.0`,
    `/dev/i2c-1`), and the classes live in `linux_spi_driver.hpp` / `linux_i2c_driver.hpp`, so a
    host test can run the real driver against a device that fails (`/dev/null`).
* **Refines**: `[SPEC-HAL-01]`, `[SPEC-HAL-02]`
* **Method**: `Test`
* **Verified by**: `host-tests` (`sim/test_linux_hal_completion.cpp`, `sim/test_linux_bus_no_sim.cpp`), `sanitizer-gate`, `thread-sanitizer`
* **Implementation Target**: `targets/linux/include/bus_sim.hpp`, `targets/linux/include/spi_worker.hpp`, `targets/linux/include/i2c_worker.hpp`, `targets/linux/include/linux_spi_driver.hpp`, `targets/linux/include/linux_i2c_driver.hpp`

### 2.3 Serial / UART Subsystem (`termios2` with `ASYNC_LOW_LATENCY`)
* **Interface**: `/dev/ttyX` (`/dev/ttyS*`, `/dev/ttyUSB*`, `/dev/ttyAMA*`).
* **Arbitrary Baud Rates**: Uses `struct termios2` with the `BOTHER` flag (`<asm/termbits.h>`) to set any arbitrary custom speed (e.g., 921,600 or 1,500,000 baud) with 1-baud precision.
* **Sub-Millisecond Low Latency**: Configures `ASYNC_LOW_LATENCY` via `ioctl(fd, TIOCSSERIAL)` to bypass kernel TTY flip-buffer batching.
* **Non-Blocking Reactor Integration**: Opened with `O_NONBLOCK` and registered directly in `epoll`.

### 2.4 GPIO Subsystem (`libgpiod` v2)
* **Interface**: Modern `libgpiod` v2 API (`<gpiod.h>`).
* **Edge Detection**: Configures hardware edge detection (e.g. Rising edge for Pin 3 IMU DRDY) using `gpiod_line_settings_set_edge_detection()`.
* **Epoll Integration**: Line request file descriptor (`gpiod_line_request_get_fd()`) is added to `epoll`.
* **Nanosecond Timestamps**: On trigger, extracts `gpiod_edge_event_get_timestamp_ns()` for hardware-level nanosecond correlation into `Tlp64::timestamp_ns`.

### `[SPEC-LINUX-HAL-02]` Port Table and Port List (`[SPEC-HAL-15]`, EL-1027-33; Linux and Zynq)
* **Requirement**: on Linux a port is a device file. The default paths live in one header,
  `targets/linux/include/hal/ports.hpp`; `hal_spi.cpp`, `hal_i2c.cpp` and the I/O processor take them from
  there. The Zynq target compiles the same Linux HAL files, so the same table applies (a Zynq image with
  other device names changes the header, not the drivers).
* **Port list** (`get_*_port`):

  | Call | Port | Device |
  | :--- | :--- | :--- |
  | `get_spi_port(0)`, `get_spi_port(1)`, `get_spi_driver()` | SPI1 CS0 | `/dev/spidev1.0` (A5E header SPI1) |
  | `get_i2c_port(0)`, `get_i2c_port(1)`, `get_i2c_driver()` | I2C1 | `/dev/i2c-1` |
  | `get_uart_port(0)`, `get_uart_driver()` | the UART the app opens | path given to `linux_uart_open()` at run time |

  Any other number returns `nullptr`.
* **Verified by**: `host-tests` (`sim/test_platform_ports.cpp`: Linux port list)
* **Implementation Target**: `targets/linux/include/hal/ports.hpp`, `targets/linux/src/hal_spi.cpp`, `targets/linux/src/hal_i2c.cpp`, `targets/linux/src/hal_uart.cpp`

### `[SPEC-LINUX-HAL-03]` UART Receive Ring for Coroutines (2026-11-06, full-audit buses finding 6)
* **Goal**: `co_await uart.read_async(min, timeout_us)` works on Linux as on the E906 ([SPEC-HAL-10]),
  with the same ring type, so an app moves between them unchanged.
* **Requirement (ring and reader)**: `LinuxUartDriver` owns a `UartRxRing<256, 16>` (4 KB). The first
  `rx_ring()` call on an open device starts one reader thread, the Linux counterpart of the receive
  interrupt: it `poll()`s the tty fd and a kick eventfd, `read()`s straight into the ring storage at its
  write position (no intermediate copy, [SPEC-ARCH-08]), calls `produced_from_isr(n, end_of_frame)` with
  `end_of_frame` = the kernel buffer is empty after the read (the counterpart of the E906 RX timeout),
  then `abstractx::wake()`. `close()` and the destructor stop and join it.
* **Requirement (deadline)**: the ring's deadline hook stores the token and deadline and kicks the
  thread, whose `poll()` timeout is the time to the deadline; at expiry it calls `deadline_from_isr`
  once (a stale token is ignored by the ring).
* **Requirement (one consumer)**: while the reader thread runs, polled `read()` / `read_byte()` return
  0 ([SPEC-HAL-11]: polled reads are bring-up only).
* **Requirement (no device)**: no device open -> `rx_ring()` is `nullptr` (`read_async` NotSupported);
  the synthetic UBX-NAV-PVT stream of polled `read()` runs only with `ABSTRACTX_SIM_BUS=1`
  ([SPEC-LINUX-HAL-01] no silent simulation).
* **Verified by**: `host-tests` (`sim/test_linux_uart_rx.cpp`: pseudo-terminal as the device; bytes
  reach `read_async`, a partial frame ends the read, deadline Timeout, 1000 reads flat), `thread-sanitizer`
* **Implementation Target**: `targets/linux/include/linux_uart_driver.hpp`, `targets/linux/src/hal_uart.cpp`

### `[SPEC-LINUX-GPIO-02]` `IGpio` Edge Interrupts Run Their Handler (2026-11-06, full-audit buses finding 7)
* **Goal**: `IGpio::configure_interrupt` means the same on Linux as on a microcontroller: each edge
  runs the handler once, in interrupt-like context, and wakes the loop.
* **Requirement**: `LinuxGpioDriver` (`linux_gpio_driver.hpp`, chip path a constructor argument,
  default `/dev/gpiochip0`) runs one edge thread, the Linux counterpart of the GPIO interrupt. The
  thread `poll()`s the gpiod line-request fd (or the simulated edge eventfd when the chip does not
  exist, [SPEC-LINUX-GPIO-01]) and a stop eventfd; for each edge, while `enable_interrupt(pin, true)`,
  it calls the handler with the line, then calls `abstractx::wake()`. The handler follows the ISR
  contract: it never resumes a coroutine (AGENTS §3). `configure_interrupt` stops a running thread
  before it re-opens the line; the destructor stops and joins it. Before this, the events were read
  only in `dispatch_interrupt_events()`, which nothing called, so no handler ever ran.
* **Requirement (pin I/O, 2026-11-06)**: `configure_pin(pin, Output|Input, pull)` requests the line from
  the chip (libgpiod v2, one request per line, consumer `AbstractX`); `write_pin` / `toggle_pin` set an
  output line (a line not yet configured is requested as output on first write), `read_pin` reads it.
  `Alternate` / `Analog` are not Linux GPIO functions: refused (counted). When the chip or line cannot
  be requested, the operation does nothing, `read_pin` returns `false`, and `io_errors()` counts it;
  levels are kept in memory instead only with `ABSTRACTX_SIM_BUS=1` ([SPEC-LINUX-HAL-01] no silent
  simulation). Before, every pin call only touched an in-memory array. A build without libgpiod v2 has
  no line to request and follows the same rule: every `configure_pin`, `write_pin`, `toggle_pin` and
  `read_pin` is counted (2026-11-06: `write_pin` was not).
* **Verified by**: `host-tests` (`sim/test_linux_gpio_edges.cpp`: 1000 simulated edges -> 1000 handler
  calls from the edge thread, none while disabled, clean stop; missing chip: pin I/O fails and is counted,
  simulated levels only on request), `thread-sanitizer`, `board-bringup` (a real line: not run)
* **Implementation Target**: `targets/linux/include/linux_gpio_driver.hpp`, `targets/linux/src/hal_gpio.cpp`

### `[SPEC-LINUX-GPIO-01]` GPIO-Edge Auto Channel: Which Line, Which spidev, No Silent Simulation
* **Why**: the Linux A55 column of the sensor latency comparison (`TODO.md` 2a) runs the same
  channel as the E906 bench `A` ([SPEC-E906-BENCH-05]): DRDY edge -> SPI read -> TLP in the
  ingress ring. Until 2026-10-30 the backend opened `/dev/gpiochip0` and `/dev/spidev0.0` whatever
  the channel said, fell back to simulation silently when the line could not be requested, and
  stamped simulated edges with time 0.
* **Requirement**: a `GpioEdge` channel requests line `trigger_pin` on the GPIO chip set with
  `abstractx::target::set_linux_gpiochip(path)` (default `/dev/gpiochip0`). On the Cubie A5E the
  pin is the chip's line offset (PI8 = 264 on the main PIO chip, the same `bank * 32 + n` numbering
  the E906 uses, [SPEC-E906-IRQ-07]).
* **Requirement**: the SPI device is `/dev/spidev<bus_index>.<cs_pin>` of the first SPI channel
  (a bridge transfer that arrives first uses `/dev/spidev<bus_index>.<device>`). One `SpiWorker`
  serves the backend.
* **Requirement**: when the chip opens but the line request fails (pin owned by another consumer,
  bad offset), `init_channel` returns false and `configure()` fails. Simulation is used only when
  libgpiod is not built in or the chip does not exist (host / SITL), and `linux_trigger_simulated()`
  says so.
* **Requirement (libgpiod v2 detected by the build, 2026-11-06)**: CMake defines
  `ABSTRACTX_HAS_LIBGPIOD_V2=1` (PUBLIC on the Linux target) when pkg-config finds libgpiod >= 2, and
  `gpio_gpiod.hpp` includes `<gpiod.h>` only then. The header used to test
  `defined(GPIOD_LINE_DIRECTION_INPUT)`, which is an enum value in libgpiod v2, not a macro, so the gpiod
  code was never compiled: every Linux build, on a board too, ran the simulated edge eventfd and never
  requested a line. (The A5E bank-I observation below was made with `gpiomon`, independent of this.)
* **Requirement**: edge timestamps are `CLOCK_MONOTONIC` ns: the kernel's
  `gpiod_edge_event_get_timestamp_ns()` on hardware (monotonic by default), `clock_gettime` for a
  simulated edge. Edges found together start one read, stamped with the newest: the sensor holds one
  sample. The older ones count in `auto_overruns()`; none is dropped silently.
* **Requirement (no hand-off between threads for one device, owner 2026-12-23)**: a data-ready edge is
  waited for by the worker thread of the channel's own bus. `SpiWorker` / `I2cWorker` sleep in one
  `epoll` on their request eventfd and the gpiod lines of their channels, run `IoEngine::on_trigger`
  and make the transfer themselves. The engine thread (`step()` / `run()`) MUST NOT be needed for a
  sample and MUST NOT make a blocking bus call. Rationale: through the engine thread, an IMU at 8 kHz
  with 7 cores loaded lost 1,811 and 2,096 of 32,000 samples on the Cubie A7Z; without it 97 and 112.
* **Requirement**: the SPI completion runs on the `SpiWorker` thread and only pushes the TLP and calls
  `on_rx_pushed` ([SPEC-LINUX-HAL-01]). `LinuxIoBackend` wakes its `epoll` reactor via a dedicated
  internal `wake_eventfd_`, written once until the engine thread has seen it, and synchronizes
  trigger lifecycle across `init_channel`, `poll_events`, and `on_stop` so `stop()` from another
  thread safely wakes `poll_events()` without use-after-close.
* **Not known yet**: on the Cubie A5E with kernel 7.1, bank-I edges latch `EINT_STA` but never
  reach Linux's GIC ([SPEC-E906-IRQ-07] "Not yet known"), so the hardware column is blocked.
* **Verified by**: `host-tests` (`sim/test_linux_drdy_auto.cpp`: also samples with no engine thread at all; `sim/test_linux_gpio_edges.cpp`: the build has libgpiod v2 when pkg-config finds it), `sanitizer-gate`, `thread-sanitizer`
* **Implementation Target**: `targets/linux/src/io_processor.cpp`, `targets/linux/include/gpio_gpiod.hpp`, `targets/linux/include/linux_io.hpp`, `targets/linux/CMakeLists.txt`

### `[SPEC-LINUX-RT-01]` Real-Time Thread: Priority, Own Core, Locked Memory
* **Requirement**: `make_realtime()` sets the calling thread to `SCHED_FIFO` with a given priority, binds it to one core, and locks the memory of the whole process, now and in future (`mlockall(MCL_CURRENT | MCL_FUTURE)`). It touches the stack beforehand and keeps freed memory, so that no page has to be fetched later.
* **Requirement**: threads started afterwards do not get the priority (`SCHED_RESET_ON_FORK`).
* **Requirement**: the result says for each of the three whether it worked, and the error. Whether to go on without is the caller's decision; nothing is hidden.
* **Order**: start other threads, the trace writer (`[SPEC-TRACE-11]`) included, before this call: they keep all cores.
* **Needs**: root, or `CAP_SYS_NICE` and `CAP_IPC_LOCK`.
* **Verified by**: `host-tests` (`sim/test_linux_realtime.cpp`)
* **Implementation Target**: `targets/linux/include/realtime.hpp`

### `[SPEC-LINUX-RT-02]` The Other Threads Stay off the Real-Time Core, and the Way Back
* **Why**: a thread that writes a file or a trace on the real-time thread's core takes its time. And a program that starts itself again (`exec`) keeps priority and core: every thread it starts before its own set-up would be a real-time thread on that one core.
* **Requirement**: `cores_without(core, count)` gives every core but one, one bit each (0 when there is one core only, or none was set aside). `stay_on_cores(cores)` keeps the calling thread on those; 0 changes nothing. It returns the error. The trace writer (`[SPEC-TRACE-11]`) uses it.
* **Requirement**: `make_ordinary()` sets the calling thread back to `SCHED_OTHER` on all cores, and returns the error.
* **Limit**: the first 64 cores. `make_ordinary()` asks for all cores: a choice of cores the program was started with (`taskset`) is not kept; a cgroup's limit is, the kernel applies it.
* **Verified by**: `host-tests` (`sim/test_linux_realtime.cpp`)
* **Implementation Target**: `targets/linux/include/realtime.hpp`

### `[SPEC-LINUX-FS-01]` A File Replaced as a Whole
* **Why**: a settings file that is half written when the power goes is lost; a program must find the old one or the new one. Came from a flight program on 2026-12-27 (it wrote this by hand).
* **Requirement**: `replace_file(path, data, size)` writes `<path>.new`, `fsync`, renames it over `path` and does `fsync` on the folder (the new name is on the storage too). Any failure leaves `path` as it was and is returned as the step that failed and its `errno`; nothing is printed.
* **Requirement**: no heap. It blocks for as long as the storage takes: call it from a thread that may wait, never from the event loop or a real-time thread.
* **Limit**: one writer per path (two would share `<path>.new`). A power cut between rename and the folder's `fsync` gives the old or the new file, which one is not known.
* **Verified by**: `host-tests` (`sim/test_linux_durable_file.cpp`)
* **Implementation Target**: `targets/linux/include/abstractx/durable_file.hpp`

### `[SPEC-LINUX-OUT-01]` Printing That Never Holds Up the Program
* **Why**: `printf` to a terminal, an ssh connection or a slow file can wait for milliseconds or for ever. The event loop must not wait, and libraries it runs do print. Came from a flight program on 2026-12-27.
* **Requirement**: `divert_output(variable, helper_name)` puts stdout and stderr on a pipe that never waits; a second process reads it and writes to where they went before. A full pipe loses the text. When stdout and stderr went to the same place they share one pipe, so their order is kept.
* **Requirement**: a process and not a thread: it also writes the last words of a program that crashes. At exit the program waits up to 1 s for it to write what is left.
* **Requirement**: `SIGPIPE` and `SIGHUP` are ignored from then on: a reader that goes away does not end the program.
* **Requirement**: a program that starts itself again (`exec`) goes on with the same helper; `variable` names the environment variable that carries its process number.
* **Order**: call it before another thread runs and before anything was printed (`setvbuf` on a used stream does nothing in glibc: lines then leave only when the buffer is full).
* **Limit**: text is lost when more is printed than the pipe (64 KB) holds before the helper runs. Nothing counts the loss.
* **Verified by**: `host-tests` (`sim/test_linux_output_process.cpp`)
* **Implementation Target**: `targets/linux/include/abstractx/output_process.hpp`

### `[SPEC-LINUX-PROF-01]` Step Times of a Sample on the Bus Thread
* **Goal**: see where a sample spends its time on Linux with our own profiler, not by guessing (AGENTS.md 10.12).
* **Requirement**: with `-DABX_STEP_PROFILE=ON` the SPI thread records, per data-ready sample, the time of each step in a
  histogram of 250 ns bins: wake (kernel edge time stamp to thread running), read edge, start, transfer (the `ioctl`),
  publish, notify. Without the option the calls are empty. Only that thread writes; it is read after the thread stopped.
* **Verified by**: `board-bringup` (`imu_latency` on the Cubie A7Z, plain Linux and the engine with the same marks)
* **Implementation Target**: `targets/linux/include/bus_profile.hpp`

### 2.5 Timer Subsystem (`CLOCK_MONOTONIC` & `timerfd`)
* **Resolution**: Monotonic nanosecond hardware clock (`CLOCK_MONOTONIC`).
* **Asynchronous Delays**: Non-blocking coroutine yields backed by `timerfd` integrated into `epoll`.

### 2.6 AbstractX Reactor: Zero-Heap Asynchronous POSIX Engine (`abstractx::reactor`)

The **AbstractX Reactor** (`abstractx::reactor`) is the standalone, zero-heap event demultiplexer and coroutine engine for Linux and POSIX targets. Rather than pulling in heavy external dependencies like Boost.Asio or spawning thread-per-device worker threads, AbstractX Reactor leverages Linux `epoll` to drive C++20 stackless coroutines across network sockets, inter-core RPMsg-Lite endpoints, FPGA UIO interrupts, and high-resolution timers.

```mermaid
flowchart TD
    subgraph SOURCES["Heterogeneous Linux I/O Descriptors (Zero-Copy)"]
        SOCK["<b>UDP / TCP Sockets</b><br/><code>int sock_fd</code><br/>CTF 1.8 Telemetry • Studio CLI"]
        RPMSG["<b>Linux RPMsg-Lite</b><br/><code>/dev/rpmsgX (rpmsg_char)</code><br/>E906 / Cortex-M Shared SRAM"]
        UIO["<b>Hardware FPGA UIO</b><br/><code>/dev/uioX</code><br/>AXI Crossbar IRQ & DMA"]
        TFD["<b>High-Res Timers</b><br/><code>timerfd / eventfd</code><br/>Nanosecond Flight Deadlines"]
    end

    subgraph REACTOR["AbstractX Reactor (targets/linux/)"]
        EPOLL["<b>EpollReactor (epoll_create1)</b><br/><code>epoll_ctl(EPOLLIN | EPOLLOUT | EPOLLET)</code><br/>Zero Heap • Static <code>std::span&lt;epoll_event&gt;</code>"]
        DISPATCHER["<b>Cooperative Dispatcher (step)</b><br/>Zero thread hops • direct <code>.resume()</code> call"]
    end

    subgraph CORO_ENGINE["AbstractX C++20 Coroutine Flight Stack"]
        TASK1["<code>co_await socket.recv_async(span)</code>"]
        TASK2["<code>co_await rpmsg.send_async(tlp)</code>"]
        TASK3["<code>co_await uio.await_irq_async()</code>"]
    end

    SOCK & RPMSG & UIO & TFD -->|Register FD| EPOLL
    EPOLL -->|Non-blocking Wakeup| DISPATCHER
    DISPATCHER -->|<code>.resume()</code>| TASK1 & TASK2 & TASK3
```

### `[SPEC-REACTOR-01]` Zero-Heap C++20 AbstractX Reactor Demultiplexer
The core reactor MUST provide non-blocking event demultiplexing around Linux `epoll_create1(EPOLL_CLOEXEC)`, `epoll_ctl`, and `epoll_wait`.
* **Zero Dynamic Heap**: The reactor engine MUST NOT perform any dynamic memory allocations (`operator new`, `malloc`). All epoll event buffer slices MUST be passed via `std::span<struct epoll_event>`.
* **One-Shot Event Registration**: File descriptor subscriptions MUST use `EPOLLONESHOT` or edge-triggered modes to prevent spurious wakeups and stampeding coroutines.
* **Refines**: `[SPEC-ARCH-01]`
* **Method**: `Test`
* **Verified by**: `host-tests`, `sanitizer-gate`
* **Implementation Target**: `targets/linux/include/abstractx/reactor/epoll_reactor.hpp`

### `[SPEC-REACTOR-02]` Non-Blocking Asynchronous Socket Coroutine Awaiter
The reactor MUST provide zero-heap C++20 coroutine awaitables for UDP and TCP network sockets (`AsyncUdpSocket`).
* **Non-Blocking Operation**: Sockets MUST be configured with `SOCK_NONBLOCK` and `SOCK_CLOEXEC`.
* **Zero-Copy Span API**: Send and receive methods MUST operate directly on caller-provided `std::span<uint8_t>` buffers without intermediate heap buffers.
* **Symmetric Cancellation**: When a socket coroutine is cancelled or times out, the pending descriptor subscription MUST be deregistered cleanly from `epoll` via `EPOLL_CTL_DEL`.
* **Refines**: `[SPEC-ARCH-01]`, `[SPEC-ARCH-08]`
* **Method**: `Test`
* **Verified by**: `host-tests`, `sanitizer-gate`
* **Implementation Target**: `targets/linux/include/abstractx/reactor/async_socket.hpp`

### `[SPEC-REACTOR-03]` Non-Blocking Linux RPMsg-Lite Character Device Awaiter
The reactor MUST provide a C++20 coroutine awaitable (`AsyncRpmsgEndpoint`) for Linux `virtio_rpmsg_bus` character devices (`/dev/rpmsgX` / `/dev/rpmsg_ctrlX`).
* **Hardware Inter-Core Synchronization**: Reading from `/dev/rpmsgX` MUST suspend the coroutine until the Linux kernel virtio interrupt signals `POLLIN`.
* **Connecting**: `open_channel(name, address)` asks `/dev/rpmsg_ctrl0` for the channel's endpoint, because Linux creates no `/dev/rpmsgN` by itself, and removes it again on close, unless the kernel already did because the co-processor is gone (asking twice crashes Linux 7.1).
* **Zero-Copy 64B TLP Transport**: Directly moves 64-byte `Tlp64` datagrams between user memory and shared SRAM coprocessor mailboxes without intermediate serialization.
* **Refines**: `[SPEC-ARCH-01]`, `[SPEC-ARCH-08]`, `[SPEC-TLP-01]`
* **Method**: `Test`
* **Verified by**: `host-tests`, `sanitizer-gate`
* **Implementation Target**: `targets/linux/include/abstractx/reactor/async_rpmsg.hpp`

### `[SPEC-REACTOR-04]` Non-Blocking Hardware UIO Interrupt Awaiter
The reactor MUST provide a C++20 coroutine awaitable (`AsyncUioDevice`) for FPGA hardware interrupts exposed via `/dev/uioX`.
* **Hardware Interrupt Await**: Coroutines await physical FPGA crossbar switch interrupts via `co_await uio.await_irq_async()`.
* **Zero Polling**: Suspends until the Linux kernel UIO subsystem signals `POLLIN`, unmasking the interrupt vector with zero CPU busy-spinning.
* **Refines**: `[SPEC-ARCH-01]`, `[SPEC-HAL-01]`
* **Method**: `Test`
* **Verified by**: `host-tests`, `sanitizer-gate`
* **Implementation Target**: `targets/linux/include/abstractx/reactor/async_uio.hpp`

### `[SPEC-REACTOR-05]` The Host's Thread Waits for the Reactor
* **Goal**: sockets, RPMsg and UIO need no thread and no polling interval of their own.
* **Requirement**: `reactor::post_ready()` posts the coroutine of every ready fd and never resumes one itself ([SPEC-ARCH-10]).
  `posix_host::watch(reactor.fd(), &reactor::post_ready, &reactor)` makes the POSIX host's one wait cover it. An awaiter destroyed
  while it waits disarms its fd. Watched fds are looked at after every `step()`, also when a coroutine keeps the host busy.
* **Refines**: `[SPEC-ARCH-10]`, `[SPEC-ARCH-15]`
* **Verified by**: `host-tests` (`sim/test_posix_host_watch.cpp`), `sanitizer-gate`
* **Implementation Target**: `targets/linux/include/abstractx/reactor/post_ready.hpp`, `hosts/posix/src/posix_host.cpp`

### `[SPEC-SHM-01]` TLPs Through Shared Memory
* **Goal**: a co-processor's samples reach Linux without a kernel worker in between, which made RPMsg late under load.
* **Requirement**: `shm::Window` (at most 8 KB, both sides map it) holds one ring for each direction. One writer and one reader per
  ring, aligned 32-bit accesses, no lock. A slot carries its packet number, written last, and a checksum: a packet is delivered whole and
  in order or not at all. The writer never waits; the reader counts what was written over (`lost()`).
* **Restart**: the loader clears the memory at every start. The co-processor writes `generation`, then `magic`. A reader that sees another
  generation, or `head` lower than `head` was before, starts again at packet 1. It never compares `head` with the packets taken: a
  packet can be taken after its number is written and before `head` is. Linux keeps nothing in the memory that must outlive a restart.
* **Wake-up**: `reactor::AsyncShmLink` waits on a UIO device whose event is the co-processor's message box word. No polling interval.
* **A7Z**: SRAM A2 at host `0x72000`, message box channel 2, UIO name `mbox-shmem`. RPMsg keeps channel 1 and can run at the same time.
* **To the co-processor**: `AsyncShmLink::send()` writes `to_remote`, `hal::FlightShm::receive()` reads it. The writer keeps no number of its own:
  each packet gets the number after `head`. So after a restart of either side the numbers go on where the ring stands, at 1 after the memory was
  cleared, whatever `generation` says (two starts can have the same one). If a packet was written while the memory was being cleared, its
  number is far from what the reader expects: a reader that finds nothing, and sees `head` more than a ring away from the last packet it
  took, goes on from `head` (`shm::Reader::rejoin()`). A reader that is ahead of `head` (it took a packet before `head` was written) stays where it is.
  Not covered: `head` 32 or less after a clear, which needs two starts of the co-processor within 32 packets. One Linux program at a time: `open()` locks the device and fails with `EBUSY` while another one has it.
  Linux does not wake the co-processor: it has to look by itself.
* **Not implemented yet**: a wake-up from Linux. `receive()` was not run on a board.
* **Refines**: `[SPEC-ARCH-01]`, `[SPEC-ARCH-08]`
* **Verified by**: `host-tests` (`sim/test_shm_link.cpp`), `sanitizer-gate`
* **Implementation Target**: `include/abstractx/shm_tlp_ring.hpp`, `targets/linux/include/abstractx/reactor/async_shm_link.hpp`, `targets/allwinner_e902/include/hal/flight_shm.hpp`

---

## 3. Directory Layout

```
targets/linux/
├── CMakeLists.txt              # Builds abstractx_target_linux (alias abstractx_target_host)
├── SPECIFICATION.md            # Authoritative SSOT target contract
├── include/
│   ├── abstractx/reactor/      # Standalone AbstractX Reactor Subsystem
│   │   ├── epoll_reactor.hpp   # Core zero-heap epoll demultiplexer
│   │   ├── async_socket.hpp    # Zero-heap UDP/TCP coroutine socket
│   │   ├── async_rpmsg.hpp     # Zero-copy Linux RPMsg-Lite character endpoint
│   │   └── async_uio.hpp       # FPGA UIO interrupt awaiter
│   ├── eventfd.hpp             # Lightweight C++20 EventFd wrapper
│   ├── epoll_reactor.hpp       # Backward compatibility wrapper
│   ├── spi_worker.hpp          # Dedicated SPI worker thread
│   ├── i2c_worker.hpp          # Dedicated I2C worker thread
│   └── gpio_gpiod.hpp          # libgpiod v2 edge detection wrapper
└── src/
    ├── hal_spi.cpp             # AsyncSpiDriver implementation
    ├── hal_i2c.cpp             # AsyncI2cDriver implementation
    ├── hal_uart.cpp            # AsyncUartDriver termios2 implementation
    ├── hal_gpio.cpp            # IGpio libgpiod v2 implementation
    ├── hal_timer.cpp           # ITimer monotonic timer implementation
    └── io_processor.cpp        # Linux epoll reactor event loop
```
