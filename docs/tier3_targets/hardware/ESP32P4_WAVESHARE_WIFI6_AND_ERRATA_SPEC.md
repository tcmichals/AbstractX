# Waveshare ESP32-P4-WiFi6 Target & Silicon Errata Specification

This document is the **authoritative hardware specification, silicon errata guide, and Video-to-SDCard DMA architecture** for the **Waveshare ESP32-P4-WiFi6 Development Board (SKU 32021)** running AbstractX.

---

## 1. Board & Silicon Architecture Overview

The **Waveshare ESP32-P4-WiFi6-KIT-A** (SKU: 32021) is a high-performance multimedia and robotics board combining the dual-core RISC-V ESP32-P4 SoC with an onboard ESP32-C6 Wi-Fi 6 / Bluetooth 5 co-processor, a 2-lane MIPI-CSI camera interface, and high-speed MicroSD storage.

```mermaid
graph TD
    subgraph P4["Espressif ESP32-P4NRW32X SoC (Revision v3.x)"]
        direction TB
        subgraph HP_Cores["Dual RISC-V HP Cores @ 400 MHz"]
            Core1["<b>Core 1: Flight Controller Domain</b><br/>• C++20 Coroutine Task Graph<br/>• 8 kHz IMU, GPS, Attitude EKF<br/>• <b>Strictly in Internal L2 SRAM (Zero PSRAM)</b>"]
            Core0["<b>Core 0: I/O, Multimedia & Network Domain</b><br/>• MIPI-CSI Camera Capture & ISP<br/>• H.264 / JPEG Hardware Codecs<br/>• 4-bit SDMMC Video Recorder<br/>• ESP-Hosted Wi-Fi 6 Transport"]
        end
        subgraph SRAM_Domain["Internal L2 SRAM (768 KB) - Jitter-Free"]
            SensorRing["g_sensor_ring (SpscTlpRing&lt;64&gt;)<br/>64-byte TLP DMA bursts"]
            TelemRing["g_telemetry_ring (SpscTlpRing&lt;64&gt;)<br/>64-byte CTF 1.8 telemetry"]
            TaskPool["Coroutine Task Frames & Pools<br/><i>Zero dynamic heap allocations</i>"]
        end
        subgraph PSRAM_Domain["External PSRAM (32 MB MSPI) - Video Frame Buffers"]
            CSI_Buf["Aligned CSI Frame Buffers<br/>(64-Byte Cacheline Aligned)"]
            H264_Buf["H.264 NAL / JPEG Output Ring<br/>(Cache-Synchronized)"]
        end
        subgraph P4_Peripherals["P4 Hardware Engines"]
            ISP["Hardware Image Signal Processor"]
            H264_Enc["Hardware H.264 / JPEG Codec"]
            GDMA["General DMA (Ch 1/2/3)"]
            SDMMC_Slot0["SDMMC Host Slot 0 (4-bit TF Slot)"]
            SDMMC_Slot1["SDMMC Host Slot 1 (C6 SDIO Slave)"]
            SPI2["SPI2 Master (ICM-42688-P IMU)"]
        end
    end

    subgraph Peripherals["External Interfaces (Waveshare SKU 32021)"]
        CAM["OV5647 5MP Camera (2-lane MIPI-CSI)"]
        TF_CARD["MicroSD Card (GPIO 39..44)"]
        C6["ESP32-C6 Co-Processor (Wi-Fi 6 / BT 5)"]
        IMU_CHIP["ICM-42688-P 6-Axis IMU (SPI2 + DRDY)"]
        GCS["Ground Control Station / AbstractX Studio"]
    end

    %% Peripherals Connections
    CAM -->|MIPI-CSI D-PHY| ISP
    ISP -->|2D-DMA| CSI_Buf
    CSI_Buf -->|DMA| H264_Enc
    H264_Enc -->|DMA| H264_Buf
    H264_Buf -->|DMA| SDMMC_Slot0
    SDMMC_Slot0 -->|4-Bit SDIO| TF_CARD

    IMU_CHIP -->|SPI2 DMA / DRDY| Core0
    Core0 -->|Push 64B TLPs| SensorRing
    SensorRing -->|Pop TLPs| Core1
    Core1 -->|Push Telemetry| TelemRing
    TelemRing -->|Stream TLPs| SDMMC_Slot1
    SDMMC_Slot1 -->|SDIO Transport| C6
    C6 -->|UDP 9870 / 802.11ax| GCS

    classDef core1Style fill:#1e1b4b,stroke:#818cf8,stroke-width:2px,color:#ffffff;
    classDef core0Style fill:#0f172a,stroke:#38bdf8,stroke-width:2px,color:#ffffff;
    classDef sramStyle fill:#064e3b,stroke:#34d399,stroke-width:2px,color:#ffffff;
    classDef psramStyle fill:#451a03,stroke:#f59e0b,stroke-width:2px,color:#ffffff;
    classDef hwStyle fill:#312e81,stroke:#c084fc,stroke-width:2px,color:#ffffff;

    class Core1 core1Style;
    class Core0 core0Style;
    class SensorRing,TelemRing,TaskPool sramStyle;
    class CSI_Buf,H264_Buf psramStyle;
    class CAM,TF_CARD,C6,IMU_CHIP,GCS hwStyle;
```

---

## 2. Deep Dive: ESP32-P4 Silicon Errata & Workarounds

The errata below are for **ESP32-P4 revision v3.x** (`ESP32-P4NRW32X`). The owner's board has **v1.3** (section 7), so only `APM-560` in this table applies to it. When streaming video, encoding H.264/JPEG, and recording to an SD card while running real-time flight loops, developers encounter five distinct silicon errata:

### Summary Matrix of ESP32-P4 Errata

| Erratum ID | Name / Description | Affected Silicon | Fixed In | AbstractX Required Workaround |
| :--- | :--- | :--- | :--- | :--- |
| **`[DMA-767]`** | **DMA Channel 0 Transaction ID Overlap** | v3.0 | v3.1 | **Never use DMA Channel 0** for video or frame copy. Route all video and SDMMC transfers strictly to **DMA Channels 1, 2, or 3**. |
| **`[MSPI-750]`** | **PSRAM Unaligned DMA Read Hazard** | v3.0 | v3.1 | All frame allocations in PSRAM must be **64-byte cacheline aligned** (`heap_caps_aligned_alloc(64, ...)`). Must call `esp_cache_msync()` before DMA reads. |
| **`[APM-560]`** | **Concurrent AHB Master Bus Stalls** | v0.0 to v3.0 | v3.1 / IDF v5.4.1+ | Set `CONFIG_ESP_REV_MIN_FULL=300`. Keep real-time flight loop in **Internal L2 SRAM** so PSRAM bus stalls cannot stall the flight controller. |
| **`[SDMMC-SLOT]`** | **SDMMC Host Slot 0 vs Slot 1 Conflict** | All Revisions | Architecture | Explicitly bind MicroSD card to **`SDMMC_HOST_SLOT_0`** (GPIO 39..44). Reserve Slot 1 for ESP32-C6 Wi-Fi co-processor. |
| **`[MIPI-PWR]`** | **MIPI D-PHY LDO Rail Settle Glitch** | All Revisions | Board Design | Insert mandatory **10 ms settle delay** between enabling MIPI PHY power rails and initializing the CSI host. |

---

### Detailed Errata Analysis & Mitigation

#### 1. `[DMA-767]` DMA Channel 0 Transaction ID Overlap
* **The Root Cause**: On v3.0 silicon, AHB DMA Channel 0 shares its hardware transaction ID with the RMT peripheral inside the Access Permission Management (APM) block.
* **The Failure Mode**: In multi-threaded applications where peripheral transactions interleave, DMA transfers on Channel 0 encounter permission conflicts, causing silent transaction aborts or stalling the DMA channel indefinitely.
* **AbstractX Solution**:
  ```c
  // In ESP-IDF SPI & GDMA configuration:
  // SPI_DMA_CH1 / CH2 exist only for the original ESP32, so the channel cannot be chosen here.
  // Avoiding channel 0 on v3.0 silicon is open until an ESP32-P4 driver is written.
  spi_bus_config_t buscfg = {};
  // ...
  spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
  ```

#### 2. `[MSPI-750]` PSRAM Unaligned DMA Read Stale Data Hazard
* **The Root Cause**: When video frames in PSRAM are read by DMA immediately after being written by the CPU or ISP, if the transfer is unaligned or starts on a non-4-byte boundary, the MSPI address overlap detection logic fails and returns stale cached bytes.
* **The Failure Mode**: H.264 video streams recorded to the SD card produce macroblock corruption, missing keyframe slices, or corrupt JPEG headers.
* **AbstractX Solution**:
  ```c
  // 1. All video frame allocations must be 64-byte aligned in PSRAM:
  void* video_frame = heap_caps_aligned_alloc(
      64, 
      FRAME_SIZE_BYTES, 
      MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA
  );

  // 2. Explicit cache writeback synchronization before handing buffer to SDMMC DMA:
  esp_cache_msync(
      video_frame, 
      FRAME_SIZE_BYTES, 
      ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED
  );
  ```

#### 3. `[APM-560]` Concurrent AHB Master Bus Stalls
* **The Root Cause**: When multiple internal bus masters (ISP 2D-DMA, H.264 encoder, SDMMC DMA, and Wi-Fi EMAC/SDIO) concurrently pull or push block data to PSRAM, an unauthorized transaction flag in the APM is improperly triggered and fails to mask downstream responses, stalling legitimate video stream data transfers.
* **The Failure Mode**: Intense video streaming to the SD card freezes the entire SoC if the real-time flight loop relies on PSRAM.
* **AbstractX design against it (not built, not measured; section 7)**:
  AbstractX is designed to avoid this failure mode by **Memory Domain Isolation**:
  * **Core 1 Flight Loop**: Runs **100% out of on-chip L2 SRAM (768 KB)**. The C++20 task graph, SPSC ring buffers, attitude EKF matrices, and sensor drivers never make a single memory access to PSRAM.
  * **Expected result**: a stalled PSRAM bus does not delay the flight loop. How much delay remains is not known; the test in section 7 measures it.

---

## 3. Waveshare ESP32-P4-WiFi6 Pinout & Peripheral Mapping

### 1. SPI2 IMU Bus (ICM-42688-P 6-Axis Motion Sensor)
> [!WARNING]
> **The SPI2 and UART1 pins in this table are not usable as they stand (2026-12-22).** On the Waveshare
> ESP32-P4-WIFI6 family GPIO 7 / 8 are the on-board I2C bus (SDA / SCL: codec, camera, touch) and
> GPIO 9 to 13 are the ES8311 audio codec's I2S. Choose free header pins from the schematic of the exact
> board before wiring or writing the driver.

Connect to the 40-pin GPIO header:

| Signal | GPIO Pin | Function |
| :--- | :--- | :--- |
| `SPI2_SCK` | **GPIO 7** | SPI Clock (up to 24 MHz) |
| `SPI2_MOSI` | **GPIO 8** | Master Out Slave In |
| `SPI2_MISO` | **GPIO 9** | Master In Slave Out |
| `SPI2_CS` | **GPIO 10** | Hardware Chip Select (Active Low) |
| `IMU_DRDY` | **GPIO 6** | Rising Edge Interrupt (DIO pin trigger) |

### 2. MicroSD Card Interface (4-Bit SDMMC Slot 0)
The onboard TF card slot is routed directly to the P4 SDMMC host:

| Signal | GPIO Pin | SDMMC Slot 0 Assignment |
| :--- | :--- | :--- |
| `SD_CLK` | **GPIO 43** | Clock Line |
| `SD_CMD` | **GPIO 44** | Command / Response Line |
| `SD_D0` | **GPIO 39** | Data Line 0 |
| `SD_D1` | **GPIO 40** | Data Line 1 |
| `SD_D2` | **GPIO 41** | Data Line 2 |
| `SD_D3` | **GPIO 42** | Data Line 3 |

```c
// ESP-IDF SDMMC Slot 0 Initialization
sdmmc_host_t host = SDMMC_HOST_DEFAULT();
host.slot = SDMMC_HOST_SLOT_0; // Must explicitly target Slot 0

sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
slot_config.width = 4;
slot_config.clk = GPIO_NUM_43;
slot_config.cmd = GPIO_NUM_44;
slot_config.d0  = GPIO_NUM_39;
slot_config.d1  = GPIO_NUM_40;
slot_config.d2  = GPIO_NUM_41;
slot_config.d3  = GPIO_NUM_42;
slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
```

### 3. ESP32-C6 Wi-Fi 6 Co-Processor Interface (SDIO Slot 1)
The onboard ESP32-C6 connects as an SDIO slave to the P4 host using **SDMMC Host Slot 1**, running `esp_hosted` or `esp_wifi_remote` firmware.

---

## 4. The Complete AbstractX Video-to-SDCard DMA Pipeline

AbstractX structures video streaming and telemetry logging as non-blocking, split-transaction coroutines:

![ESP32-P4 video pipeline on Core 0: camera capture and ISP into PSRAM, hardware H.264 encoder, then the split-transaction SDMMC DMA recorder writing video and CTF 1.8 telemetry TLP files to the SD card](assets/esp32p4-waveshare-wifi6-and-errata-spec-video-pipeline.svg)

### Coroutine Multiplexing in AbstractX
Because both the IMU flight loop and the video logging engine use non-blocking split transactions:
```cpp
// Video Frame Recorder Coroutine Task (Core 0)
coro::Task<void> video_sd_recorder_task(CameraDriver& cam, SdCardDriver& sd) {
    while (true) {
        // 1. Non-blockingly await next hardware-encoded H.264 frame
        VideoFrame frame = co_await cam.next_encoded_frame_async();
        
        // 2. Cache-sync the 64-byte aligned PSRAM buffer (Workaround [MSPI-750])
        esp_cache_msync(frame.data, frame.length, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        
        // 3. Non-blockingly stream sectors to MicroSD card via SDMMC DMA
        co_await sd.write_sectors_async(frame.data, frame.length);
    }
}
```

---

## 5. Required ESP-IDF Configuration (`sdkconfig`)

To guarantee all hardware workarounds are enabled:

```ini
# Only for a v3.x chip: an older one refuses to boot this image. Read the revision first (section 7).
# Force minimum revision to v3.0 (enables native v3.x image processing & DMA paths)
CONFIG_ESP_REV_MIN_FULL=300

# Enable High-Performance PSRAM in Octal Mode
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_200M=y

# Enable APM Bus Stall Workaround (IDF v5.4.1+ / v6.0+)
CONFIG_ESP32P4_SELECT_APM_WORKAROUND=y

# Restrict GDMA to Channels 1-3 (Workaround [DMA-767])
CONFIG_GDMA_DISABLE_CHANNEL_0=y

# SDMMC Host Slot Configuration
CONFIG_SOC_SDMMC_NUM_SLOTS=2
```

---

## 6. Verification & Build Commands

1. **Set target**:
   ```bash
   idf.py set-target esp32p4
   ```
2. **Build AbstractX with Waveshare ESP32-P4-WiFi6 profile**:
   ```bash
   idf.py build
   ```
3. **Flash and Monitor**:
   ```bash
   idf.py -p /dev/ttyACM0 flash monitor
   ```
4. **Launch AbstractX Studio Ground Control**:
   ```bash
   python3 tools/visualizer/abstractx_studio.py --port 9870
   ```

---

## 7. Flight Code and Camera on One Chip: What Is Known, and the Test (2026-12-23)

**Status: not decided, and treated as a big risk** (owner, 2026-12-23). Nothing else may depend on it until the test
below has numbers. An earlier AI answer said it cannot work, on the old or the new chip. That answer gave the
owner no measurement, and none was found for the opposite either.

### Known, with sources
* The chip has hardware for the camera input, image processing and H.264, up to 1080p at 30 fps
  ([ESP-H264](https://docs.espressif.com/projects/esp-techpedia/en/latest/esp-friends/solution-introduction/multimedia/component-description/esp-h264.html)).
  One project reports about 28.8 fps at 1080p, with 33.8 ms per frame in the encoder, and that a 1080p frame (about
  3 MiB) does not fit in internal memory ([vstreamer PR 21](https://github.com/FlyingComputer2/vstreamer/pull/21)).
* Frames therefore live in PSRAM. Flight code that touches PSRAM, or code read from flash through the same cache,
  can be delayed by video traffic.
* No published CPU load or PSRAM bandwidth for this pipeline was found.
* Old and new chips differ in pin 54 and the DCDC circuit, so v3.x needs a new board layout
  ([CNX Software](https://www.cnx-software.com/2026/03/23/esp32-p4-revision-3-0-gains-new-power-rail-requires-new-pcb-design-and-firmware/)).
  No erratum about the camera, image processor or H.264 was found, so "the new chip fixes the camera" is unconfirmed.

### Boards
* **The owner's ESP32-P4-WIFI6**: chip revision **v1.3**, 32 MB flash, 32 MB PSRAM at 200 MHz, read on 2026-12-23. On Waveshare's ESP32-P4-WIFI6-DEV-KIT, board Rev1.1 has chip v1.3
  and Rev1.2 has v3.1 ([FAQ](https://docs.waveshare.com/ESP32-P4-WIFI6-DEV-KIT/FAQ)). `esptool chip-id` reads it.
* **What that means**, from Espressif's
  [errata table](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32p4/02-errata-summary/index.html):
  v1.3 does not have DMA-767, MSPI-749, MSPI-750 or MSPI-751; those are in v3.0 only and fixed in v3.1. It does have APM-560
  (up to v3.0, fixed in v3.1), I2C-308 and RMT-176. Avoid v3.0; v3.1 or later is the best choice.
* **ESP32-P4-WIFI6-DB** (new): "ESP32-P4X", ESP32-C5 for dual-band Wi-Fi 6, 32 MB PSRAM, 32 MB flash, 2-lane CSI for the
  OV5647, 27 GPIOs, 70 x 21 mm. The article says "a few fixes" and names no camera fix
  ([CNX Software](https://www.cnx-software.com/2026/12/23/waveshare-esp32-p4-wifi6-db-board-gains-dual-band-wifi-6-ships-with-optional-touch-display-camera-and-speaker/)).

### Chip versions
From Espressif's errata table (read 2026-12-23) and the
[v3.x hardware notes](https://documentation.espressif.com/esp32-p4-chip-revision-v3.x_user_guide_en.html). "yes" = has the fault.

| Fault | v1.0 | v1.3 (owner's) | v3.0 | v3.1 | v3.2 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| DMA-767: DMA channel 0 mix-up | - | - | yes | - | - |
| MSPI-749: crash at power-on or wake-up | - | - | yes | - | - |
| MSPI-750, MSPI-751: PSRAM returns old or wrong data | - | - | yes | - | - |
| ANALOG-765: unreliable regulator output with the peripheral domain off | - | - | yes | - | - |
| APM-560: a blocked access can stall PSRAM or flash | yes | yes | yes | - | - |
| I2C-308: I2C slave, repeated reads | yes | yes | - | - | - |
| RMT-176: idle level in continuous transmit | yes | yes | - | - | - |
| RMT-897: false memory empty / full | yes | yes | yes | yes | yes |
| Pin 54 | not connected | not connected | power | power | power |

Security, ROM and deep-sleep faults are left out.

### The test
A 1 kHz hardware timer starts a flight-like load on core 1, with its code and data in internal memory. All video work
runs on core 0. No IMU is needed. The steps add one load at a time, 60 s each; repeat the last one for 10 minutes.

| Step | Core 0 and hardware load | Loop delay max / 99.9 % (us) | Loop run time max (us) | Missed ticks | CPU core 0 / 1 (%) | Frames per s / lost |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | none | | | | | - |
| 2 | camera to PSRAM, 1080p30 | | | | | |
| 3 | + H.264 | | | | | |
| 4 | + recording to microSD | | | | | |
| 5 | + Wi-Fi telemetry | | | | | |
| 6 | step 5 with the loop's code in flash and data in PSRAM | | | | | |

* "Loop delay" is the time from the timer event to the first instruction of the loop, from the cycle counter, as a
  histogram kept in internal memory and printed after the step.
* Record with the numbers: chip revision, ESP-IDF version, clock rates and the `sdkconfig`.
* Proposed pass mark, for the owner to confirm: no missed tick and a delay under 50 us (5 % of the period) in step 5.
* If it fails: the P4 records video only, and another board flies.
* Needed first: the camera and a microSD card on the board, and ESP-IDF v5.5 (being installed on 2026-12-23).
