# IMU latency comparison (`apps/imu_latency_app`)

### `[SPEC-IMULAT-01]` The same IMU read by the E902 and by Linux
* **Why**: decides whether the coprocessor earns its place in front of the IMU (Cubie A7Z, Allwinner A733).
* **Requirement**: every sample is one ICM-42688-P data-ready edge followed by one 15-byte SPI read at 10 MHz, at
  1, 4 or 8 kHz. Three ways:
  1. `e902`: AbstractX auto channel on the E902, one RPMsg TLP per sample, read by a Linux thread;
  2. `linux`: that Linux thread waits on the GPIO character device and reads through `spidev` itself;
  3. `engine`: AbstractX's Linux I/O engine runs the same auto channel (`[SPEC-LINUX-GPIO-01]`).
* **One clock**: the A733 system counter, 24 MHz: `CNTVCT_EL0` on Linux, `TIMESTAMP_STA` `0x08010000` on the E902
  (A733 user manual V1.00, 5.1.7; both read the same value on Linux, 2026-12-23).
* **Stamps**: edge, data in the consumer on the core that read the sensor, data in the Linux thread. The edge stamp is
  taken by the interrupt handler, so interrupt entry is not in the latency. It shows in the edge spacing instead.
* **Report**: samples, missed edges, samples later than one period, and median, 99.9 % and worst of each latency.
* **Firmware**: `imu_latency_1k.elf`, `imu_latency_4k.elf`, `imu_latency_8k.elf`: the IMU only, no GPS or compass.
* **Verified by**: `e902-build-layout`; run by hand, results in `engineering_log.md`
* **Implementation Target**: `apps/imu_latency_app/src/e902.cpp`, `tests/board/imu_latency.cpp`

### `[SPEC-IMULAT-02]` Samples through shared memory (prototype)
* **Why**: an RPMsg message reaches a real-time Linux thread through a normal-priority kernel worker.
* **Requirement**: `imu_latency_ring_4k.elf` and `imu_latency_ring_8k.elf` write each sample into a ring of 64 slots of
  64 bytes and send no RPMsg. The writer clears the slot's sequence number, writes the data and a checksum, and writes the
  number last. The reader checks the number before and after its copy, and the checksum. Lost and torn samples are counted.
* **Place**: host `0x73000` to `0x73FFF` (E902 `0x40033000`), the unused top of the RPMsg pool; the vrings use the first
  16 KB and the buffers 16 KB more. The allocator does not know about it, so this is for measuring only: a product
  needs its own device tree node.
* **No wake-up**: the Linux thread (`imu_latency ring`) looks every 20 us. Its latency includes that wait.
* **Verified by**: `host-tests` (`sim/test_imu_ring.cpp`), `e902-build-layout`
* **Implementation Target**: `apps/imu_latency_app/src/ring.hpp`, `apps/imu_latency_app/src/e902.cpp`,
  `tests/board/imu_latency.cpp`
