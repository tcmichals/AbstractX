# @impl [SPEC-IMULAT-01] apps/imu_latency_app/SPECIFICATION.md
if(ABSTRACTX_TARGET STREQUAL "e902")
    foreach(rate "1k:6" "4k:4" "8k:3")   # name : ICM-42688-P ODR code
        string(REPLACE ":" ";" pair ${rate})
        list(GET pair 0 name)
        list(GET pair 1 odr)
        add_executable(imu_latency_${name} src/e902.cpp)
        target_compile_definitions(imu_latency_${name} PRIVATE IMU_ODR=${odr})
        target_link_libraries(imu_latency_${name} PRIVATE abstractx_core abstractx_drivers etl)
        abstractx_e902_firmware(imu_latency_${name})
    endforeach()
elseif(ABSTRACTX_TARGET STREQUAL "host" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    # A hosted measuring tool, not app code: it lives with the board tests.
    add_executable(imu_latency ${PROJECT_SOURCE_DIR}/tests/board/imu_latency.cpp)
    target_include_directories(imu_latency PRIVATE src)
    target_link_libraries(imu_latency PRIVATE abstractx_core abstractx_drivers abstractx_target_linux etl)
endif()
