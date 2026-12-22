# Allwinner A5E & XuanTie E906 - `gps_imu_app` Deployment Guide

This guide provides step-by-step instructions for building, deploying via Linux `remoteproc`, and executing **`gps_imu_app`** on the **Allwinner Cubie A5E (Allwinner A5E SoC)** heterogeneous computing platform.

---

## 1. Heterogeneous Computing Architecture

The Allwinner A5E couples high-throughput Linux computing with hard real-time RISC-V coprocessing:

```mermaid
graph TD
    subgraph E906["XuanTie E906 Coprocessor: Hard Real-Time I/O (e906_coprocessor)"]
        E_Init["CCU, PMP, CLIC Vector Init"]
        E_Loop["Non-Blocking I/O Loop (E906IoProcessor)"]
        E_SPI["SPI1 DMA Master (ICM-42688-P Auto-Burst on DRDY)"]
        E_TWI["TWI1 Master (Compass)"]
        E_UART["UART3 DMA Driver (U-Blox GPS)"]
        E_MB["MSGBOX Hardware Doorbell ISR (CLIC line 17)"]
        E_Trace["RemoteProc Trace Logger (/sys/.../trace0)"]
        E_Loop --> E_SPI
        E_Loop --> E_TWI
        E_Loop --> E_UART
        E_Loop --> E_MB
        E_Loop --> E_Trace
    end

    subgraph LinuxHost["Cortex-A55 Linux Host: Sensor Coroutines (e906_rpmsg_studio_bridge)"]
        L_Sched["C++20 Coroutine Dispatcher (abstractx::step())"]
        L_IMU["imu_coro_task (SPI bridge or Auto-DMA)"]
        L_AUX["compass_coro_task, gps_coro_task"]
        L_Egress["Studio TLPs + E906 CTF trace (UDP :9870)"]
        L_Sched --> L_IMU
        L_Sched --> L_AUX
        L_Sched --> L_Egress
    end

    subgraph Interconnect["Inter-Processor Hardware Fabric"]
        SRAM["RPMsg vrings + buffers in SRAM Space 1<br/>(E906 0x40020000, host 0x072E0000)<br/>endpoint 1024: TLPs, endpoint 1025: trace"]
        MSGBOX["Sunxi MSGBOX Hardware Registers (0x03003000)"]
        RPROC["Linux remoteproc Driver (/sys/class/remoteproc/remoteproc0)"]
    end

    L_IMU -->|Sends Request TLPs| SRAM
    SRAM -->|Receives Requests| E_Loop
    E_SPI -->|Pushes 64B Stream TLPs| SRAM
    SRAM -->|Receives Completions + Stream TLPs| L_IMU

    E_MB -->|Signals Hardware Interrupt| MSGBOX
    MSGBOX -->|Linux virtio rpmsg wakes /dev/rpmsgN| L_Sched

    RPROC -->|Loads ELF Firmware| E_Init

    classDef e906 fill:#0f172a,stroke:#3b82f6,stroke-width:2px,color:#ffffff;
    classDef host fill:#1e1b4b,stroke:#818cf8,stroke-width:2px,color:#ffffff;
    classDef ic fill:#14532d,stroke:#22c55e,stroke-width:2px,color:#ffffff;

    class E_Init,E_Loop,E_SPI,E_TWI,E_UART,E_MB,E_Trace e906;
    class L_Sched,L_IMU,L_AUX,L_Egress host;
    class SRAM,MSGBOX,RPROC ic;
```

* **Cortex-A55 (Linux Host)**: Runs `e906_rpmsg_studio_bridge` ([SPEC-APP-11]). Its coroutines drive the sensors through the E906 with 64-byte TLPs over RPMsg endpoint 1024, decode the samples and send them to Studio over UDP.
* **XuanTie E906 (Coprocessor)**: Runs `e906_coprocessor.elf`, an I/O processor without sensor drivers. It handles the SPI1/TWI1/UART3 interrupts and DMA, writes completion and stream TLPs into RPMsg buffers in SRAM and signals Linux through the message box.

---

## 2. Hardware Peripheral & Bus Mapping

The E906 has a CLIC and no PLIC. Main-domain peripherals reach it through the S_INTC group router: GIC
source `g` arrives on CLIC line `90 + (g - 32) / 8` (`targets/allwinner_e906/include/hal/clic.hpp`,
`hal/soc.hpp`, [SPEC-E906-IRQ-02]).

| Peripheral | Controller Base | GIC source | CLIC line | DRQ port | Function |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **SPI1** | `0x04026000` | — | **88** (DMA completion) | **23** | ICM-42688-P IMU, PB11..PB14 (header pins 24, 23, 19, 21), 10 MHz |
| **TWI1 (I2C)** | `0x02502400` | **43** | **91** | — | 400 kHz compass bus, PB4/PB5 (header pins 5/3) |
| **UART3** | `0x02500C00` | **37** | **90** | **17** | GPS receiver, PI11/PI12 (header pins 16/31) |
| **UART0** | `0x02500000` | — | — | — | Linux console (header pins 8/10); not used by the E906 |
| **MSGBOX** | `0x03003000` | — | **17** (direct) | — | Inter-core doorbell |
| **GPIO DRDY**| `0x02000000` | **115** (bank I) | **100** | — | Rising edge of the IMU DRDY line on PI8 (header pin 29) |
| **SRAM Space 0**| E906 `0x3FFC0000`, host `0x07280000` | — | — | — | Firmware code, data and stack (256 KB, the last 64 KB is a shared tail) |
| **SRAM Space 1**| E906 `0x40000000`, host `0x072C0000` | — | — | — | Resource table, `trace0`, DMA buffers; the upper half (`0x40020000`, host `0x072E0000`) is the Linux RPMsg pool |

---

## 3. Toolchain & Prerequisites

### 3.1 XuanTie RISC-V Toolchain (for E906)
```bash
export PATH="/home/tcmichals/.tools/xpack-riscv-none-elf-gcc-15.2.0-1/bin:$PATH"
```
The linker script is the CMake cache variable `E906_LDSCRIPT`; its default is
`targets/allwinner_e906/bsp/e906_ddr.ld`. `bsp/e906_sram.ld` is the SRAM Space 0 only alternative
(`-DE906_LDSCRIPT=<path>`). An environment variable of that name has no effect.

### 3.2 AArch64 Host Toolchain (for Cortex-A55 Linux)
Compile natively on the Radxa Cubie A5E, or cross-compile using `aarch64-linux-gnu-g++`:
```bash
sudo apt-get install g++-aarch64-linux-gnu
```

---

## 4. Building the System

### 4.1 Step 1: Build the E906 Coprocessor Firmware
```bash
cmake --preset e906
cmake --build build_e906 -j$(nproc)
```
Outputs in `build_e906/apps/gps_imu_app/platforms/allwinner_e906/`:
* `e906_coprocessor.elf`: The file `remoteproc` loads (the Linux driver accepts only a 32-bit RISC-V ELF)
* `e906_coprocessor.bin`: Raw flat binary, not usable with `remoteproc`
* `e906_coprocessor.map`: Linker section map

### 4.2 Step 2: Build the Linux Host Program
```bash
cmake -B build_a55 -DCMAKE_BUILD_TYPE=Release -DABSTRACTX_TARGET=linux
cmake --build build_a55 --target e906_rpmsg_studio_bridge -j$(nproc)
```
Output: `build_a55/apps/gps_imu_app/e906_rpmsg_studio_bridge`.

### 4.3 Step 3: Compile the E906 RemoteProc Device Tree Overlay

The dedicated device tree overlay [`cubie_a5e_e906_overlay.dtso`](cubie_a5e_e906_overlay.dtso) performs critical silicon resource partitioning:
1. **Configures Clocks & Pins via UIO (Zero Driver Contention)**: Binds `&spi1`, `&uart3`, `&uart4` and `&i2c1` to `generic-uio` and disables `&spi0` (Port C is not on the 40-pin header). Linux automatically configures the pinctrl (pin multiplexing) and parent clock routing at boot, but does *not* bind native kernel drivers (`sun6i-spi`, `8250_dw`, `i2c-mv64xxx`). This guarantees the E906 coprocessor has exclusive, zero-collision hardware control over the IMU (SPI1), the GPS serial port (UART3), the auxiliary serial port (UART4) and the compass bus (I2C1 = TWI1).
2. **Powers & Enumerates AIC8800 Wi-Fi 6**: Configures the fixed 3.3V regulators on PL7 (`reg_3v3_wifi`) and PM1 (`reg_wifi_en`) plus `&mmc1` SDIO host so Linux can stream CTF 1.8 UDP telemetry (:9870) and provide SSH access out-of-the-box.
3. **Carves Out Non-Cacheable Reserved Memory**:
   * **SRAM A3 Space 0** (`0x07280000` ARM64 physical / `0x3FFC0000` E906 local, 256 KB): Dedicated on-chip SRAM for E906 vector table, code, data and stack. (`trace0` and the resource table are in Space 1, E906 `0x40000000` / host `0x072C0000`.)
   * **DDR Shared DMA Pool** (`0x48000000`, 1 MB): DMA memory for the virtio vrings and RPMsg buffers. The second overlay beside this one, [`cubie-a5e-abstractx-rpmsg-sram.dtso`](cubie-a5e-abstractx-rpmsg-sram.dtso), moves that pool to SRAM (host `0x072E0000`, 128 KB, [SPEC-E906-IPC-04]).
   * **DDR Firmware Carveout** (`0x48100000`, 1 MB): the `DRAM` region of `e906_ddr.ld`.
4. **Hardware Doorbell Wiring**: Enables `&msgbox`; the channel comes from the `mboxes` property of the remoteproc node in the base device tree.

#### 1. Install Device Tree Compiler (`dtc`)
On your host or directly on the Radxa Cubie A5E:
```bash
sudo apt-get update && sudo apt-get install -y device-tree-compiler
```

#### 2. Compile `.dtso` to `.dtbo`
Run the `dtc` compiler with dynamic symbol generation enabled:
```bash
dtc -@ -I dts -O dtb \
  -o apps/gps_imu_app/platforms/allwinner_e906/cubie_a5e_e906_overlay.dtbo \
  apps/gps_imu_app/platforms/allwinner_e906/cubie_a5e_e906_overlay.dtso
```

> [!IMPORTANT]
> **Why `-@` (or `--symbols`) is Mandatory**:
> Overlays reference labeled nodes defined in the base board device tree (`&spi0`, `&spi1`, `&uart3`, `&uart4`, `&i2c1`, `&mmc1`, `&msgbox`, `&rproc`). The `-@` flag instructs `dtc` to generate the `__fixups__` and `__symbols__` metadata tables. Without `-@`, U-Boot and the Linux kernel cannot resolve external node references and will reject the overlay with `Failed to apply overlay` errors.

#### 3. Automated Compilation via CMake
Building the `e906` target automatically compiles the overlay if `dtc` is present on your system:
```bash
cmake --build build_e906 --target e906_dtbo
```

---

## 5. Loading the Device Tree Overlay & Starting RemoteProc

You can load and activate the device tree overlay on the Radxa Cubie A5E using either of the following methods:

### 5.1 Method A: Boot-Time Loading via U-Boot (Persistent / Recommended)

This method ensures the overlay is permanently applied on every system boot:

1. Copy the compiled `.dtbo` to the system overlay directory:
   ```bash
   sudo cp cubie_a5e_e906_overlay.dtbo /boot/dtb/overlay/
   # Note: On some distributions, the path is /boot/overlays/
   ```

2. Open your boot environment configuration (`/boot/uEnv.txt` or `/boot/armbianEnv.txt`):
   ```bash
   sudo nano /boot/uEnv.txt
   ```

3. Add or update the overlay entry:
   ```ini
   # For Radxa OS / U-Boot:
   user_overlays=cubie_a5e_e906_overlay

   # For Armbian / sunxi:
   # overlays=cubie_a5e_e906_overlay
   ```

4. Reboot the board to apply the new device tree:
   ```bash
   sudo reboot
   ```

---

### 5.2 Method B: Dynamic Runtime Loading via ConfigFS (Zero Reboot!)

Linux supports applying device tree overlays dynamically at runtime via Kernel ConfigFS without rebooting:

```bash
# 1. Mount configfs (if not already mounted)
sudo mount -t configfs none /sys/kernel/config 2>/dev/null || true

# 2. Create an overlay directory in configfs
sudo mkdir -p /sys/kernel/config/device-tree/overlays/e906

# 3. Stream the compiled DTBO into the dtbo attribute
sudo cat cubie_a5e_e906_overlay.dtbo | sudo tee /sys/kernel/config/device-tree/overlays/e906/dtbo

# 4. Verify that the overlay was applied successfully
cat /sys/kernel/config/device-tree/overlays/e906/status
# Expected output: "applied"
```

To remove or unload the overlay dynamically at runtime:
```bash
sudo rmdir /sys/kernel/config/device-tree/overlays/e906
```

---

### 5.3 Method C: Loading via `dtoverlay` CLI Tool

If your board runs Radxa OS or Armbian with the `dtoverlay` tool installed:
```bash
# Apply overlay immediately
sudo dtoverlay cubie_a5e_e906_overlay.dtbo

# Verify active overlays
sudo dtoverlay -l
```

---

### 5.4 Verifying Device Tree Application in Linux

Before starting the coprocessor, verify that the Linux kernel applied the resource partitioning:

1. **Verify Reserved Memory Carveout**:
   ```bash
   ls /proc/device-tree/reserved-memory/
   ```
   The list contains `riscvsram0@7280000`, `vdev@48000000` and `dram@48100000`. These are host addresses, and
   so are the ranges in `/proc/iomem`; SRAM Space 0 is `07280000-072bffff` in host addresses. `0x3FFC0000` and
   `0x40000000` are E906 core addresses and never appear on the Linux side
   (`targets/allwinner_e906/include/memory_map.h`).

2. **Verify Linux Released Peripheral Control**:
   Check that the E906 peripherals are bound to `generic-uio` and `spi0` is disabled in the active Linux device tree:
   ```bash
   cat /proc/device-tree/soc/spi@4026000/compatible      # SPI1
   cat /proc/device-tree/soc/serial@2500c00/compatible   # UART3
   cat /proc/device-tree/soc/i2c@2502400/compatible      # I2C1 (TWI1)
   # Output of each: "generic-uio"

   cat /proc/device-tree/soc/spi@4025000/status          # SPI0
   # Output: "disabled"
   ```

3. **Verify RemoteProc Driver Registration**:
   ```bash
   ls -la /sys/class/remoteproc/
   cat /sys/class/remoteproc/remoteproc0/name
   # Output will show the sunxi E906 remoteproc instance
   ```

---

### 5.5 Deploy Firmware & Start the XuanTie E906

1. Copy the compiled E906 coprocessor ELF to `/lib/firmware/`:
   ```bash
   sudo cp e906_coprocessor.elf /lib/firmware/e906_coprocessor.elf
   ```

2. Point the RemoteProc subsystem to the firmware:
   ```bash
   # Stop coprocessor if previously running
   if [ "$(cat /sys/class/remoteproc/remoteproc0/state)" = "running" ]; then
       echo stop | sudo tee /sys/class/remoteproc/remoteproc0/state
   fi

   # Select firmware file
   echo e906_coprocessor.elf | sudo tee /sys/class/remoteproc/remoteproc0/firmware

   # Boot XuanTie E906 RISC-V core
   echo start | sudo tee /sys/class/remoteproc/remoteproc0/state
   ```

3. Confirm execution state:
   ```bash
   cat /sys/class/remoteproc/remoteproc0/state
   # Output: "running"
   ```

4. Read live boot diagnostics directly from kernel debugfs:
   ```bash
   sudo cat /sys/kernel/debug/remoteproc/remoteproc0/trace0
   ```
   The boot line printed by `platform_init()` (`targets/allwinner_e906/src/platform.cpp`):
   ```text
   AbstractX on XuanTie E906
   ```

---

## 6. Running the Flight Application

Launch `e906_rpmsg_studio_bridge` on the Cortex-A55 Linux host, with the address of the workstation that runs Studio:
```bash
sudo ./e906_rpmsg_studio_bridge --udp-host <workstation-ip> --udp-port 9870
```

The program opens the RPMsg endpoints through `/dev/rpmsg_ctrl0`, drives the IMU, compass and GPS through the E906, and sends telemetry and the E906 trace to UDP `:9870`. `gps_imu_app` built for Linux does not use the E906: its back end opens `spidev` and `i2c-dev` (`targets/linux/src/io_processor.cpp`).

---

## 7. Connecting Visualizers

Connect the visualization tools from your workstation over the local network:

```bash
# Replace 192.168.1.100 with your Cubie A5E IP address
python3 apps/gps_imu_app/tools/flight_display.py --host 192.168.1.100 --port 9870
python3 tools/visualizer/abstractx_studio.py --host 192.168.1.100 --port 9870
```
