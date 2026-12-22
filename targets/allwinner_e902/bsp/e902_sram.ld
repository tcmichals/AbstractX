/*
 * XuanTie E902: 128 KB of SRAM A2 (host 0x44000-0x63fff). The Linux RPMsg pool follows.
 * @impl [SPEC-E902-MEM-01] targets/allwinner_e902/SPECIFICATION.md
 */
OUTPUT_ARCH("riscv")
ENTRY(_start)

MEMORY
{
    SRAM (rwx) : ORIGIN = 0x40004000, LENGTH = 128K
}

SECTIONS
{
    .text : ALIGN(64)
    {
        KEEP(*(.vectors))
        *(.text .text.* .fastcode .fastcode.*)
    } > SRAM
    .rodata : ALIGN(8) { *(.rodata .rodata.* .srodata .srodata.*) } > SRAM
    .init_array : ALIGN(4)
    {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN(__preinit_array_end = .);
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) .init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } > SRAM
    .resource_table : ALIGN(8) { KEEP(*(.resource_table*)) } > SRAM
    .data : ALIGN(8)
    {
        PROVIDE(__global_pointer$ = . + 0x800);
        *(.data .data.* .sdata .sdata.*)
        . = ALIGN(4);
    } > SRAM
    .bss (NOLOAD) : ALIGN(8)
    {
        _sbss = .;
        *(.sbss .sbss.* .bss .bss.* .sram_c .sram_c.* COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > SRAM
    .trace_buffer (NOLOAD) : ALIGN(4) { KEEP(*(.trace_buffer*)) } > SRAM
    .stack (NOLOAD) : ALIGN(16)
    {
        _stack_bottom = .;
        . += 0x2000;
        _stack_top = .;
    } > SRAM

    /DISCARD/ : { *(.eh_frame .eh_frame_hdr .comment .note.gnu.build-id) }
}
