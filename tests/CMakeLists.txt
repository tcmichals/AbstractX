# tests/CMakeLists.txt
# CppUTest-based SITL Unit Testing & Hardware Mock Suite
# Tests check with assert(): keep it live in Release (CMake adds -DNDEBUG there). Until
# 2026-10-28 eleven sim tests (~276 asserts) checked nothing in the default host build.
add_compile_options(-UNDEBUG)


set(CMAKE_POLICY_VERSION_MINIMUM "3.5" CACHE STRING "Allow CppUTest legacy cmake_minimum_required")
include(FetchContent)
FetchContent_Declare(
    cpputest
    GIT_REPOSITORY https://github.com/cpputest/cpputest.git
    GIT_TAG v4.0
)
set(TESTS OFF CACHE BOOL "Disable CppUTest internal tests" FORCE)
set(EXTENSIONS ON CACHE BOOL "Enable CppUTest MockSupport extensions" FORCE)
FetchContent_MakeAvailable(cpputest)

# Disable memory leak macro redefinitions when including ETL in CppUTest
add_compile_definitions(CPPUTEST_MEM_LEAK_DETECTION_DISABLED=0)

function(add_abstractx_cpputest TARGET_NAME)
    add_executable(${TARGET_NAME} ${ARGN})
    target_include_directories(${TARGET_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/targets/linux/include
    )
    target_link_libraries(${TARGET_NAME} PRIVATE
        abstractx_core
        abstractx_target_linux
        CppUTest
        CppUTestExt
    )
    add_test(NAME cpputest_${TARGET_NAME} COMMAND ${TARGET_NAME} -v)
    add_dependencies(test-all ${TARGET_NAME})
endfunction()

# [SPEC-E906-BENCH-09] cycles per phase of step()
add_abstractx_cpputest(test_step_profile
    test_main.cpp
    test_step_profile.cpp
)

add_abstractx_cpputest(test_sitl_imu
    test_main.cpp
    test_sitl_imu.cpp
)

add_abstractx_cpputest(test_sitl_gps
    test_main.cpp
    test_sitl_gps.cpp
)

add_abstractx_cpputest(test_sitl_fusion
    test_main.cpp
    test_sitl_fusion.cpp
)
target_include_directories(test_sitl_fusion PRIVATE ${CMAKE_SOURCE_DIR}/apps/gps_imu_app/include)

# Chip drivers live outside the core ([SPEC-ARCH-12])
foreach(t test_sitl_imu test_sitl_gps test_sitl_fusion)
    target_link_libraries(${t} PRIVATE abstractx_drivers)
endforeach()

add_abstractx_cpputest(test_sitl_serial_loopback
    test_main.cpp
    test_sitl_serial_loopback.cpp
)

add_abstractx_cpputest(test_ring_wraparound
    test_main.cpp
    test_ring_wraparound.cpp
)

add_abstractx_cpputest(test_coro_primitives
    test_main.cpp
    test_coro_primitives.cpp
)

add_abstractx_cpputest(test_coro_no_task_aliases
    test_main.cpp
    test_coro_no_task_aliases.cpp
)

add_abstractx_cpputest(test_reactor
    test_main.cpp
    test_reactor.cpp
)

# SpecTrace tooling ([SPEC-AUDIT-06..08]): plain python3, no pytest required.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME py_test_spectrace_matrix
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_spectrace_matrix.py)
    # [SPEC-TGT-01..04] the target specification against platform.hpp, runtime.cpp and every target
    add_test(NAME py_test_target_contract
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_target_contract.py)
    # [SPEC-PICO-CFG-01] tools/check_pico_build.py symbol checks on fixed nm listings
    add_test(NAME py_test_check_pico_build
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_check_pico_build.py)
    # [SPEC-AUDIT-13] one board address (ABSTRACTX_BOARD_IP) and the A5E identity check
    add_test(NAME py_test_board_target
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_board_target.py)
    # [SPEC-AUDIT-13] board lock: one session drives the board (lock scripts run in a local sh)
    add_test(NAME py_test_board_lock
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_board_lock.py)
    # [SPEC-AUDIT-16] block diagram renderer and ASCII box-art scan
    add_test(NAME py_test_render_diagrams
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_render_diagrams.py)
    # [SPEC-AUDIT-15] boundary_review.py wake-handshake check
    add_test(NAME py_test_boundary_review
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_boundary_review.py)
    add_test(NAME py_test_ipc_invariants
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_ipc_invariants.py)
    # [SPEC-E906-IPC-02] every overlay RPMsg pool is a firmware host window
    add_test(NAME py_test_e906_rpmsg_windows
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_e906_rpmsg_windows.py)
    # [SPEC-ARCH-10] audit_coro_contracts.py: every public await_suspend keeps its handle
    add_test(NAME py_test_coro_contracts
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_coro_contracts.py)
    # [SPEC-AUDIT-17] the audit and the gate never pass a stage that did not run
    add_test(NAME py_test_full_audit
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_full_audit.py)
    # [SPEC-ZYNQ-03] Zynq diagnostics: TLP word order (little-endian), kept TLPs, UIO lock (no board)
    add_test(NAME py_test_zynq_diagnostics
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_zynq_diagnostics.py)
    # [SPEC-E906-REPL-15] one-command board suite runner (no board)
    add_test(NAME py_test_run_e906_board_suite
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_run_e906_board_suite.py)
    # [SPEC-AUDIT-18] E906 unit-test board runner (no board)
    add_test(NAME py_test_run_e906_unit_tests
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_run_e906_unit_tests.py)
    add_test(NAME py_test_run_cocotb
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_run_cocotb.py)
    # [SPEC-E906-IPC-04] Linux-side RPMsg <-> UDP bridge (no hardware needed)
    # [SPEC-AUDIT-09] Trac tools and evidence ledger
    add_test(NAME py_test_trac
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_trac.py)
    add_test(NAME py_test_e906_rpmsg_bridge
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_e906_rpmsg_bridge.py)
    # [SPEC-E906-REPL-15] board suite decoders, raw-REPL parsing and runner (off-board)
    add_test(NAME py_test_board_suite_local
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_board_suite_local.py)
    # [SPEC-TRACE-08] runtime status decoder, checked against the C++ packet
    add_test(NAME py_test_runtime_stats_decode
             COMMAND ${CMAKE_COMMAND} -E env RUNTIME_STATS_EXE=$<TARGET_FILE:test_runtime_stats>
                     ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_runtime_stats_decode.py)
    # [SPEC-TRACE-09] [SPEC-TRACE-10] profiler / timeline decoders, checked against the C++ packets
    add_test(NAME py_test_event_streams_decode
             COMMAND ${CMAKE_COMMAND} -E env EVENT_TRACE_EXE=$<TARGET_FILE:test_event_trace>
                     ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_event_streams_decode.py)
    add_test(NAME py_test_raw_sensor_frames
             COMMAND ${CMAKE_COMMAND} -E env EVENT_TRACE_EXE=$<TARGET_FILE:test_event_trace>
                     ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_raw_sensor_frames.py)
    # [SPEC-STUDIO-20] text report of the same streams
    add_test(NAME py_test_profile_report
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_profile_report.py)
    # [SPEC-STUDIO-11] [SPEC-STUDIO-17] live profiler / timeline state (no GUI)
    add_test(NAME py_test_live_profile
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_live_profile.py)
    # [SPEC-STUDIO-*] Studio state, panels and live-vs---sim behaviour; needs pytest + imgui_bundle
    execute_process(COMMAND ${Python3_EXECUTABLE} -c "import pytest, imgui_bundle"
                    RESULT_VARIABLE _studio_deps OUTPUT_QUIET ERROR_QUIET)
    # [SPEC-AUDIT-12] pytest-based Python tests that used to run nowhere
    execute_process(COMMAND ${Python3_EXECUTABLE} -c "import pytest"
                    RESULT_VARIABLE _pytest_dep OUTPUT_QUIET ERROR_QUIET)
    if(_pytest_dep EQUAL 0)
        foreach(_t test_e906_sensor_protocol.py test_membrowse_tracking.py
                   test_spec_traceability.py test_tlp_and_ctf_schema.py)
            get_filename_component(_n ${_t} NAME_WE)
            add_test(NAME py_${_n}
                     COMMAND ${Python3_EXECUTABLE} -m pytest -q ${CMAKE_CURRENT_SOURCE_DIR}/${_t}
                     WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        endforeach()
    else()
        message(STATUS "pytest-based Python tests skipped: pytest not installed")
    endif()
    # not-in-ctest: tests/test_board_checkout.py needs a board; opt-in with ABSTRACTX_BOARD_IP ([SPEC-AUDIT-13])
    # not-in-ctest: tests/board/test_e906_planes.py runs on the board via run_board_tests.py ([SPEC-E906-REPL-15])
    # not-in-ctest: tests/board/test_e906_irq.py runs on the board via run_board_tests.py ([SPEC-E906-IRQ-01])
    # not-in-ctest: tests/board/test_e906_trace.py runs on the board via run_board_tests.py ([SPEC-TRACE-08])
    # not-in-ctest: tests/board/test_e906_bench.py runs on the board via run_board_tests.py ([SPEC-E906-BENCH-*])
    # [SPEC-E906-BENCH-02/04] benchmark collector parsing and units (off-board)
    add_test(NAME py_test_e906_bench_local
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_e906_bench_local.py)
    # [SPEC-E906-BENCH-07] one-way readers (C and Python) against a fake firmware
    add_test(NAME py_test_e906_oneway_local
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_e906_oneway_local.py)
    # [SPEC-E906-BENCH-08] one command for every Part 4 row
    add_test(NAME py_test_run_e906_bench_suite
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_run_e906_bench_suite.py)
    # [SPEC-E906-REPL-06/16] MicroPython coroutine & channel unit test
    add_test(NAME py_test_abstractx_coro
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_abstractx_coro.py)

    if(_studio_deps EQUAL 0)
        add_test(NAME py_test_visualizer_sdk
                 COMMAND ${Python3_EXECUTABLE} -m pytest -q ${CMAKE_CURRENT_SOURCE_DIR}/test_visualizer_sdk.py
                 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        # [SPEC-STUDIO-16] [SPEC-STUDIO-02] clicks through the real widgets (Dear ImGui Test Engine, headless)
        add_test(NAME py_test_studio_gui_clicks
                 COMMAND ${Python3_EXECUTABLE} -m pytest -q ${CMAKE_CURRENT_SOURCE_DIR}/test_studio_gui_clicks.py
                 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        # A locked screen stops the compositor's refresh, and a window that waits for it hangs.
        set_property(TEST py_test_studio_gui_clicks APPEND PROPERTY
                     ENVIRONMENT "vblank_mode=0" "__GL_SYNC_TO_VBLANK=0")
    else()
        message(STATUS "py_test_visualizer_sdk skipped: pytest or imgui_bundle not installed")
    endif()
    # [SPEC-AUDIT-01..05] Adversarial invariant auditor checks
    add_test(NAME py_test_adversarial_invariants
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_adversarial_invariants.py)
    # [SPEC-BUILD-01] Toolchain discovery order and no hardcoded home paths
    add_test(NAME py_test_toolchain_files
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_toolchain_files.py)
    # [SPEC-ZYNQ-PLATFORM-07..11] Zynq Buildroot configuration verification
    add_test(NAME py_test_zynq_buildroot_config
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_zynq_buildroot_config.py)
    # [SPEC-ZYNQ-01..03] Hardware-software register parity auditor
    if(EXISTS ${CMAKE_SOURCE_DIR}/tools/check_register_parity.py)
        add_test(NAME py_test_register_parity
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check_register_parity.py)
    endif()
    # [SPEC-TLP-03] Multi-producer MPSC and dedicated SPSC queue concurrency auditor
    add_test(NAME py_test_queue_concurrency
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check_queue_concurrency.py)
    # [SPEC-ARCH-01] Hardware driver and visualizer plugin interface compliance auditor
    add_test(NAME py_test_interface_compliance
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/audit_interfaces.py)
    # [SPEC-ARCH-01] [SPEC-ARCH-12] Core framework vs Application Library (applib) boundary auditor
    add_test(NAME py_test_boundary_enforcement
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/audit_boundaries.py)
endif()

# [SPEC-AUDIT-17] every test here needs the build_tree fixture: ctest builds first (review G-1)
get_property(_abx_tests DIRECTORY PROPERTY TESTS)
if(_abx_tests)
    set_tests_properties(${_abx_tests} PROPERTIES FIXTURES_REQUIRED abx_build)
endif()

# [SPEC-AUDIT-17] a skip is visible: these tests exit 77 when part of them cannot run (review G-9)
foreach(_abx_skippable py_test_event_streams_decode py_test_raw_sensor_frames py_test_live_profile py_test_toolchain_files)
    if(TEST ${_abx_skippable})
        set_tests_properties(${_abx_skippable} PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endforeach()
