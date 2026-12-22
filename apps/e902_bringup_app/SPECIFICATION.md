# E902 bring-up application (`apps/e902_bringup_app`)

### `[SPEC-E902-APP-01]` First board test
* **Requirement**: once a second, print to trace0: seconds since start, the IMU's WHO_AM_I (`0x47` for an
  ICM-42688-P), the four bytes a dual-lane read from the FPGA returned, the address the compass answers at (`1e` or `0d`), bytes received from the GPS, data-ready
  edges, core cycles in that second (200000 kcycles if the timer runs at 26 MHz and the core at 200 MHz),
  the interrupt count of every line used, and whether the GPS is received by DMA (`gps dma=1`) or by
  interrupt (`gps dma=0`, [SPEC-E902-HAL-04]) with the counts of the two DMA lines. A failed transfer prints
  its status, never a value.
* **Wiring**: `docs/tier3_targets/hardware/CUBIE_A7Z_E902_WIRING.md`
* **Use**: the first image to run on the A7Z. Read it with `cat /sys/kernel/debug/remoteproc/remoteproc0/trace0`.
* **Verified by**: `e902-build-layout`
* **Implementation Target**: `apps/e902_bringup_app/src/main.cpp`
