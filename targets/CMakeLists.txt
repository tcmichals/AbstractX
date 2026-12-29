# @impl [SPEC-TGT-01] targets/SPECIFICATION.md (one target per build)
# targets/CMakeLists.txt
# ---------------------
# Select and build appropriate Target HAL & BSP

if(ABSTRACTX_TARGET STREQUAL "e906" OR ABSTRACTX_TARGET STREQUAL "e907")
    add_subdirectory(allwinner_e906)
elseif(ABSTRACTX_TARGET STREQUAL "e902")
    add_subdirectory(allwinner_e902)
elseif(ABSTRACTX_TARGET STREQUAL "pico2w")
    add_subdirectory(pico2w_rp2350)
elseif(ABSTRACTX_TARGET STREQUAL "esp32p4")
    add_subdirectory(esp32p4)
elseif(ABSTRACTX_TARGET STREQUAL "zynq7000")
    add_subdirectory(zynq7000)
else()
    # Default to unified Linux target for workstation builds, tests, and SBCs
    add_subdirectory(linux)
endif()
