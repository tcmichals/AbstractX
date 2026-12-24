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
so with the E902 reading the IMU, the A7Z can keep its normal speed control. When Linux reads the IMU itself, speed
changes cost samples (next section). Switching the chip's heat slowdown on by hand (2,002 to 1,794 MHz and
1,794 to 1,508 MHz) made no difference to the shared-memory path either: 57 us typical, 69 us worst.

The chip was at 49 to 50 C, and 55 C at most after short loads. Its own slowdown starts at 70 C.

## Compared with Linux reading the IMU itself

**There is no fair verdict yet.** Linux still loses samples, and its setup is not finished. Until it loses none, these
numbers show what has to be fixed, not which path is better.

In a first run, a plain Linux program reading the IMU over SPI took 52 us idle, slightly less than the E902 path. With
seven cores loaded it took 103 us (worst 322 us), and at 8 kHz it lost 23 of 40,000 samples.

A second comparison, 4 seconds per run, counted the lost samples with 0, 7 and 8 cores loaded. With 8, the core that
reads the IMU is loaded too.

| Lost samples, load 0 / 7 / 8 cores | CPU speed | 4 kHz, of 16,000 | 8 kHz, of 32,000 |
| :--- | :--- | :--- | :--- |
| E902, shared memory | either | 0 / 0 / 0 | 0 / 0 / 0 |
| Plain Linux | fixed (`performance`) | 0 / 0 / 5 | 0 / 78 / 1,749 |
| Plain Linux | `schedutil` | 2,479 / 1 / 7 | 8,683 / 182 / 3,008 |
| AbstractX on Linux | fixed (`performance`) | 0 / 1 / 150 | 1 / 2,495 / 3,425 |
| AbstractX on Linux | `schedutil` | 3,309 / 1 / 292 | 8,185 / 2,685 / 2,601 |

The E902 path took 56 to 57 us typical and 157 us at worst in all 24 of its runs. Three samples arrived late, all at
8 kHz with 8 cores loaded.

### Why Linux loses samples

* **CPU speed changes.** The large losses on an idle system are gone at fixed speed. We suspect a kernel lock that is
  held during a speed change and that the SPI driver needs for every transfer. That comes from reading the code and is
  not proven.
* **Load.** Some samples are still lost at fixed speed. The cause is not known.

### What the Linux setup is missing

The kernel has `PREEMPT_RT`, a 1000 Hz tick and support for isolated cores, but the board does not use all of it yet:

| Missing | Why it matters | Planned |
| :--- | :--- | :--- |
| No core reserved for the IMU | Other work can run on the core that reads the IMU | Isolate core 7 with kernel boot options |
| All device interrupts on core 0 | The IMU's interrupts share a core with all the others | Move the IMU's GPIO and SPI interrupts to core 7 and keep the others off it |
| CPU speed follows the load | Samples are lost at each change | Fixed speed; the chip's heat protection stays on |
| No kernel tracing (`CONFIG_FTRACE`) | The remaining losses cannot be traced to their cause | A debug kernel with tracing |

None of these has been measured yet. Linux could also read through the IMU's own 2 KB buffer, as ArduPilot does. A stall
shorter than the buffer then delays samples instead of losing them.

### A lock bug in AbstractX on Linux

During these runs the A7Z stopped answering. The serial console showed one thread of the test program spinning at
real-time priority on core 7 for more than two hours.

From the code, the cause is AbstractX's own lock on Linux, which was a spin lock. The thread holding it could sleep in a
system call while a second thread, on the same core at the same priority, spun and never let it run again. A waiting
thread now has to sleep and lend its priority to the holder. That fix is released (`6e2cd8a`).

The "AbstractX on Linux" rows were measured with the old lock and have to be repeated. Whether the lock also caused lost
samples is not known. Plain Linux and the E902 do not use it.

## The flight stack on shared memory

The ring is now part of AbstractX (`[SPEC-SHM-01]`), with its own device tree entry and a small kernel driver that only wakes the
reader. INAV takes IMU, compass and GPS through it. 4 kHz, CPU speed following the load, INAV on core 7 and 7 cores busy, 3 runs of
39 seconds for each link:

| Link | Latest sample of a second | Seconds over 1 ms | Samples lost |
| :--- | :--- | :--- | :--- |
| Shared memory | 0.08 to 0.25 ms | 0 of 117 | 0 |
| RPMsg | 0.08 to 3.06 ms | 16 of 117 | 0 |

"Late" means later than the fastest sample. On an idle board both links are about 0.5 ms late, and each had one second over 1 ms. That is
not the link; the reason is not known yet.

## What is not proven yet

* The runs were 4 to 6 seconds each, and most were done once. A long run is still needed, also for temperature.
* The runs of fix 3 had only the IMU on the E902. The INAV runs had GPS and compass too, but no motors and no flight.
* On the E902, about 13 us pass between the data-ready interrupt and the start of the SPI read. That is too long, and the
  reason is not known yet.
* The E906 (Cubie A5E) shares fix 1. It builds, but has not been run.

## Repeat it

Firmware: `apps/imu_latency_app` (`imu_latency_4k`, `imu_latency_ring_4k`, and the same for 8 kHz). Linux program:
`tests/board/imu_latency.cpp`, run as `imu_latency ring 4 7 4` for the ring at 4 kHz on core 7 for 4 seconds, or with
`e902` for RPMsg. The raw results of the three fixes are in `engineering_log.md` under 2026-12-23; those of the second comparison
with Linux follow there with the lock fix. The ring is specified in
[`[SPEC-IMULAT-02]`](../../apps/imu_latency_app/SPECIFICATION.md).
