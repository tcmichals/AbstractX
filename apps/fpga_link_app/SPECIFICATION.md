# FPGA link test (`apps/fpga_link_app`)

### `[SPEC-E902-APP-02]` Link test and TLP path from Linux to the FPGA
* **Requirement**: at start, 20,000 times (it stops at 100 lost replies) write a pseudo-random value to the FPGA's scratch register and read it back; then once a second.
  Print to trace0: good, wrong and lost replies, the longest round trip, interrupts, and every error counter.
* **Requirement**: TLPs from Linux (`abstractx-tlp`) go to the FPGA unchanged and the answers go back. Tag `0xFF` is the firmware's own.
  At most 8 TLPs can wait; more are dropped and counted, so the Linux side must wait for answers (`abstractx-fpga` [SPEC-FAB-13]).
* **Requirement**: until a Linux program connects, the board LEDs show: 0 running, 1 blinks each second, 2 an interrupt was seen, 3 an
  error was counted. After that they belong to Linux.
* **Wiring**: `docs/tier3_targets/hardware/CUBIE_A7Z_E902_WIRING.md`. The FPGA needs `abstractx-fpga`'s `tang_nano20k_link`.
* **Verified by**: `e902-build-layout`. On a Cubie A7Z with a Tang Nano 20K, 2026-12-24: 20,001 of 20,001 good at 10 MHz, twice, longest round trip 0.42 ms. With the link run by the SPI interrupt ([SPEC-E902-FPGA-01]): 20,004 of 20,004 good, 0.23 ms.
* **Implementation Target**: `apps/fpga_link_app/src/main.cpp`
