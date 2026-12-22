/*
 * XuanTie E902 (RV32E: x0..x15 only, no FPU) reset entry and trap entry.
 * Same rules as the E906's bsp/startup.S, with the smaller register file.
 * @impl [SPEC-E902-ARCH-01] targets/allwinner_e902/SPECIFICATION.md
 */
#define FRAME 80   /* include/hal/crash.hpp */

    .section .vectors, "ax", @progbits
    .global _start
    .type _start, @function
_start:
    csrw mie, zero
    la   sp, _stack_top
.option push
.option norelax
    la   gp, __global_pointer$
.option pop
    la   t0, trap_entry
    ori  t0, t0, 3              /* MODE = 3: T-Head CLIC, non-vectored */
    csrw mtvec, t0
    /* remoteproc loads .data in place; only .bss needs work */
    la   a0, _sbss
    la   a1, _ebss
1:  bgeu a0, a1, 2f
    sw   zero, 0(a0)
    addi a0, a0, 4
    j    1b
2:  call __libc_init_array
    call main
3:  wfi
    j    3b
    .size _start, . - _start

    .balign 64
    .type trap_entry, @function
trap_entry:
    addi sp, sp, -FRAME
    sw   ra, 0(sp)
    sw   t0, 16(sp)
    sw   t1, 20(sp)
    sw   t2, 24(sp)
    sw   a0, 36(sp)
    sw   a1, 40(sp)
    sw   a2, 44(sp)
    sw   a3, 48(sp)
    sw   a4, 52(sp)
    sw   a5, 56(sp)
    csrr a1, mepc
    sw   a1, 60(sp)
    csrr t0, mstatus
    sw   t0, 72(sp)
    csrr a0, mcause
    sw   a0, 64(sp)
    bltz a0, 1f

    /* Exception: complete the frame, report, stop */
    sw   gp, 8(sp)
    sw   tp, 12(sp)
    sw   s0, 28(sp)
    sw   s1, 32(sp)
    addi t0, sp, FRAME
    sw   t0, 4(sp)
    csrr t0, mtval
    sw   t0, 68(sp)
    mv   a0, sp
    call hal_crash_dispatcher
0:  wfi
    j    0b

1:  call riscv_trap_dispatcher  /* (mcause, mepc) */
    lw   t0, 72(sp)
    csrw mstatus, t0
    lw   t0, 60(sp)
    /* As on the E906: an interrupt on the idle wfi returns past it, except a profiler sample taken
     * while still asleep. @impl [SPEC-E906-IRQ-06] targets/allwinner_e906/SPECIFICATION.md */
    la   a0, g_irq_sample_only
    lw   t2, 0(a0)
    sw   zero, 0(a0)
    la   t1, e906_idle_wfi
    la   a0, g_idle_sleeping
    beqz t2, 2f
    lw   t2, 0(a0)
    beqz t2, 3f
    addi a0, t1, 4
    bne  t0, a0, 3f
    mv   t0, t1
    j    3f
2:  sw   zero, 0(a0)
    bne  t0, t1, 3f
    addi t0, t0, 4
3:  csrw mepc, t0
    lw   ra, 0(sp)
    lw   t0, 16(sp)
    lw   t1, 20(sp)
    lw   t2, 24(sp)
    lw   a0, 36(sp)
    lw   a1, 40(sp)
    lw   a2, 44(sp)
    lw   a3, 48(sp)
    lw   a4, 52(sp)
    lw   a5, 56(sp)
    addi sp, sp, FRAME
    mret
    .size trap_entry, . - trap_entry
