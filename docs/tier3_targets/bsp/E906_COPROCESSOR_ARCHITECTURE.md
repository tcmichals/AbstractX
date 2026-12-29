# E906 Co-Processor: Overview

One page for a first look. The requirements are in [`targets/allwinner_e906/SPECIFICATION.md`](../../../targets/allwinner_e906/SPECIFICATION.md), the
design common to all targets in [`targets/SPECIFICATION.md`](../../../targets/SPECIFICATION.md).

The Allwinner T527 has a small RISC-V core, the XuanTie E906, beside its Linux cores. Linux loads a program into it with remoteproc.
That program owns SPI1, I2C1 (TWI1) and UART3 of the 40-pin header, so Linux is not involved in a transfer. The A733 has an
E902 instead: [`targets/allwinner_e902/SPECIFICATION.md`](../../../targets/allwinner_e902/SPECIFICATION.md).

```mermaid
sequenceDiagram
    participant S as Sensor
    participant I as Interrupt handler (CLIC)
    participant D as Dispatcher
    participant C as Coroutine on the E906
    participant L as Linux
    S->>I: data-ready edge, then DMA done
    I->>D: store result, post coroutine
    D->>C: step() resumes it
    C->>L: packets and trace over RPMsg, message box interrupt
```

| Topic | Fact | Requirement |
| :--- | :--- | :--- |
| Interrupts | CLIC at `0xE0800000`; there is no PLIC | `[SPEC-E906-IRQ-01]` |
| Code, data, stack | first 192 KB of SRAM Space 0 at `0x3FFC0000`; no DRAM | `[SPEC-E906-MEM-01]` |
| Shared with Linux | RPMsg pool in SRAM Space 1, from `0x40020000` | `[SPEC-E906-MEM-01]` |
| Endpoints | 1024 packets, 1025 trace, 1026 MicroPython | `[SPEC-E906-IPC-04]` |
| Sleep | `wfi`; the core timer is set to the next deadline | `[SPEC-E906-IRQ-01]`, `[SPEC-E906-IRQ-05]` |
| Who owns the pins | the device tree overlay binds the controllers to `generic-uio` | `[SPEC-TGT-07]` |
| Under FreeRTOS | FreeRTOS owns the core timer | `[SPEC-E906-RTOS-03]` |
