# Raspberry Pi Pico 2 W (RP2350) - `gps_imu_app` Deployment & Debugging Guide

This guide provides step-by-step instructions for building, flashing, debugging via SWD, and visualizing live flight telemetry from **`gps_imu_app`** on the **Raspberry Pi Pico 2 W (RP2350)**.

---

## 1. Platform Architecture: AbstractX on Core 1, Wi-Fi on Core 0

With Wi-Fi on (the default), the application, the coroutines, the I/O processor, the bus drivers and their
interrupts all run on Core 1. Core 0 runs only Wi-Fi and sends the finished frames over UDP
([SPEC-PICO-CORE-01], `targets/pico2w_rp2350/src/hal_platform.cpp`):

```mermaid
graph TD
    subgraph Core1["Core 1: AbstractX"]
        C1_Sched["C++20 Coroutine Dispatcher (abstractx::step())"]
        C1_IO["PicoIoProcessor (requests, completions, Auto-DMA)"]
        C1_SPI["SPI1 Master + Full-Duplex DMA (ICM-42688-P)"]
        C1_I2C["I2C0 Master (QMC5883L Compass)"]
        C1_UART["UART0 Driver (U-Blox GPS)"]
        C1_IMU["imu_producer_task"]
        C1_MAG["mag_producer_task"]
        C1_GPS["gps_producer_task"]
        C1_FUSION["sensor_fusion_task (Mahony AHRS & Mixer)"]
        C1_EGRESS["telemetry_egress_task"]
        C1_Sched --> C1_IMU
        C1_Sched --> C1_MAG
        C1_Sched --> C1_GPS
        C1_Sched --> C1_FUSION
        C1_Sched --> C1_EGRESS
        C1_Sched --> C1_IO
        C1_IO --> C1_SPI
        C1_IMU --> C1_SPI
        C1_MAG --> C1_I2C
        C1_GPS --> C1_UART
    end

    subgraph SRAM["Core 1 -> Core 0 frame rings (SRAM)"]
        TraceRing["g_trace_ring (FrameRing&lt;1024, 8&gt;)"]
        TelemRing["g_telemetry_ring_out (FrameRing&lt;128, 32&gt;)"]
    end

    subgraph Core0["Core 0: Wi-Fi only"]
        C0_Loop["network_core_loop() (CYW43 poll, join state machine)"]
        C0_UDP["lwIP udp_sendto, PBUF_REF (:9870)"]
        C0_Loop --> C0_UDP
    end

    C1_Sched -->|Trace packets, filled in place| TraceRing
    C1_EGRESS -->|Telemetry frames| TelemRing
    TraceRing --> C0_Loop
    TelemRing --> C0_Loop

    classDef c0 fill:#0f172a,stroke:#3b82f6,stroke-width:2px,color:#ffffff;
    classDef c1 fill:#1e1b4b,stroke:#818cf8,stroke-width:2px,color:#ffffff;
    classDef sram fill:#14532d,stroke:#22c55e,stroke-width:2px,color:#ffffff;

    class C0_Loop,C0_UDP c0;
    class C1_Sched,C1_IO,C1_SPI,C1_I2C,C1_UART,C1_IMU,C1_MAG,C1_GPS,C1_FUSION,C1_EGRESS c1;
    class TraceRing,TelemRing sram;
```

With Wi-Fi off (`ABSTRACTX_PICO_WIFI=OFF`, presets `pico2w-nowifi` and `pico2`) the application is a plain SDK
program on Core 0 and there is no network ([SPEC-PICO-CFG-01]).

---

## 2. Hardware Pinout & Wiring

### 2.1 Sensor Matrix Connections

| Sensor | Peripheral | Signal | Pico 2 W GPIO | Physical Pin | Notes |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **ICM-42688-P** | **SPI1** | `SCK` | **GP10** | Pin 14 | Clock (10–24 MHz) |
| | | `MOSI` | **GP11** | Pin 15 | Data In to Sensor |
| | | `MISO` | **GP12** | Pin 16 | Data Out to Pico |
| | | `CS_N` | **GP13** | Pin 17 | Active-Low Chip Select |
| | **GPIO** | `DRDY` | **GP20** | Pin 26 | Rising Edge Interrupt (Auto-DMA) |
| **QMC5883L** | **I2C0** | `SDA` | **GP4** | Pin 6 | 400 kHz Fast Mode |
| | | `SCL` | **GP5** | Pin 7 | 400 kHz Fast Mode |
| **U-Blox M10** | **UART0** | `TX` (Pico TX) | **GP0** | Pin 1 | Commands to GPS |
| | | `RX` (Pico RX) | **GP1** | Pin 2 | UBX-NAV-PVT stream |
| **Power** | — | `3V3(OUT)` | — | Pin 36 | Clean 3.3V power |
| | — | `GND` | — | Pin 38 | System Ground |

### 2.2 SWD Debug & UART Console Wiring

Connect your **Raspberry Pi Debug Probe** (or CMSIS-DAP debugger) to the 3-pin JST-SH port:
* **Pin 1 (Left / Square Pad)**: `SWCLK` (Probe Orange / D-)
* **Pin 2 (Center Pad)**: `GND` (Probe Black)
* **Pin 3 (Right Pad)**: `SWDIO` (Probe Yellow / D+)

For serial console logging:
* Pico `GP8` (UART1 TX) $\to$ Debug Probe `RX`
* Pico `GP9` (UART1 RX) $\to$ Debug Probe `TX`
* `GP0`/`GP1` (UART0) are the GPS: do not connect the probe there.
* Serial baud: **115200 8N1**

---

## 3. Environment & Prerequisites

Ensure your environment variables are configured:
```bash
export PICO_SDK_PATH="/home/tcmichals/.tools/pico/pico-sdk"
export PATH="/home/tcmichals/.tools/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin:$PATH"
```

---

## 4. How to Compile

### 4.1 Debug Build (Recommended for Development)
Debug mode retains full DWARF-5 debug information (`-g3`) and coroutine frame pointers across `co_await`:

```bash
# Configure with optional Wi-Fi credentials for live telemetry
cmake --preset pico2w-debug -DWIFI_SSID="MyFlightRouter" -DWIFI_PASSWORD="SecretPassword"

# Compile with parallel workers
cmake --build build_pico2w_debug -j$(nproc)
```

Generated outputs in `build_pico2w_debug/apps/gps_imu_app/`:
* `gps_imu_app.elf`: Debug binary with symbols (used by GDB/OpenOCD)
* `gps_imu_app.uf2`: Drag-and-drop binary for BOOTSEL flashing
* `gps_imu_app.bin`: Raw flash binary

### 4.2 Release Build (Maximum Optimization)
```bash
cmake --preset pico2w
cmake --build build_pico2w -j$(nproc)
```

---

## 5. Flashing and Debugging

### Method 1: 1-Click VS Code Debugging (`F5`)
1. Open AbstractX in VS Code.
2. Select **"Pico 2 W: SWD Debug (Cortex-Debug)"** from the Run & Debug view (`Ctrl+Shift+D`).
3. Press **`F5`**. VS Code will automatically compile `build_pico2w_debug`, flash the board via OpenOCD, and halt at `main()`.
4. Inspect the coroutines, drivers and interrupts on Core 1 and the Wi-Fi loop on Core 0.

### Method 2: Command-Line SWD Flash
```bash
/home/tcmichals/.tools/oss-cad-suite/bin/openocd \
  -s /home/tcmichals/.tools/oss-cad-suite/share/openocd/scripts \
  -f interface/cmsis-dap.cfg \
  -f target/rp2350.cfg \
  -c "adapter speed 5000" \
  -c "program build_pico2w_debug/apps/gps_imu_app/gps_imu_app.elf verify reset exit"
```

### Method 3: USB BOOTSEL Drag-and-Drop
1. Hold the white **BOOTSEL** button and plug in the Pico 2 W USB cable.
2. Copy `build_pico2w_debug/apps/gps_imu_app/gps_imu_app.uf2` to the mounted `RPI-RP2` drive:
   ```bash
   cp build_pico2w_debug/apps/gps_imu_app/gps_imu_app.uf2 /media/$USER/RPI-RP2/
   ```

---

## 6. Running Live Telemetry Visualizers

The Pico 2 W streams 64-byte CTF 1.8 binary frames over UDP to port **9870**:

```bash
# 1. 3D Quadcopter & Primary Flight Display
python3 apps/gps_imu_app/tools/flight_display.py --port 9870

# 2. AbstractX Studio (Gantt Timelines & 8 kHz Oscilloscope)
python3 tools/visualizer/abstractx_studio.py --port 9870
```
