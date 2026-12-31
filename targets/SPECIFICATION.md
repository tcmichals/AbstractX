# AbstractX Targets: How They Work, What They Must Provide, and the I/O Packet Formats

This document says how a target works, for every target. The facts of one chip (pins, clocks,
interrupt numbers, memory) are in that target's own specification:

| Target | `ABSTRACTX_TARGET` | Directory | Its specification |
| :--- | :--- | :--- | :--- |
| Linux (boards, PC, SITL) | `host` | `targets/linux` | [`linux/SPECIFICATION.md`](linux/SPECIFICATION.md) |
| Allwinner T527 co-processor (E906) | `e906` | `targets/allwinner_e906` | [`allwinner_e906/SPECIFICATION.md`](allwinner_e906/SPECIFICATION.md) |
| Allwinner A733 co-processor (E902) | `e902` | `targets/allwinner_e902` | [`allwinner_e902/SPECIFICATION.md`](allwinner_e902/SPECIFICATION.md) |
| Pico 2 / Pico 2 W (RP2350) | `pico2w` | `targets/pico2w_rp2350` | [`pico2w_rp2350/SPECIFICATION.md`](pico2w_rp2350/SPECIFICATION.md) |
| Zynq-7020 (Linux and FPGA) | `zynq7000` | `targets/zynq7000` | [`[SPEC-ZYNQ-06]`](../hw/zynq7000/qmtech_zynq7020/SPECIFICATION.md) |
| ESP32-P4 | `esp32p4` | `targets/esp32p4` | [`esp32p4/SPECIFICATION.md`](esp32p4/SPECIFICATION.md): **a stub**, no program links for it |

Sections 1 and 2 are the design and its requirements. Section 3 describes the packets. A rule that already
has a requirement elsewhere is named here, not repeated: the runtime and its hosts are `[SPEC-ARCH-06]`,
`[SPEC-ARCH-15]` and `[SPEC-ARCH-16]`, the I/O engine is `[SPEC-ARCH-13]`, the bus drivers are `[SPEC-HAL-*]`,
all in [`docs/DESIGN_SPECIFICATION.md`](../docs/DESIGN_SPECIFICATION.md). If this text and one of those
disagree, the requirement is right.

---

## 1. How a Target Works

A target is the part of AbstractX that knows one chip. The application and the core contain no register
address, interrupt number or operating system call; they reach the chip only through the target.

![How an AbstractX target works](assets/specification-how-a-target-works.svg)

A target has three parts:

1. **Platform hooks**: plain functions named `platform_*()` that the core calls to start the chip, sleep, do
   per-pass work and send telemetry.
2. **Port drivers**: one object per bus controller, reached with `get_spi_port()`, `get_i2c_port()`,
   `get_uart_port()`, `get_timer_driver()` and `get_gpio_driver()`.
3. **The I/O processor**: a small back end (`IIoBackend`) that the core's `IoEngine` uses to run transfers
   that arrive as 64-byte packets or are started by an edge on a pin.

They are joined to the core at link time: the build compiles one target, and its functions are the
definitions of what `include/abstractx/hal/platform.hpp` declares. There is no registration and no table of targets.

### `[SPEC-TGT-01]` What Every Target Provides
* **Requirement (one target per build)**: `ABSTRACTX_TARGET` selects one directory in `targets/CMakeLists.txt`.
* **Requirement (specification)**: every target has a `SPECIFICATION.md` with its own requirements. The Zynq target's
  is in `hw/zynq7000/qmtech_zynq7020/`, because it is one design with the FPGA.
* **Requirement (shared code is compiled, not copied)**: a target that uses another target's source lists that file in its
  `CMakeLists.txt` (E902: the E906's, `[SPEC-E902-ARCH-01]`; Zynq: the Linux bus drivers).
* **Requirement (tags)**: every source file under `targets/` names the requirement it implements (`[SPEC-AUDIT-21]`).
* **Verified by**: `host-tests` (`tests/test_target_contract.py`)
* **Implementation Target**: `targets/CMakeLists.txt`

### `[SPEC-TGT-02]` The Functions a Target Defines
* **Requirement**: a target defines every function marked *required*. A missing one is a link error.
  One marked *optional* has a weak default in `src/`; a target defines it only when it has something better.

  | Function | | Called | What the target does |
  | :--- | :--- | :--- | :--- |
  | `platform_init()` | required | once, first thing in `init()` | clocks, console, cycle clock, link to the host |
  | `platform_idle_wait()` | required | by `run()` when nothing is ready | sleeps (`[SPEC-TGT-05]`) |
  | `platform_poll_network()` | required | once in every `step()` | short service work: driver deadlines, link to the host. Never waits |
  | `platform_launch_processing_domain()` | required | by the application, if at all | runs a function on the second core or a thread. With one core it calls the function directly |
  | `platform_send_telemetry()` | required | by the application and the trace sinks | sends bytes to the host, or drops them |
  | `platform_trace_transport()` | required | once in `init()` | gives buffers the tracer fills in place, or `nullptr` for none |
  | `get_spi_driver()`, `get_i2c_driver()`, `get_uart_driver()`, `get_timer_driver()`, `get_gpio_driver()` | required | any time | the default driver of each kind |
  | `get_target_io_processor()` | required | `init()` and every `step()` | the I/O processor (`[SPEC-TGT-06]`) |
  | `get_spi_port()`, `get_i2c_port()`, `get_uart_port()` | optional | any time | the controller with that number, `nullptr` if there is none. Default: only number 0 |
  | `platform_bind_io_rings()` | optional | once in `init()` | connects the packet rings to the link to the host |
  | `platform_default_imu_drdy_pin()` | optional | by the application | pin number of the IMU's data-ready line. Default: 20 |
  | `platform_runtime_stats()` | optional | status report | interrupt and error counters. Default: none |
  | `platform_event_buffers()` | optional | once in `init()` | memory for profiler and timeline. Default: a small timeline, no profiler |
  | `platform_profile_start()` | optional | once in `init()` | starts the sample timer. Default: no sampler |
  | `platform_trace_listening()` | optional | before trace is sent | false while no host reads. Default: true |
  | `platform_trace_writer()`, `platform_trace_writer_drain()` | optional | `init()`, `trace_finish()` | trace written by a second thread. Default: none (`[SPEC-TRACE-11]`) |

* **Requirement (this table is complete)**: it names every function `platform.hpp` declares; the test fails otherwise.
* **Not implemented yet**: the ESP32-P4 defines none of these functions except parts of its drivers.
* **Verified by**: `host-tests` (`tests/test_target_contract.py`: the table against the header, the weak defaults and every
  target's sources)
* **Implementation Target**: `include/abstractx/hal/platform.hpp`

### `[SPEC-TGT-03]` From Reset to the First Coroutine
* **Requirement (who calls `main()`)**: the application has an ordinary `main()` on every target. What runs before it:

  | Target | Before `main()` | `main()` runs on |
  | :--- | :--- | :--- |
  | Linux, Zynq | the operating system | the process's first thread |
  | E906, E902 | Linux remoteproc loads the image; `bsp/startup.S` sets the trap entry and caches, clears `.bss` | the co-processor |
  | Pico 2 W, Wi-Fi on | the Pico SDK calls the target's `__wrap_main()` on Core 0, which starts Core 1 and keeps Core 0 for Wi-Fi (`[SPEC-PICO-CORE-01]`) | Core 1 |
  | Pico, Wi-Fi off | the Pico SDK | Core 0 |

* **Requirement (order in `init()`)**: `abstractx::init()` calls the target in this order, and a target may rely on it:
  1. `platform_init()`;
  2. the trace output: `platform_trace_writer()` if the application asked for a thread, else `platform_trace_transport()`;
  3. `platform_event_buffers()`, then `platform_profile_start()`;
  4. `platform_bind_io_rings()`;
  5. the I/O processor: `init()` with the application's channels, or `start()` when it gave none.
* **Requirement**: interrupts of a driver are enabled on the core that calls its `init`. So `abstractx::init()`, every driver's
  `init` and `step()` run on the same core.
* **Verified by**: `host-tests` (`tests/test_target_contract.py`: the order in `src/runtime.cpp`)
* **Implementation Target**: `src/runtime.cpp`

```mermaid
sequenceDiagram
    participant B as Boot code or OS
    participant M as main()
    participant C as Core (src/runtime.cpp)
    participant T as Target
    B->>M: call
    M->>C: init(config)
    C->>T: platform_init()
    C->>T: platform_trace_writer() or platform_trace_transport()
    C->>T: platform_event_buffers(), platform_profile_start()
    C->>T: platform_bind_io_rings()
    C->>T: get_target_io_processor().init(channels) or start()
    M->>C: spawn(task) or run(task)
    Note over C: the task runs at once, up to its first co_await that has to wait
```

### `[SPEC-TGT-04]` One Pass of the Loop
* **Requirement**: `step()` does these things in this order, and returns when to call it again (`[SPEC-ARCH-15]`):

  | | Work | Target code that runs |
  | :--- | :--- | :--- |
  | 1 | sleeps that are due are posted | timer driver, `service_due_us()` |
  | 2 | ready coroutines are resumed | none |
  | 3 | the I/O processor takes new packets, retries reads that had to wait | `get_target_io_processor().step(0)` |
  | 4 | service work | `platform_poll_network()` |
  | 5 | trace and status report are sent, if there is something | trace transport |
  | 6 | finished tasks are removed | none |
  | 7 | the next deadline is worked out | timer driver, `service_due_us()` |

* **Requirement**: target code called from `step()` never waits for hardware. What is not finished stays pending until an
  interrupt or a later pass.
* **Verified by**: `host-tests` (`tests/test_target_contract.py`: the order in `src/runtime.cpp`; `sim/test_host_drive.cpp`: the return value)
* **Implementation Target**: `src/runtime.cpp`

### `[SPEC-TGT-05]` Sleep and Wake
* **Requirement (order)**: whoever has a result stores it first, then posts the coroutine (or pushes the packet), then wakes the loop.
* **Requirement (no lost wake-up)**: work that is posted between the loop's last look and its sleep ends that sleep at once. How:

  | Target | Sleeps with | Why a wake-up is not lost |
  | :--- | :--- | :--- |
  | E906, E902 | `wfi`, after arming the core timer for the next status report | looks again with interrupts masked; an interrupt after that look is taken on the `wfi` and returns past it (`[SPEC-E906-IRQ-01]`, `[SPEC-E906-IRQ-04]`) |
  | Pico 2 / 2 W | `wfe` | an interrupt, and the `__sev()` in the wake hook of every post, set the event that makes the next `wfe` return (`[SPEC-PICO-CORE-01]`) |
  | Linux, Zynq with `run()` | at most 100 us at a time | the loop looks again after 100 us. For simple programs and tests only |
  | Linux with a host | `hosts/posix` (`ppoll`) or `hosts/asio`, until `step()`'s deadline | the wake hook writes an eventfd, or posts to Asio |
  | FreeRTOS | `hosts/freertos`, until `step()`'s deadline | the wake hook notifies the task; the kernel owns the timer (`[SPEC-E906-RTOS-03]`) |

* **Refines**: `[SPEC-ARCH-06]`, `[SPEC-ARCH-15]`
* **Verified by**: `host-tests` (`sim/test_hosted_idle_wait.cpp`, `sim/test_wake_on_enqueue.cpp`), `hal-concurrency-audit`,
  `e906-disassembly-check`, `board-bringup` (Pico: not measured)
* **Implementation Target**: `targets/linux/src/hal_platform.cpp`, `targets/allwinner_e906/src/platform.cpp`, `targets/pico2w_rp2350/src/hal_platform.cpp`, `targets/zynq7000/src/hal_platform.cpp`

### `[SPEC-TGT-06]` Two Ways to the Hardware
* **Way 1, a port driver**: a coroutine does `co_await` on an SPI, I2C or UART driver. This is the normal way.
  1. The awaiter fills a request that points at buffers in its own frame and gives it to the driver (`submit_request()`).
  2. If the bus is free the driver starts the hardware, else the request waits in the driver's queue. The coroutine is suspended.
  3. The interrupt (Linux: the bus's worker thread) calls `push_completion_from_isr()`: the result goes into the request's own
     slot and the coroutine is posted. Then the driver starts the next request.
  4. The next `step()` resumes the coroutine, which returns the result.
* **Way 2, the I/O processor**: a 64-byte packet in the egress ring asks for a transfer, or an edge on a pin starts one that was
  configured before (`AutoChannelConfig`). The core's `IoEngine` decodes and checks; the target's `IIoBackend` only starts the transfer.
  The result is a packet in the ingress ring, stamped with the time of the edge. Use it when another processor asks for the
  transfer, or when the read must start without waiting for a coroutine.
* **Requirement**: an interrupt handler or worker thread never resumes a coroutine, on either way.
* **Requirement**: every request completes exactly once, also when it fails or is refused.
* **Requirement**: while an edge-started channel is on, packets for the same bus are refused with `ASP_STATUS_BUS_LOCKED` (`0x05`).
* **Requirement (Zynq)**: the FPGA decodes the packets. `Zynq7000IoProcessor` only moves them between the rings and the FPGA (`[SPEC-ARCH-13]` 6).
* **Refines**: `[SPEC-ARCH-13]`, `[SPEC-HAL-01]`
* **Verified by**: `host-tests` (`sim/test_io_engine.cpp`, `sim/test_linux_hal_completion.cpp`), `coro-contract-lint`
* **Implementation Target**: `include/abstractx/hal/async_driver.hpp`, `include/abstractx/hal/io_engine.hpp`

```mermaid
sequenceDiagram
    participant C as Coroutine
    participant D as Port driver
    participant H as DMA, interrupt or worker
    participant Q as Dispatcher
    participant S as step()
    C->>D: co_await transfer: submit_request()
    D->>H: start, or queue if the bus is busy
    Note over C: suspended; its buffers stay in its frame
    H->>D: finished
    D->>Q: write result slot, post coroutine, wake
    D->>H: start the next request
    S->>Q: process()
    Q->>C: resume with its own result
```

```mermaid
sequenceDiagram
    participant P as Data-ready pin
    participant E as IoEngine (core)
    participant B as IIoBackend (target)
    participant R as Ingress ring
    participant C as Consumer
    P->>E: edge interrupt: on_trigger(pin, time)
    E->>B: start_transfer()
    B-->>E: done, from the completion interrupt
    E->>E: build packet with the edge's time, free the channel
    E->>R: push packet
    E->>B: notify_host()
    C->>R: takes the packet in its next step
```

### 1.1 How I/O Offload Applies to Each Target

The rule is `[SPEC-ARCH-14]`: the processor next to the bus runs the transfer, and Linux sees results. This section
says what that means on each chip. "Offloaded" has two levels, and a target has one or both:

* **From the coroutine to hardware** (every target): DMA, an interrupt handler or a worker thread moves the bytes while other
  coroutines run. This is way 1 of `[SPEC-TGT-06]`.
* **From Linux to another processor** (Allwinner, Zynq): the co-processor or the FPGA owns the bus. Linux sends packets and
  receives packets. This is way 2.

### `[SPEC-TGT-07]` Who Owns the Buses on Each Target
* **Requirement**: each bus has one owner, and only the owner's code touches its registers:

  | Target | Bus owner | Moves the bytes | Application's coroutines run on | How results reach them |
  | :--- | :--- | :--- | :--- | :--- |
  | Pico 2 / 2 W | the core that runs AbstractX | DMA (SPI), interrupts (I2C, UART) | the same core | result slot, or ingress ring in RAM |
  | E906, application on the co-processor | E906 | DMA (SPI1), interrupts | E906 | result slot, or ingress ring in RAM |
  | E906, application on Linux | E906 with the generic firmware (`[SPEC-ARCH-18]`) | the same | Linux | RPMsg endpoint 1024, up to 7 packets per message (`[SPEC-E906-IPC-04]`) |
  | E902, application on the co-processor | E902 | interrupts; no SPI DMA | E902 | result slot, or ingress ring in RAM |
  | E902, application on Linux | E902 | the same | Linux | shared memory ring (`[SPEC-SHM-01]`) or RPMsg (`[SPEC-E902-IPC-01]`) |
  | Zynq | FPGA | the FPGA's DMA | Linux on the ARM cores | UIO interrupt, then the ring (`[SPEC-ZYNQ-06]`, `[SPEC-ZYNQ-07]`) |
  | Linux alone | the Linux kernel | worker threads that call `spidev` and `i2c-dev` | Linux | result slot, or ingress ring |
  | ESP32-P4 | planned: one core for I/O | planned: GDMA | planned: the other core | not implemented |

* **Requirement**: *Linux alone* offloads nothing from Linux. It is for a PC, SITL and comparison (`[SPEC-ARCH-14]`, exceptions), and for a
  board without a co-processor.
* **Requirement (Allwinner)**: no Linux driver is bound to a controller the co-processor owns. On the A5E the overlay
  `cubie_a5e_e906_overlay.dtso` gives SPI1, I2C1, UART3 and UART4 the compatible string `generic-uio`: Linux sets their pins,
  clocks and resets at boot and attaches no SPI, I2C or serial driver. On the A7Z the remoteproc node of its overlay holds
  pins, clocks and resets while the firmware runs (`allwinner_e902/SPECIFICATION.md`).
* **Requirement (Pico 2 W)**: Core 0 owns only the radio. No bus request or completion crosses the cores (`[SPEC-ARCH-05]`).
* **Not implemented yet**: the ESP32-P4 row. `TriggerMode::Timer` on every target (now refused in `init_channel()` so misconfigured channels fail explicitly instead of doing nothing).
* **Refines**: `[SPEC-ARCH-14]`
* **Verified by**: `board-bringup`, `e906-board-selftest`, `host-tests` (`sim/test_io_engine.cpp`)
* **Implementation Target**: `targets/pico2w_rp2350/src/io_processor.cpp`, `targets/allwinner_e906/src/io_processor.cpp`, `targets/allwinner_e902/src/io_processor.cpp`, `targets/zynq7000/src/io_processor.cpp`, `targets/linux/src/io_processor.cpp`

One sample on an Allwinner board with the application on Linux:

```mermaid
sequenceDiagram
    participant I as IMU
    participant F as Co-processor: IoEngine and back end
    participant M as RPMsg or shared memory
    participant L as Linux: step()
    participant C as Linux coroutine
    I->>F: data-ready edge
    F->>I: SPI read
    I-->>F: bytes; completion interrupt
    F->>M: 64-byte packet with the edge's time
    M->>L: interrupt; the host calls step()
    L->>C: resume with the packet
    Note over I,F: Linux is not involved up to here
```

### 1.2 Adding a Target
1. Write `targets/<name>/SPECIFICATION.md` first: chip, memory, pins, interrupt lines, which core runs what, how it sleeps and wakes.
2. Put the controller facts in `include/hal/ports.hpp` (`[SPEC-HAL-15]`).
3. Define the required functions of `[SPEC-TGT-02]`. Start with `platform_init()`, `platform_idle_wait()` and the timer;
   a program that only sleeps and prints then runs.
4. Write the bus drivers on `AsyncDriverBase` (`[SPEC-HAL-01]`). A driver that is not written refuses with `NotSupported`; it never reports `Ok`.
5. Write an `IIoBackend` and return an `IoEngine` on it from `get_target_io_processor()`.
6. Add the directory to `targets/CMakeLists.txt` and to `tests/test_target_contract.py`.
7. Tag every file with the requirement it implements.

---

## 2. The I/O Processor

### 2.1 The Back End of Each Target
The message loop is one core class, `IoEngine` (`include/abstractx/hal/io_engine.hpp`, `[SPEC-ARCH-13]`). A target's
`src/io_processor.cpp` gives it a back end:

| Target | Back end | Transfers | Edge | Tells the consumer by |
| :--- | :--- | :--- | :--- | :--- |
| Linux | `LinuxIoBackend` | SPI and I2C worker threads | gpiod event, on the bus's worker thread (`[SPEC-LINUX-GPIO-01]`) | eventfd and `wake()` |
| E906 | `E906IoBackend` | SPI1 by DMA, I2C by interrupt | PI8 (`[SPEC-E906-IRQ-07]`) | message box channel 0 |
| E902 | `E902IoBackend` | SPI and I2C by interrupt | PM3 (`[SPEC-E902-IRQ-02]`) | nothing needed: same core |
| Pico 2 / 2 W | `PicoIoBackend` | SPI1 by DMA, I2C by interrupt | GPIO interrupt (`[SPEC-PICO-HAL-02]`) | nothing needed: same core |
| Zynq | none (`Zynq7000IoProcessor`) | in the FPGA | in the FPGA | UIO interrupt |

**Known gaps**: `TriggerMode::Timer` exists in the configuration and is refused by `init_channel()` on Linux, E906, E902, and Pico 2 W until hardware timer triggers are implemented. The GPIO packets of
section 3.1 are refused on the E906 (`[SPEC-E906-HAL-04]`) and the E902.

### 2.2 Reads Started by an Edge (Auto Channels)
An auto channel (`AutoChannelConfig`) reads a sensor without a request from the application. It is off after `init()`.

1. **Set up**: with the channel off, the application identifies and configures the sensor with ordinary transfers.
2. **On**: `Tlp64::make_hw_fusion_control(channel, true)`, or `set_auto_mode()`. The bus now belongs to the channel; other packets for it get
   `ASP_STATUS_BUS_LOCKED` (`0x05`).
3. **Each edge**: the interrupt handler stores the time and starts the transfer. The completion becomes one `DMA_Stream` packet
   that carries the time of the edge. An edge that arrives while a transfer runs is counted, not queued.
4. **Off**: the same control packet with `false`. The bus is free again.

Requirements: `[SPEC-ARCH-13]`. Edge latency is measured per target, in its own specification; no number is promised here.

### 2.3 No Waiting in a Driver
A driver never spins on a status bit and never sleeps. A transfer ends with an interrupt, a DMA completion or, on Linux, a worker
thread; a wait is `co_await timer.sleep_ms_async(...)`. A bounded wait of a few microseconds in bring-up or bus recovery is
measured against the hardware timer. Requirements: `[SPEC-HAL-01]`, `[SPEC-E906-HAL-01]`; checked by `hal-concurrency-audit`.

---

## 3. Peripheral TLP Protocol & Wire API

> [!NOTE]
> **The Core Purpose of TLP: Messages for TX, RX, and IOCTL**
> In AbstractX, 64-byte Transaction Layer Packets (`Tlp64`) are used strictly for **three categories of runtime messages**:
> 1. **TX Messages**: Egress data streams dispatched from the Application Coroutine Domain to physical hardware (e.g. UART serial packets, SPI TX packet bursts, DShot motor commands).
> 2. **RX Messages**: Ingress data streams delivered from physical hardware to the Application Coroutine Domain (e.g. autonomous 8 kHz IMU `DMA_Stream`, UBX GPS navigation fixes, UART RX stream chunks).
> 3. **IOCTL Messages**: Input/Output Control commands issued dynamically to configure, control, or query peripheral status at runtime across execution domains (e.g. dynamic baud rate reconfiguration, changing IMU gyro/accel full-scale ranges, arming/disarming auto-DMA, flushing serial buffers). Every IOCTL is split-transaction and correlated via `Tag` with a `Cpl` (Status ACK) or `CplD` (Response Data) return packet.

AbstractX bridges application coroutines to hardware peripherals via **PCIe-like 64-Byte Transaction Layer Packets (`asp_tlp64`)**. Every header field and register value is
**little-endian**; sensor data keeps the byte order of the sensor (`[SPEC-TLP-01]`).

### Universal 64-Byte TLP Container Layout
```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|     Type      |     Flags     |      Tag      |    Channel    | DW0 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                     Target Address (32-bit)                   | DW1 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|       Length (in DW)          |       Sequence Number         | DW2 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                Hardware Timestamp, low 32 bits                | DW3 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                Hardware Timestamp, high 32 bits               | DW4 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               | DW5..DW14
|                  Data Payload (40 Bytes)                      | (Payload)
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    Packet CRC32 / Checksum                    | DW15 (Footer)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

---

### 3.1 `hal_pio` (Programmable Pin I/O & Interrupt Engine)
* **Virtual Address Base**: `0x40000800` (`ASP_ADDR_GPIO_BASE`)
* **Channel**: `0x08` (`ASP_CHANNEL_GPIO_BRIDGE` / `Channel::GpioBridge`)
* **Targets**: refused on the E906 and E902 (`[SPEC-E906-HAL-04]`). On the Pico 2 W the radio's pins are refused.
* **Purpose**: Allows the application/coroutine domain to configure any pin as **Output**, **Input**, or **Hardware Interrupt (ISR)**, and perform atomic **Set**, **Xor** (Toggle), and **Clear** operations over 64-byte TLP messages.

#### 3.1.1 PIO Virtual Register Map:
| Offset | Register Name | Type | Command | Description |
|---|---|---|---|---|
| `0x00` | `ASP_GPIO_REG_CONFIG` | `MemWr` | `ASP_GPIO_CMD_CONFIG` (0x01) | Configures pin direction & pull:<br>`pin`: Pin number (0..63)<br>`mode`: `0=Input`, `1=Output`, `2=Alternate`, `3=Analog`<br>`pull_edge`: `0=None`, `1=PullUp`, `2=PullDown` |
| `0x04` | `ASP_GPIO_REG_WRITE`  | `MemWr` | `ASP_GPIO_CMD_WRITE` (0x02)  | Direct pin output write:<br>`pin`: Pin number<br>`value`: `0=Low`, `1=High` |
| `0x08` | `ASP_GPIO_REG_SET`    | `MemWr` | `ASP_GPIO_CMD_SET` (0x03)    | **Atomic Bit SET (Drive HIGH)**:<br>`pin`: Target pin index<br>`mask`: Optional 32-bit pin bitmask for single-cycle atomic port set |
| `0x0C` | `ASP_GPIO_REG_CLR`    | `MemWr` | `ASP_GPIO_CMD_CLR` (0x04)    | **Atomic Bit CLEAR (Drive LOW)**:<br>`pin`: Target pin index<br>`mask`: Optional 32-bit pin bitmask for single-cycle atomic port clear |
| `0x10` | `ASP_GPIO_REG_XOR`    | `MemWr` | `ASP_GPIO_CMD_XOR` (0x05)    | **Atomic Bit XOR (Toggle Output)**:<br>`pin`: Target pin index<br>`mask`: Optional 32-bit pin bitmask for single-cycle atomic port invert |
| `0x14` | `ASP_GPIO_REG_READ`   | `MemRd` | `ASP_GPIO_CMD_READ` (0x06)   | Synchronous/Asynchronous pin read:<br>Returns `Cpl` with `level=0/1`, full `mask_state`, and 64-bit nanosecond timestamp |
| `0x18` | `ASP_GPIO_REG_IRQ_CFG`| `MemWr` | `ASP_GPIO_CMD_IRQ_ATTACH` (0x07)| **Edge ISR Trigger Attach**:<br>`pin`: Target interrupt pin<br>`pull_edge`: `1=Positive/Rising`, `2=Negative/Falling`, `3=Both Edges` |
| `0x1C` | `ASP_GPIO_REG_IRQ_STATUS`| `MemRd/Wr` | `0x08` | Read pending IRQ status or acknowledge edge event |

#### 3.1.2 64-Byte GPIO TLP Wire Layouts:

##### GPIO Request Payload (`asp_tlp_gpio_req_header_t`):
```
Byte 0      : uint8_t  cmd        (1=CONFIG, 2=WRITE, 3=SET, 4=CLR, 5=XOR, 6=READ, 7=IRQ_ATTACH)
Byte 1      : uint8_t  pin        (Physical pin index 0..63)
Byte 2      : uint8_t  mode       (0=Input, 1=Output)
Byte 3      : uint8_t  pull_edge  (0=None, 1=PullUp/PosEdge, 2=PullDown/NegEdge, 3=Both)
Bytes 4..7  : uint32_t mask       (32-bit pin bitmask for multi-pin atomic Set/Clear/Xor)
Bytes 8..11 : uint32_t value      (Level / initial state)
Bytes 12..43: Reserved / padding
```

##### GPIO Completion Payload (`asp_tlp_gpio_cpl_header_t`):
```
Byte 0      : uint8_t  status         (0=Ok, non-zero=Error)
Byte 1      : uint8_t  pin            (Physical pin index)
Byte 2      : uint8_t  level          (Current pin level: 0=Low, 1=High)
Byte 3      : uint8_t  edge_detected  (0=None, 1=Positive/Rising, 2=Negative/Falling)
Bytes 4..7  : uint32_t mask_state     (32-bit port level snapshot)
Bytes 8..15 : uint64_t timestamp_ns   (64-bit nanosecond hardware timestamp)
Bytes 16..43: Reserved / padding
```

#### 3.1.3 Asynchronous Ingress Pin Interrupt Event TLP (`DMA_Stream` / `CH_EVENT`):
When a configured GPIO edge ISR (Positive, Negative, or Both) fires on hardware:
1. **Top-Half ISR Latches Timestamp**: The physical ISR (the `hal::gpio_irq` CLIC line-100 handler on E906, `gpio_set_irq_enabled_with_callback()` on RP2350) reads the hardware monotonic timer (`time_us_64() * 1000ULL` on RP2350; `mtime` via `hal::Timer::get_time_ns()` on E906, plus `mcycle` for the stage counters of [SPEC-E906-HAL-05]) at the microsecond/nanosecond edge transition.
2. **Generates Event TLP**: Constructs a 64-byte event TLP:
   - `Type`: `0x02` (`MemWrite` / `StreamTx`) or `0x10` (`DMA_Stream`)
   - `Channel`: `0x08` (`ASP_CHANNEL_GPIO_BRIDGE`)
   - `Target Address`: `0x4000081C` (`ASP_GPIO_REG_IRQ_STATUS`)
   - `Timestamp`: Latched 64-bit nanosecond timestamp
   - `Payload`: Populated with `asp_tlp_gpio_cpl_header_t` (`pin`, `level`, `edge_detected=1/2`, `timestamp_ns`).
3. **Pushes to Ring Buffer & Rings Doorbell**: Pushes directly into `ingress_rx_ring` and wakes the consumer (`notify_host()`, section 2.1).
4. **Zero Polling & Zero Coroutine Invocation**: The top-half ISR **never calls `.resume()`** and never executes a busy loop. It halts or exits immediately, allowing idle cores to enter `wfe` or `wfi`.

---

### 3.2 `hal_spi` (High-Speed Full-Duplex / Half-Duplex Packet Engine)
* **Channel**: `0x06` (`ASP_CHANNEL_SPI_BRIDGE`). The engine also takes any packet whose address is in the window below, so the
  `make_spi_*` helpers, which send on `0x01` (`Channel::Control`), work too; the completion comes back on the channel of the request.
* **Virtual Address Base**: `0x40000180` (`PCIE_BAR_SPI_BASE`)
* **Standard Alignment**: Aligned directly with **INAV `spiTransfer()`** and Linux **`struct spi_ioc_transfer`**.
* **Supported Modes**:
  1. **Full-Duplex Packet Transfer**: Simultaneously transmits `tx_data` while capturing `rx_data` into the TLP payload.
  2. **Half-Duplex Write Burst**: Transmits `tx_data` (e.g. sensor register configuration) with no read bytes.
  3. **Half-Duplex Read Burst**: Transmits dummy bytes while capturing `rx_data` (e.g. multi-byte IMU burst read).

#### SPI Protocol Operation Flags (DW0 `Flags`):
* `0x01` (`ASP_SPI_FLAG_AUTO_CS`): Assert Chip Select before packet, deassert immediately after transfer.
* `0x02` (`ASP_SPI_FLAG_HOLD_CS`): Keep Chip Select asserted for multi-packet chains (> 36 bytes).
* `0x04` (`ASP_SPI_FLAG_FULL_DUPLEX`): Full-duplex simultaneous TX/RX.
* `0x08` (`ASP_SPI_FLAG_DUAL_SPI`): Dual-SPI mode (2 bits per clock).
* `0x10` (`ASP_SPI_FLAG_MANUAL_CS`): Manual CS handling via GPIO.

#### Dynamic Clock Speed IOCTL (`REG_SPI_CFG = 0x40000180`):
Many sensors (e.g. ICM-42688-P, MPU6000, Flash memory) must initialize at slow clock speeds ($\le 1\ \text{MHz}$) before switching to maximum speed (10–24 MHz) for flight:
* `Type`: `0x02` (`MemWr`)
* `Target Address`: `0x40000180` (`REG_SPI_CFG`)
* `Payload[0..3]`: Target frequency in Hz (32-bit uint, e.g. `20'000'000`)
* `Payload[4]`: SPI Mode (0..3)
* I/O Processor calls `hal_spi.set_frequency(frequency_hz)` and returns `Cpl` ACK.

#### Detailed 64-Byte SPI Request Packet Layout (`MemWr` / `MemRd`):
```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  Type (0x02)  |   Flags (CS)  |      Tag      |Channel (0x06) | DW0 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|          Target Address = 0x40000188 (REG_SPI_XFER)           | DW1 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|       Length (in DW)          |       Sequence Number         | DW2 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                 Hardware Timestamp (64-bit)                   | DW3..DW4
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|    Bus ID     |    CS Pin     |    TX Len     |    RX Len     | DW5 (SPI Req Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               | DW6..DW14
|            TX Data Payload (up to 36 Bytes)                   | (Payload Bytes 4..39)
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    Packet CRC32 / Checksum                    | DW15 (Footer)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

#### Detailed 64-Byte SPI Completion Packet Layout (`CplD` / `Cpl`):
```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  Type (0x03)  |  Status Error |      Tag      |Channel (0x06) | DW0 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|          Target Address = 0x40000188 (REG_SPI_XFER)           | DW1 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|       Length (in DW)          |       Sequence Number         | DW2 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|         Nanosecond Hardware Completion Timestamp (64-bit)     | DW3..DW4
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|    Status     |  Transferred  |       Bus Duration (µs)       | DW5 (SPI Cpl Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               | DW6..DW14
|          RX Data Payload (up to 36 Received Bytes)            | (Payload Bytes 4..39)
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    Packet CRC32 / Checksum                    | DW15 (Footer)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

#### SPI HAL Callback Lifecycle:
1. `ioProcessor` pops `Tlp64` request from `g_tx_ring`, decodes `bus_id`, `cs_pin`, `tx_data`, `rx_len`.
2. `ioProcessor` constructs `SpiRequest` and sets the unified `callback` delegate.
3. Concrete HAL executes transfer via hardware DMA (Channel TX + Channel RX).
4. On DMA interrupt, HAL calls `push_completion_from_isr(req, result)` (`notify_completion(result)`).
5. The callback builds `Tlp64::make_spi_cpl(...)` with received bytes and duration, pushes to `g_rx_ring`, and calls `notify_host()`.

---

### 3.3 `hal_i2c` (Repeated-Start & Register Packet Engine)
* **Channel**: `0x07` (`ASP_CHANNEL_I2C_BRIDGE`), or the address window, as for SPI.
* **Virtual Address Base**: `0x40000380` (`PCIE_BAR_I2C_BASE`)
* **Standard Alignment**: Aligned with **INAV `busWriteRegister` / `busReadRegisterBuffer`** and Linux **`i2c_rdwr_ioctl_data`**.

#### I2C Protocol Operation Flags (DW0 `Flags`):
* `0x01` (`ASP_I2C_FLAG_USE_REG`): Sub-address register offset is present.
* `0x02` (`ASP_I2C_FLAG_REPEATED_START`): Combined write-then-read without releasing bus (standard sensor read).
* `0x04` (`ASP_I2C_FLAG_HOLD_BUS`): Do not emit STOP condition at packet completion.
* `0x08` (`ASP_I2C_FLAG_10BIT`): 10-bit slave address mode.
* `0x10` (`ASP_I2C_FLAG_16BIT_REG`): 16-bit register offset mode.

#### Dynamic Clock Speed IOCTL (`REG_I2C_CFG = 0x40000380`):
* `Type`: `0x02` (`MemWr`)
* `Target Address`: `0x40000380` (`REG_I2C_CFG`)
* `Payload[0..3]`: Target frequency in Hz (`100'000`, `400'000`, `1'000'000`)
* `Payload[4]`: Speed mode enum (0=100k, 1=400k, 2=1M)
* I/O Processor calls `hal_i2c.set_frequency(frequency_hz)` and returns `Cpl` ACK.

#### Detailed 64-Byte I2C Request Packet Layout (`MemRd` / `MemWr`):
```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  Type (0x01)  |  Flags (R-St) |      Tag      |Channel (0x07) | DW0 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|          Target Address = 0x40000388 (REG_I2C_XFER)           | DW1 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|       Length (in DW)          |       Sequence Number         | DW2 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                 Hardware Timestamp (64-bit)                   | DW3..DW4
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|    Bus ID     |  Slave Addr   |  Reg Offset   |   Sub-Flags   | DW5 (I2C Req Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|    TX Len     |    RX Len     |            Reserved           | DW6 (Lengths)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               | DW7..DW14
|          TX Data Payload (up to 32 Bytes for Writes)          | (Payload Bytes 8..39)
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    Packet CRC32 / Checksum                    | DW15 (Footer)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

#### Detailed 64-Byte I2C Completion Packet Layout (`CplD` / `Cpl`):
```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  Type (0x03)  |  Status Error |      Tag      |Channel (0x07) | DW0 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|          Target Address = 0x40000388 (REG_I2C_XFER)           | DW1 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|       Length (in DW)          |       Sequence Number         | DW2 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|         Nanosecond Hardware Completion Timestamp (64-bit)     | DW3..DW4
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|    Status     |  Transferred  |       Bus Duration (µs)       | DW5 (I2C Cpl Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               | DW6..DW14
|          RX Data Payload (up to 36 Received Bytes)            | (Payload Bytes 4..39)
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    Packet CRC32 / Checksum                    | DW15 (Footer)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

#### I2C Operations & HAL Callback Flow:
1. **Combined Write-then-Read (Repeated Start)**:
   - Request: `Type = 0x01` (`MemRd`), `Flags = USE_REG | REPEATED_START`.
   - `ioProcessor` configures `I2cRequest`: sets `slave_addr`, `register_offset`, `repeated_start = true`, `rx_len`.
   - Hardware sequence: `START` $\rightarrow$ Slave Addr (W) $\rightarrow$ Reg Offset $\rightarrow$ `REPEATED START` $\rightarrow$ Slave Addr (R) $\rightarrow$ Read $N$ bytes $\rightarrow$ `STOP`.
   - When RX DMA or ISR completes, HAL calls `req.callback(result)` (via `notify_rx_completion(result)`).
   - Callback constructs `Tlp64::make_i2c_cpl(tag, status, rx_data, duration_us)`, pushes to `g_rx_ring`, and triggers doorbell.
2. **Write Register Burst**:
   - Request: `Type = 0x02` (`MemWr`), `Flags = USE_REG`.
   - Hardware sequence: `START` $\rightarrow$ Slave Addr (W) $\rightarrow$ Reg Offset $\rightarrow$ Write Payload bytes $\rightarrow$ `STOP`.
   - When TX completes, HAL calls `req.callback(result)` (via `notify_tx_completion(result)`).
   - Callback constructs `Tlp64` completion status ACK, pushes to `g_rx_ring`, and triggers doorbell.
3. **Error Handling & NACKs**:
   - If slave fails to acknowledge address or data, HAL immediately reports `I2cStatus::NackAddress` or `I2cStatus::NackData` via the callback.
   - The completion TLP sets `Flags = 1` and `cpl_header()->status = NackAddress`, allowing the coroutine to detect and recover from hardware errors.

---

### 3.4 `hal_uart` (Serial Streaming & ESC Tunnel Engine)
* **Virtual Address Base**: `0x40000500` (`PCIE_BAR_SERIAL_BASE`)
* **Flush Policy**: Dual-trigger flush policy:
  1. **Full Buffer Trigger**: Emits TLP immediately when 40 bytes accumulate in RX FIFO.
  2. **2-Character Idle Timeout Trigger**: Emits accumulated bytes when RX line is idle for 2 character times (~173 µs @ 115,200 baud).

#### Dynamic Baud Rate IOCTL (`REG_UART_CFG = 0x40000500`):
Devices like GPS or companion radios boot at default rates (9,600 or 115,200 baud) and must switch to high rates (921,600 baud) during active flight:
* `Type`: `0x02` (`MemWr`)
* `Target Address`: `0x40000500` (`REG_UART_CFG`)
* `Payload[0..3]`: Target baud rate (32-bit uint, e.g. `921'600`)
* `Payload[4]`: Parity (0=None, 1=Even, 2=Odd)
* `Payload[5]`: Stop bits (1 or 2)
* I/O Processor calls `hal_uart.set_baud_rate(baud_rate)` and returns `Cpl` ACK.

#### Asynchronous Ingress Serial Stream (`DMA_Stream`):
* `Type`: `0x10` (`DMA_Stream`)
* `Channel`: `0x05` (`CH_SERIAL_TUNNEL`)
* `Length DW`: Ceiling(received bytes / 4)
* `Timestamp`: Nanosecond timestamp of the last received character
* `Payload (DW5..DW14)`: Received serial bytes (zero-padded to 40 bytes)

---

### 3.5 Stream-Like TX/RX Protocol & Source Return Routing

For high-throughput continuous streams (UART serial, SPI packet streams, telemetry streaming, multi-axis motor commands), AbstractX provides a **Stream-Like TX/RX API** with deterministic **Source Return Routing**:

```mermaid
sequenceDiagram
    autonumber
    participant AppCoro as Application Coroutine (Source)
    participant Engine as CoroutineIoEngine (Router)
    participant RingTx as Request Ring (g_tx_ring)
    participant IoProc as I/O processor (target)
    participant RingRx as Completion Ring (g_rx_ring)

    Note over AppCoro,IoProc: 1. Stream TX / Request (Tagged to Source)
    AppCoro->>Engine: stream_write(Channel, Tag, Data)
    Engine->>RingTx: push(Tlp64[Channel=0x05, Tag=12, Seq=101])
    RingTx->>IoProc: pop(Tlp64)
    
    Note over IoProc: 2. Physical Bus Transfer (UART / SPI)
    IoProc->>IoProc: Transmits bytes over hardware peripheral

    Note over IoProc,AppCoro: 3. Return Routing Back to Source
    IoProc->>RingRx: push(CplD[Channel=0x05, Tag=12, Seq=101, Status=OK])
    RingRx->>Engine: pop(CplD)
    Engine->>Engine: O(1) Match: pending_requests_[Tag=12]
    Engine->>AppCoro: post to the Dispatcher; step() resumes it
```

#### A. Source Routing Mechanism (How the TLP Returns to the Originator)
1. **Channel Identification (`Channel` in DW0)**:
   - Identifies the logical stream plane or destination subsystem (e.g. `0x02` Telemetry, `0x05` Serial Tunnel, `0x06` SPI Packet).
   - Autonomous ingress streams (`Type = 0x10 DMA_Stream`) are matched directly to registered channel awaiters (`stream_awaiters_[channel]`) in $O(1)$ time.
2. **Tag Correlation (`Tag` in DW0)**:
   - For any transaction expecting a response, acknowledgement, or returned RX buffer, the source allocates a non-zero tag (`1..255`) via `allocate_tag()`.
   - The I/O Processor **MUST preserve and copy the exact `Tag`, `Channel`, and `Sequence`** into the return packet (`Type = 0x03 CplD` or `Type = 0x04 Cpl`).
   - When the completion arrives in the ingress ring, the Router looks up `pending_requests_[tag]` in $O(1)$ (array lookup), writes the result to the awaiter's frame storage, and posts the source coroutine; `step()` resumes it.
   - **Zero Thread Hopping**: The I/O processor never calls `.resume()`. The return routing is purely lock-free and resolved on the main reactor thread.

#### B. Stream-Like C++ API Usage

```cpp
// 1. Continuous Stream Ingress (RX Stream)
Task<void> serial_rx_stream_task(CoroutineIoEngine& io) {
    while (true) {
        // Awaits next incoming serial packet routed to Channel::EscSerial
        Tlp64 packet = co_await io.async_await_stream(Channel::EscSerial);
        process_incoming_bytes(packet.payload(), packet.length_bytes());
    }
}

// 2. Stream Egress with Tagged Completion / Credit (TX Stream)
Task<bool> serial_tx_stream_task(CoroutineIoEngine& io, std::span<const uint8_t> data) {
    // Splits large buffer into 40-byte streaming TLPs, routing completions back to caller
    uint16_t seq = 0;
    for (size_t offset = 0; offset < data.size(); offset += 40) {
        size_t chunk_len = std::min(data.size() - offset, size_t(40));
        Tlp64 tlp = Tlp64::make_stream_tx(Channel::EscSerial, seq++, data.subspan(offset, chunk_len));
        
        // Pushes packet and awaits completion routed back via Tag
        Tlp64 cpl = co_await io.async_request(tlp);
        if (cpl.is_error()) return false;
    }
    co_return true;
}
```

---

## 4. Driver Interfaces

Pins, clocks and bus speeds are set by direct calls at start-up, not by packets. The declarations are the headers; they are not
repeated here, because the copy that was here no longer matched them.

### 4.1 Pin Configuration & GPIO Interface (`IGpio`)
[`include/abstractx/hal/gpio.hpp`](../include/abstractx/hal/gpio.hpp)

### 4.2 SPI Interface (`ISpi` / `AsyncSpiDriver`)
[`include/abstractx/hal/spi.hpp`](../include/abstractx/hal/spi.hpp): `co_await spi.transfer_async(tx, rx)`; there is no synchronous
transfer (`[SPEC-HAL-02]`).

### 4.3 I2C Interface (`II2c` / `AsyncI2cDriver`)
[`include/abstractx/hal/i2c.hpp`](../include/abstractx/hal/i2c.hpp): the synchronous calls are deprecated (`[SPEC-HAL-11]`).

### 4.4 UART Interface (`IUart` / `AsyncUartDriver`)
[`include/abstractx/hal/uart.hpp`](../include/abstractx/hal/uart.hpp)

### 4.5 Timer Interface (`ITimer`)
[`include/abstractx/hal/timer.hpp`](../include/abstractx/hal/timer.hpp)

---

## 5. Files of a Target

| File | Holds |
| :--- | :--- |
| `SPECIFICATION.md` | what is special about this chip |
| `CMakeLists.txt` | the library, alias `abstractx_target` |
| `include/hal/ports.hpp` | the controllers: addresses, pins, interrupt lines (`[SPEC-HAL-15]`) |
| `src/hal_platform.cpp` or `src/platform.cpp` | the `platform_*()` functions (`[SPEC-TGT-02]`) |
| `src/io_processor.cpp` | the I/O back end (`[SPEC-TGT-06]`) |
| `src/hal_*.cpp`, `src/spi.cpp`, `src/i2c.cpp`, ... | the drivers |
| `bsp/` | start-up code and linker script (E906, E902) |
