/* Allwinner A733 addresses used by the E902 firmware (same as the host's, except SRAM A2).
 * @impl [SPEC-E902-MEM-01] targets/allwinner_e902/SPECIFICATION.md */
#pragma once

#include <stdint.h>

/* Linux RPMsg vrings and buffers: SRAM A2, never DRAM */
#define E902_RPMSG_POOL_BASE    0x40024000U
#define E902_RPMSG_POOL_HOST_PA 0x00064000U
#define E902_RPMSG_POOL_SIZE    0x0000E000U /* 56 KB; the vrings and buffers use the first 32 KB */
#define E902_FLIGHT_SHM_BASE    0x40032000U /* host 0x72000, 8 KB: abstractx::shm::Window, [SPEC-SHM-01] */
#define E902_SAMPLE_RING_BASE   0x40033000U /* host 0x73000, inside the flight window: imu_latency_app only, [SPEC-IMULAT-02] */

#define E902_S_SPI0_BASE        0x07092000U
#define E902_SPI2_BASE          0x02542000U
#define TWI7_BASE               0x02517000U
#define UART4_BASE              0x02504000U
#define E902_SYSCNT_BASE        0x08010000U /* TIMESTAMP_STA: 24 MHz system counter, low then high word */
#define E902_PB_DAT_REG         0x02000110U /* A733 main PIO: 0x80 + 0x80 * bank (PB = 1) + 0x10 */
