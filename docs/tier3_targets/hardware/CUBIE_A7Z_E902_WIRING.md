# Radxa Cubie A7Z v2: IMU, GPS, compass and FPGA wiring for the E902

All devices belong to the XuanTie E902 (`targets/allwinner_e902`). Pins are from the A7Z v2.00
schematic, page 14; signals are 3.3 V. Not tried on a board yet. The mux is set by the cubie-a5e overlay
`cubie-a7z-flight-e902.dtso`: if this page and the overlay differ, the overlay is right.

Wire with the board powered off. **Pins 2 and 4 are 5 V.** Not valid on the A7A.

## IMU: ICM-42688-P (SPI)

| IMU pin | Header pin | Signal |
|---|---|---|
| VCC / 3V3 | **1** (or 17) | 3.3 V |
| GND | **20** (or any GND) | ground |
| SCLK (SCL) | **22** | PL5 |
| SDI / MOSI (SDA) | **13** | PL6, board to IMU |
| SDO / MISO (AD0) | **15** | PL7, IMU to board |
| CS | **36** | PB4 |
| INT1 | **33** | PM3, data ready |

INT2 and FSYNC stay unconnected. Do not use the header's own SPI1 pins (19, 21, 23, 24).

## GPS puck: NEO-M8N (UART, 9600 baud) and compass (I2C)

| GPS wire | Header pin | Signal |
|---|---|---|
| VCC | **2** (or 4) | 5 V, if the puck takes 5 V |
| GND | **6** (or any GND) | ground |
| TX (data from the GPS) | **18** | PJ25, UART4 RX |
| RX | **16** | PJ24, UART4 TX |
| Compass SDA | **3** | PJ23, TWI7 |
| Compass SCL | **5** | PJ22, TWI7 (**not 4: that is 5 V**) |

On the A5E the puck's green and yellow wires were swapped. No bytes: swap 16 and 18.

## FPGA: Tang Nano 20K (SPI, command byte single lane, data dual lane)

| FPGA signal | Header pin | Signal | Nano 20K pin |
|---|---|---|---|
| CS | **7** | PB0 | 27 |
| CLK | **11** | PB1 | 28 |
| IO0 | **29** | PB2 | 25 |
| IO1 | **31** | PB3 | 26 |
| INT_REQ | **37** | PM4 | 29 |
| GND | **39**, better two wires | ground | any GND |

The ground wire is needed even when both boards share a USB ground: without it 10 MHz did not work (2026-12-24). The FPGA board has its own supply.
Design and pins: `abstractx-fpga`, `hw/tang_nano20k/SPECIFICATION.md` [SPEC-TN20K-04]. Test program: `apps/fpga_link_app`.

In dual mode both data wires carry data in one direction at a time.

## Check

Load `e902_bringup_app` and read `trace0`: `imu=47` means the IMU is wired correctly, `imu=ff` or `imu=00`
means it does not answer (check MOSI/MISO first), `compass=1e` (HMC5883L) or `compass=0d` (QMC5883L), and `gps=` counts received bytes.
