# Espressif ESP32-P4 Target Specification

This document is the **authoritative hardware and BSP specification** for the **Espressif ESP32-P4** target (`targets/esp32p4/`). It provides the exact pin mappings, ESP-IDF APIs, GDMA recipes, and IPC doorbell wiring required for AI agents and developers to implement the target HAL.

---

## 1. Target Overview & Silicon Architecture

* **SoC**: Espressif ESP32-P4 (Dual 32-bit RISC-V High-Performance Cores @ 400 MHz)
* **Low-Power Core**: Single 32-bit RISC-V LP Core @ 40 MHz
* **Memory**: 768 KB on-chip L2 SRAM + up to 32 MB high-speed PSRAM
* **DMA Subsystem**: General Direct Memory Access (GDMA) supporting zero-copy 2D/burst operations
* **Networking**: Wi-Fi 6 (via companion radio / 802.11ax), 10/100 Ethernet MAC, Bluetooth 5

```mermaid
graph TD
    subgraph Core0["Core 0: I/O & Networking Domain (400 MHz RISC-V)"]
        Core0_BSP["ESP-IDF BSP Init"]
        Core0_GDMA["SPI2 GDMA Burst Engine"]
        Core0_UART["UART1 DMA GPS Buffer"]
        Core0_Net["Wi-Fi 6 / Ethernet LwIP Stack"]
        Core0_IPC["Hardware IPC Mailbox ISR"]
    end

    subgraph Core1["Core 1: Coroutine Flight Domain (400 MHz RISC-V)"]
        Core1_Sched["C++20 Coroutine Dispatcher"]
        Core1_Tasks["gps_imu_app Coroutines<br/>(imu_task, gps_task, EKF)"]
    end

    subgraph SRAM["Shared Internal L2 SRAM"]
        SensorRing["g_sensor_ring (SpscTlpRing&lt;64&gt;)<br/>Core 0 -> Core 1 (DMA_Stream TLPs)"]
        TelemRing["g_telemetry_ring (SpscTlpRing&lt;64&gt;)<br/>Core 1 -> Core 0 (Telemetry TLPs)"]
    end

    subgraph IPC["Hardware IPC Mailbox"]
        MailboxReg["ESP-IDF esp_ipc / Hardware Mailbox"]
    end

    Core0_GDMA -->|Pushes 64B TLPs| SensorRing
    SensorRing -->|Pops TLPs| Core1_Sched
    Core1_Tasks -->|Pushes Telemetry TLPs| TelemRing
    TelemRing -->|Pops & Streams| Core0_Net
    Core0_IPC <--> MailboxReg
    MailboxReg <--> Core1_Sched

    classDef c0 fill:#0f172a,stroke:#3b82f6,stroke-width:2px,color:#ffffff;
    classDef c1 fill:#1e1b4b,stroke:#818cf8,stroke-width:2px,color:#ffffff;
    classDef sram fill:#14532d,stroke:#22c55e,stroke-width:2px,color:#ffffff;
    classDef ipc fill:#7c2d12,stroke:#f97316,stroke-width:2px,color:#ffffff;

    class Core0_BSP,Core0_GDMA,Core0_UART,Core0_Net,Core0_IPC c0;
    class Core1_Sched,Core1_Tasks c1;
    class SensorRing,TelemRing sram;
    class MailboxReg ipc;
```

---

## 2. Hardware Pinout & Peripheral Assignments (Waveshare ESP32-P4-WiFi6 SKU 32021)

| Peripheral | Signal | ESP32-P4 Pin (GPIO) | Architectural Function |
| :--- | :--- | :--- | :--- |
| **SPI2 (IMU Bus)** | `SPI2_SCK` | **GPIO 7** | SPI Serial Clock to ICM-42688-P (up to 24 MHz) |
| | `SPI2_MOSI` | **GPIO 8** | Master Out Slave In |
| | `SPI2_MISO` | **GPIO 9** | Master In Slave Out |
| | `SPI2_CS` | **GPIO 10** | Active-Low Hardware Chip Select |
| **IMU Interrupt** | `IMU_DRDY` | **GPIO 6** / **Pin 3** | Data-Ready Rising Edge Interrupt from IMU |
| **UART1 (GPS Bus)**| `UART1_TX` | **GPIO 11** | Transmits configuration commands to GPS |
| | `UART1_RX` | **GPIO 12** | Receives UBX binary frames (115200–921600 baud) |
| **MicroSD (SDMMC Slot 0)** | `SD_CLK` | **GPIO 43** | SDMMC 4-Bit Bus Clock (TF Card Slot) |
| | `SD_CMD` | **GPIO 44** | Command / Response Line |
| | `SD_D0..D3` | **GPIO 39..42**| 4-Bit Data Lines (Internal Pullups) |
| **MIPI-CSI Camera** | `CSI_D0/D1` | **Dedicated D-PHY**| 2-lane MIPI-CSI (OV5647 5MP Camera) |
| **Wi-Fi 6 Co-Processor** | `SDIO_SLAVE` | **SDMMC Slot 1** | Onboard ESP32-C6 (802.11ax / BT 5) |

> [!WARNING]
> **The SPI2 and UART1 pins in this table are not usable as they stand (2026-12-22).** On the Waveshare
> ESP32-P4-WIFI6 family GPIO 7 / 8 are the on-board I2C bus (SDA / SCL: codec, camera, touch) and
> GPIO 9 to 13 are the ES8311 audio codec's I2S. Choose free header pins from the schematic of the exact
> board before wiring or writing the driver.

> [!IMPORTANT]
> **Silicon Errata & Video-to-SDCard Guide**: For complete analysis of **[DMA-767]**, **[MSPI-750]**, **[APM-560]**, and the video recording pipeline, read the [ESP32-P4 Waveshare & Errata Specification](../../docs/tier3_targets/hardware/ESP32P4_WAVESHARE_WIFI6_AND_ERRATA_SPEC.md).

---

## 3. ESP-IDF API Recipe for HAL Implementations

When implementing HAL drivers under `targets/esp32p4/src/`, AI agents must use standard **ESP-IDF (v5.4.1+ / v6.0+)** APIs:

### 3.1 SPI Master & GDMA Burst (`hal_spi.cpp`)
* **Header**: `#include "driver/spi_master.h"`
* **Bus Initialization** (`[DMA-767]` has no workaround through this call; open until a driver is written):
  ```c
  spi_bus_config_t buscfg = {};
  buscfg.mosi_io_num = 8;
  buscfg.miso_io_num = 9;
  buscfg.sclk_io_num = 7;
  buscfg.quadwp_io_num = -1;
  buscfg.quadhd_io_num = -1;
  buscfg.max_transfer_sz = 4096;
  // SPI_DMA_CH1 exists only for the original ESP32; on the P4 the driver picks the channel.
  spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
  ```
* **Device Interface & Mode 3**:
  ```c
  spi_device_interface_config_t devcfg = {};
  devcfg.clock_speed_hz = 12 * 1000 * 1000; // 12 MHz
  devcfg.mode = 3;                          // CPOL=1, CPHA=1 for ICM-42688-P
  devcfg.spics_io_num = 10;
  devcfg.queue_size = 8;
  spi_bus_add_device(SPI2_HOST, &devcfg, &spi_handle);
  ```

### 3.2 GPIO & Interrupt Controller (`hal_gpio.cpp`)
* **Header**: `#include "driver/gpio.h"`
* **Configuration**:
  ```c
  gpio_config_t io_conf = {};
  io_conf.intr_type = GPIO_INTR_POSEDGE; // Rising edge for DRDY
  io_conf.pin_bit_mask = (1ULL << 6);    // GPIO 6
  io_conf.mode = GPIO_MODE_INPUT;
  io_conf.pull_down_en = GPIO_PULLDOWN_ENABLE;
  gpio_config(&io_conf);

  gpio_install_isr_service(0);
  gpio_isr_handler_add(GPIO_NUM_6, target_gpio_isr_handler, nullptr);
  ```

### 3.3 UART Streaming (`hal_uart.cpp`)
* **Header**: `#include "driver/uart.h"`
* **Initialization**:
  ```c
  uart_config_t uart_config = {
      .baud_rate = 115200,
      .data_bits = UART_DATA_8_BITS,
      .parity    = UART_PARITY_DISABLE,
      .stop_bits = UART_STOP_BITS_1,
      .flow_ctrl = UART_HW_FLOWCTRL_DISABLE
  };
  uart_param_config(UART_NUM_1, &uart_config);
  uart_set_pin(UART_NUM_1, 11, 12, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
  uart_driver_install(UART_NUM_1, 2048, 0, 0, NULL, 0);
  ```

### 3.4 Monotonic Hardware Timer (`hal_timer.cpp`)
* **Header**: `#include "esp_timer.h"`
* **Timestamping**:
  ```c
  uint64_t get_time_ns() {
      return esp_timer_get_time() * 1000ULL; // Microseconds to Nanoseconds
  }
  ```

### 3.5 Inter-Core Doorbell
* **Header**: `#include "esp_ipc.h"` or FreeRTOS task notification across pinned cores (`xTaskNotifyFromISR`).

### `[SPEC-ESP32P4-HAL-00]` Not Implemented Means NotSupported, Never Ok
* **Requirement**: until a section 3 recipe is implemented, the ESP32-P4 HAL stub for it refuses
  instead of pretending: `Esp32p4Spi::init()` returns `false` and every transfer completes with
  `SpiStatus::NotSupported` and 0 bytes; `Esp32p4Mailbox::send_doorbell()` returns `false` and a
  queued doorbell completes with `MailboxStatus::NotSupported`; a timer sleep completes with
  `TimerStatus::Error`. Each completion goes through `push_completion_from_isr()` so the awaiting
  coroutine is resumed ([SPEC-HAL-01]).
* **Requirement (cores)**: the ESP32-P4 build sets `ABSTRACTX_SMP_CORES=2` and provides
  `abstractx_core_id()` (from the ESP-IDF core-id call) once both cores share domain queues
  ([SPEC-ARCH-01] cross-core lock).
* **Rationale (2026-10-28)**: the SPI stub reported `Ok` with `tx_data.size()` bytes for a transfer
  that never happened and the mailbox reported every doorbell as sent, so a missing driver looked
  like a working one.
* **Verified by**: `host-tests` (`sim/test_esp32p4_stubs.cpp`: the stubs compiled on the host)
* **Implementation Target**: `targets/esp32p4/src/hal_spi.cpp`, `targets/esp32p4/src/hal_mailbox.cpp`, `targets/esp32p4/src/hal_timer.cpp`

### `[SPEC-ESP32P4-TRACE-01]` Zero-Copy Trace & Telemetry over UDP
* **Requirement**: The ESP32-P4 side of `[SPEC-TRACE-07]` (`docs/DESIGN_SPECIFICATION.md`), using the
  ESP-IDF lwIP raw API exactly as `[SPEC-PICO-TRACE-01]`:
  * **acquire**: `pbuf_alloc(PBUF_TRANSPORT, max_bytes, PBUF_POOL)`; the payload
    must be one contiguous pbuf (`CONFIG_LWIP_PBUF_POOL_BUFSIZE` / IDF defaults
    sized for one packet plus headers).
  * **commit**: `pbuf_realloc`, `udp_sendto` to port 9870, `pbuf_free`, called
    inside the lwIP TCP/IP context (`tcpip_callback` or `LOCK_TCPIP_CORE()`), since
    ESP-IDF runs lwIP in its own task.
  * **No copies, no heap**: no `PBUF_RAM`, no BSD `sendto()` (it copies).
* **Refines**: `[SPEC-TRACE-07]`
* **Method**: `Analysis`
* **Not implemented yet**: `pbuf_alloc`, `pbuf_realloc`, `udp_sendto`, `pbuf_free`, `tcpip_callback`, `LOCK_TCPIP_CORE`
* **Verified by**: `memory-footprint`
* **Status**: the ESP32-P4 target is currently a stub (no io_processor or
  platform layer); this section defines the transport it must implement.

---

## 4. Build & Flash Instructions

Using the ESP-IDF toolchain:
```bash
idf.py set-target esp32p4
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```
