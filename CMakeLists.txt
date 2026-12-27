cmake_minimum_required(VERSION 3.20)

# Determine Target Platform (host, e906, pico2w, esp32p4)
if(NOT DEFINED ABSTRACTX_TARGET)
    if(CMAKE_SYSTEM_NAME STREQUAL "Generic" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "riscv")
        set(ABSTRACTX_TARGET "e906")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Generic" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm")
        set(ABSTRACTX_TARGET "pico2w")
    else()
        set(ABSTRACTX_TARGET "host")
    endif()
endif()

if(ABSTRACTX_TARGET STREQUAL "pico2w")
    include(targets/pico2w_rp2350/pico_sdk_import.cmake)
endif()

project(AbstractX VERSION 1.0.0 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# @impl [SPEC-BUILD-03] docs/DESIGN_SPECIFICATION.md (bare metal only; a cross-built Linux host is hosted)
if(CMAKE_CROSSCOMPILING AND NOT ABSTRACTX_TARGET STREQUAL "host")
    add_compile_options(
        $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
        $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
        $<$<COMPILE_LANGUAGE:CXX>:-fno-threadsafe-statics>
        $<$<COMPILE_LANGUAGE:CXX>:-fno-use-cxa-atexit>
    )
endif()

if(ABSTRACTX_TARGET STREQUAL "e907")
    message(DEPRECATION "ABSTRACTX_TARGET=e907 is a legacy alias; use e906")
    set(ABSTRACTX_TARGET "e906")
endif()

message(STATUS "AbstractX Build Target: ${ABSTRACTX_TARGET}")

# 1. Third-Party Dependencies (ETL, etc.)
add_subdirectory(third_party)

# First-party C++ warnings (everything added below; third_party above is exempt).
# @impl [SPEC-AUDIT-15] docs/SPECTRACE.md
# ABSTRACTX_WERROR stays OFF until the first warning cleanup is done, then CI turns it on.
option(ABSTRACTX_WERROR "Treat first-party C++ warnings as errors" OFF)
add_compile_options(
    "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wshadow;-Wconversion;-Wsign-conversion>"
    "$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<BOOL:${ABSTRACTX_WERROR}>>:-Werror>"
)

# 2. Core AbstractX Library with Master Runtime
add_library(abstractx_core STATIC
    src/runtime.cpp
    src/default_event_buffers.cpp
    src/wake.cpp
    src/executor.cpp
    src/cancel.cpp
)
target_include_directories(abstractx_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(abstractx_core PUBLIC cxx_std_20)
target_link_libraries(abstractx_core PUBLIC etl)
# @impl [SPEC-E906-BENCH-09] apps/e906_bench/SPECIFICATION.md (stamps cost cycles: never on for a timing row)
option(ABX_STEP_PROFILE "Cycles per phase of abstractx::step(), bench builds only" OFF)
if(ABX_STEP_PROFILE)
    target_compile_definitions(abstractx_core PUBLIC ABX_STEP_PROFILE=1)
endif()

if(NOT CMAKE_CROSSCOMPILING)
    find_package(Threads)
    if(TARGET Threads::Threads)
        target_link_libraries(abstractx_core PUBLIC Threads::Threads)
    endif()
endif()

# 3. Hardware Abstraction Layer & Target BSPs
add_subdirectory(targets)

# OS loops that drive AbstractX from outside the core ([SPEC-ARCH-15], [SPEC-ARCH-16])
add_subdirectory(hosts)

# Application Library (prototype chip drivers, AGENTS.md section 14)
# @impl [SPEC-ARCH-12] docs/DESIGN_SPECIFICATION.md
add_subdirectory(applib)


# Standalone: everything. As a subproject: the runtime, HAL and applib only.
# @impl [SPEC-BUILD-04] docs/DESIGN_SPECIFICATION.md
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_abx_is_top_level ON)
else()
    set(_abx_is_top_level OFF)
endif()
option(ABSTRACTX_BUILD_APPS_AND_TESTS "Build AbstractX's apps, examples, simulations and tests" ${_abx_is_top_level})

# 3. Applications & Deployable Binaries
if(ABSTRACTX_BUILD_APPS_AND_TESTS)
    add_subdirectory(apps)
endif()

# 4. Host Simulation & Examples (Only when building for host)
if(ABSTRACTX_BUILD_APPS_AND_TESTS AND ABSTRACTX_TARGET STREQUAL "host")
    enable_testing()

    add_custom_target(test-all
        COMMENT "Running the complete simulation regression suite"
        VERBATIM
    )

    add_subdirectory(sim)
    add_subdirectory(examples)
    add_subdirectory(tests)

    # [SPEC-AUDIT-17] ctest builds first: no test runs a stale binary (review G-1)
    # @impl [SPEC-AUDIT-17] docs/SPECTRACE.md (ctest builds first)
    add_test(NAME build_tree COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --parallel)
    set_tests_properties(build_tree PROPERTIES FIXTURES_SETUP abx_build)
    # sim/, examples/ and tests/ mark their own tests FIXTURES_REQUIRED abx_build (a directory may
    # only set properties on its own tests before CMake 3.28).
endif()

# Custom helper to describe our targets
add_custom_target(info
    COMMAND ${CMAKE_COMMAND} -E echo "======================================================================="
    COMMAND ${CMAKE_COMMAND} -E echo "                   AbstractX Modern CMake Build System                 "
    COMMAND ${CMAKE_COMMAND} -E echo "======================================================================="
    COMMAND ${CMAKE_COMMAND} -E echo " cmake -B build_host -DABSTRACTX_TARGET=host : Configure Host Build & Simulation"
    COMMAND ${CMAKE_COMMAND} -E echo " cmake -B build_e906 --preset e906           : Configure XuanTie E906 Firmware"
    COMMAND ${CMAKE_COMMAND} -E echo " cmake -B build_pico2w --preset pico2w       : Configure Pico 2 W Firmware"
    COMMAND ${CMAKE_COMMAND} -E echo " cmake --build <dir>                         : Build Target Binaries"
    COMMAND ${CMAKE_COMMAND} -E echo "======================================================================="
    VERBATIM
)

