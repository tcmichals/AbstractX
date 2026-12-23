# targets/allwinner_e902: XuanTie E902 (A733)
set(E906_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../allwinner_e906)

add_library(abstractx_target_e902 STATIC
    bsp/startup.S
    src/atomics.c
    src/crash.cpp
    src/mem.c
    src/ports.cpp
    src/spi.cpp
    src/io_processor.cpp
    # The E906's source, compiled for this core ([SPEC-E902-ARCH-01]); differences: hal/soc.hpp
    ${E906_DIR}/bsp/resource_table.c
    ${E906_DIR}/src/dma.cpp
    ${E906_DIR}/src/dma_selftest.cpp
    ${E906_DIR}/src/driver_wait.cpp
    ${E906_DIR}/src/gpio_irq.cpp
    ${E906_DIR}/src/i2c.cpp
    ${E906_DIR}/src/irq_dispatcher.cpp
    ${E906_DIR}/src/msgbox.cpp
    ${E906_DIR}/src/platform.cpp
    ${E906_DIR}/src/rpmsg.cpp
    ${E906_DIR}/src/rpmsg_endpoints.cpp
    ${E906_DIR}/src/timer.cpp
    ${E906_DIR}/src/trace.cpp
    ${E906_DIR}/src/uart.cpp
)
set_source_files_properties(src/atomics.c PROPERTIES COMPILE_OPTIONS "-fno-builtin")
set_source_files_properties(src/mem.c PROPERTIES COMPILE_OPTIONS "-fno-builtin;-fno-tree-loop-distribute-patterns;-O2")
# This target's memory_map.h and hal/*.hpp must win over the E906's.
target_include_directories(abstractx_target_e902 PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include/hal
    ${E906_DIR}/include
    ${E906_DIR}/include/hal
)
target_link_libraries(abstractx_target_e902 PUBLIC abstractx_core etl)
target_sources(abstractx_target_e902 INTERFACE ${E906_DIR}/src/no_heap.cpp)

if(NOT DEFINED ABSTRACTX_IO_PENDING_TAGS)
    set(ABSTRACTX_IO_PENDING_TAGS 32)   # 256 would take 33 KB of the 128 KB SRAM
endif()
if(NOT DEFINED ABSTRACTX_CORO_POOL_SIZE)
    set(ABSTRACTX_CORO_POOL_SIZE 6144)   # as the E906: 4,992 B worst case
endif()
target_compile_definitions(abstractx_core PUBLIC
    ABSTRACTX_CORO_POOL_SIZE=${ABSTRACTX_CORO_POOL_SIZE}
    ABSTRACTX_IO_PENDING_TAGS=${ABSTRACTX_IO_PENDING_TAGS}
    ABSTRACTX_STATIC_TRACE_PACKETS=0
    ABSTRACTX_TLP_RING_CAPACITY=8
)
target_compile_definitions(abstractx_target_e902 PUBLIC
    TARGET_ALLWINNER_E902=1
    ETL_NO_CHECKS=1
    CONFIG_RPROC_RPMSG=1
)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
string(REGEX REPLACE "objcopy$" "readelf" _e902_readelf "${CMAKE_OBJCOPY}")
set(E902_READELF "${_e902_readelf}" CACHE INTERNAL "readelf for the E902 layout check")
set(E902_PYTHON3 "${Python3_EXECUTABLE}" CACHE INTERNAL "python3 for the E902 checks")
set(E902_LDSCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/bsp/e902_sram.ld" CACHE INTERNAL "E902 linker script")
# PROJECT_SOURCE_DIR would be the caller's project when another repository adds this one
set(E902_TOOLS_DIR "${PROJECT_SOURCE_DIR}/tools" CACHE INTERNAL "AbstractX tools")

# Link `target` as an E902 image; fails on a segment outside the window or a heap symbol.
# @impl [SPEC-E902-MEM-01] targets/allwinner_e902/SPECIFICATION.md
function(abstractx_e902_firmware target)
    target_link_libraries(${target} PRIVATE abstractx_target_e902 m)
    target_link_options(${target} PRIVATE "-T${E902_LDSCRIPT}" -Wl,-Map=${target}.map -nostartfiles)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${E902_PYTHON3} ${E902_TOOLS_DIR}/check_e906_layout.py --core e902
                --readelf ${E902_READELF} $<TARGET_FILE:${target}>
        COMMAND ${E902_PYTHON3} ${E902_TOOLS_DIR}/track_memory_footprint.py
                --elf $<TARGET_FILE:${target}>
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
        VERBATIM
    )
endfunction()
