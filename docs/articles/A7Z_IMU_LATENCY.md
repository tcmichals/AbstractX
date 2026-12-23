# How the IMU path on the Cubie A7Z got faster

Measured on 2026-12-23. An IMU sample now reaches the Linux flight thread in 57 us instead of 130 us. With seven of the
eight Linux cores fully loaded it still takes 57 us, where it took 169 us before.

| 4 kHz, IMU only, `performance` governor | Before (typical / worst) | Now (typical / worst) |
| :--- | :--- | :--- |
| Linux idle | 130 / 167 us | **57 / 69 us** |
| 7 of 8 cores loaded | 169 / 313 us | **57 / 90 us** |

"Typical" is the median. The time runs from the IMU's data-ready edge until the Linux thread holds the data. Both
processors read the same 24 MHz counter, so the two ends are directly comparable.

## The path

The E902 is a small 200 MHz processor inside the A733 chip, next to the Linux cores. It reads the sensors, so Linux
does not have to react to every interrupt.

```
IMU data-ready edge -> E902 interrupt -> SPI read -> E902 coroutine -> hand-over -> Linux thread
                       |------------ fixes 1 and 2 ------------|       |- fix 3 -|
```

## Fix 1: no 64-bit division when reading the clock

The E902 has no 64-bit divide instruction. Turning the counter into microseconds used a software routine that takes
about 2,000 cycles, or 10 us, and it ran several times per sample.

`hal/tick_math.hpp` now gets the same exact result from three 32-bit divisions, which the hardware does.

| 8 kHz, Linux idle | Before (typical / worst) | After (typical / worst) |
| :--- | :--- | :--- |
| Edge to E902 coroutine | 81 / 154 us | 59 / 84 us |
| Edge to Linux thread | 119 / 227 us | 91 to 95 / 132 us |

## Fix 2: copy words, not bytes

The C library's `memcpy` for this processor copies one byte at a time, and each sample is copied several times.
`targets/allwinner_e902/src/mem.c` copies four bytes at a time wherever both addresses allow it. `memset` got the same change.

`tools/profile_report.py` found this one. With the full sensor firmware (`inav_e902`: IMU at 4 kHz, compass and GPS):

| | Before | After |
| :--- | :--- | :--- |
| E902 busy | 36.0 % | 21.7 % |
| Time in `memcpy` and `memset` | 12.5 % | 3.7 % |
| Coroutine run, typical | 13.3 us | 4.6 us |

Edge to E902 coroutine at 8 kHz went from 59 to 43 us, and edge to Linux thread from 91 to 95 us down to 69 us.

## Fix 3: shared memory instead of messages

**What was slow.** The E902 sent each sample as an RPMsg message, the kernel's standard way to talk to a second
processor. Each message rings an interrupt on Linux. The kernel then finishes the work in a normal-priority worker,
which has to compete with everything else that is running. The flight thread has real-time priority, but it waits for
that worker.

**What the shared memory is.** The A733 has on-chip memory (SRAM A2) that both the E902 and the Linux cores can read and
write. We use 4 KB of it, at address `0x73000`, as a ring of 64 slots of 64 bytes. The E902 writes each new sample into
the next slot, and the Linux thread reads it straight from there. The kernel is not involved in passing the sample.

**How a half-written sample is caught.** Each slot has a sample number and a checksum:

1. The E902 clears the number, writes the data and the checksum, and writes the number last.
2. Linux checks the number, copies the data, checks the number again, then compares the checksum.

**The cost.** Nothing wakes the reader, so it looks every 20 us. That uses 6 % of one core idle and 9 % loaded, and adds
up to 20 us to each sample.

| 4 kHz, edge to Linux thread | RPMsg (typical / worst) | Late | Shared memory (typical / worst) | Late |
| :--- | :--- | ---: | :--- | ---: |
| `performance`, idle | 72 / 101 us | 0 | 57 / 69 us | 0 |
| `performance`, 7 cores loaded | 139 / 648 us | 24 | 57 / 90 us | 0 |
| `schedutil`, idle | 101 / 188 us | 0 | 57 / 74 us | 0 |
| `schedutil`, 7 cores loaded | 146 / 390 us | 44 | 57 / 93 us | 0 |

"Late" counts samples, of 16,000, that arrived more than one period (248 us) after their edge. At 8 kHz with seven cores
loaded, 7,360 of 32,000 were late through RPMsg and none through shared memory. No sample was lost on either path, and
the ring had no torn or overwritten slot.

## Where the 57 us goes

About 42 us is the E902: interrupt, SPI read and coroutine. The other 14 us or so is the hand-over, and most of that is
the wait for the reader's next look.

## CPU speed and temperature

`schedutil`, the default, changes CPU speed with load. That made the RPMsg path slower, but not the shared-memory path,
so the A7Z can keep its normal speed control. Switching the chip's heat slowdown on by hand (2,002 to 1,794 MHz and
1,794 to 1,508 MHz) made no difference to the shared-memory path either: 57 us typical, 69 us worst.

The chip was at 49 to 50 C, and 55 C at most after short loads. Its own slowdown starts at 70 C.

## Compared with Linux reading the IMU itself

A plain Linux program reading the IMU over SPI took 52 us idle, slightly less than the E902 path. With seven cores loaded
it took 103 us (worst 322 us), and at 8 kHz it lost 23 of 40,000 samples. The E902 path stays at 57 us and lost none.

## What is not proven yet

* The runs were 4 to 6 seconds each, and most were done once. A long run is still needed, also for temperature.
* The shared-memory runs had only the IMU on the E902. GPS and compass were not running.
* The ring is a prototype that Linux opens through `/dev/mem` as root. A product needs its own device tree entry.
* INAV does not use the ring yet.
* The E906 (Cubie A5E) shares fix 1. It builds, but has not been run.

## Repeat it

Firmware: `apps/imu_latency_app` (`imu_latency_4k`, `imu_latency_ring_4k`, and the same for 8 kHz). Linux program:
`tests/board/imu_latency.cpp`, run as `imu_latency ring 4 7 4` for the ring at 4 kHz on core 7 for 4 seconds, or with
`e902` for RPMsg. All raw results are in `engineering_log.md` under 2026-12-23; the ring is specified in
[`[SPEC-IMULAT-02]`](../../apps/imu_latency_app/SPECIFICATION.md).
