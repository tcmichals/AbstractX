# XuanTie E902 (Allwinner A733): RV32EMC, 16 registers, no FPU, no A extension.
# @impl [SPEC-E902-ARCH-01] targets/allwinner_e902/SPECIFICATION.md
set(ABX_RISCV_ARCH_FLAGS "-march=rv32emc_zicsr_zifencei -mabi=ilp32e -mcmodel=medany")
include("${CMAKE_CURRENT_LIST_DIR}/riscv-none-elf.cmake")
