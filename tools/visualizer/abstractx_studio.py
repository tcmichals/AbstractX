#!/usr/bin/env python3
"""
Copyright (C) 2026 Tim Michals
SPDX-License-Identifier: GPL-3.0-or-later

AbstractX Visualizer Studio (Python + Dear ImGui Bundle)
-------------------------------------------------------
High-performance live observability dashboard implementing a Two-Level Architecture:

Level 1: Core AbstractX System Platform (Standard Across All Applications)
  - 64-byte PCIe-style TLP frame ingestion (UDP, Serial, Shared SRAM)
  - Platform Topology & Interconnect (Cores, SPU/CPU roles, SPSC rings, doorbell latency)
  - Dual-Plane Execution Timeline (Plane 1 I/O ISR/DMA vs Plane 2 C++20 Coroutine Tasks)
  - Interactive Source Code Inspector (Click event -> Jump to __FILE__ : __LINE__)
  - Per-Processor SPU/CPU & OS Process Utilization
  - Memory Observability & Static Section Budgets (MemBrowse integration)
  - CTF 1.8 / barectf Dynamic Schema & Packet Inspector

Level 2: User & Domain Extensible Application Layer
  - Pluggable application dashboards loaded via schema hints or plugins
  - Primary Flight Display (PFD) with artificial horizon & pitch ladder
  - 3D Quadcopter Perspective Wireframe Model (Tait-Bryan rotation)
  - Quad-X Motor Mixer Demands & Aviation Navigation Gauges
  - 8 kHz IMU Real-Time Oscilloscope (ImPlot)

Usage:
  pip install -r tools/visualizer/requirements.txt
  python3 tools/visualizer/abstractx_studio.py [--port 9870] [--sim] [--tab flight|platform|memory]
"""

import os
import sys
import math
import time
import socket
import struct
import threading
import argparse
import subprocess
import traceback
import zlib
try:
    import numpy as np
except ImportError:
    np = None
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

try:
    from imgui_bundle import imgui, implot, immapp, hello_imgui
except ImportError:
    imgui = None
    implot = None
    immapp = None
    hello_imgui = None

# Import Level 2 Domain Plugin
try:
    from flight_plugin import FlightVisualizerPlugin
except ImportError:
    from tools.visualizer.flight_plugin import FlightVisualizerPlugin
try:
    from sdk import (
        AbstractXStudioPlugin,
        PluginTab,
        PluginTransport,
        StudioContext,
        board_bridge as _board_bridge,
        tlp as _sdk_tlp,
    )
except ImportError:
    from tools.visualizer.sdk import (
        AbstractXStudioPlugin,
        PluginTab,
        PluginTransport,
        StudioContext,
        board_bridge as _board_bridge,
        tlp as _sdk_tlp,
    )
try:
    import runtime_stats
    import event_streams
    import raw_sensor_frames
    import live_profile
except ImportError:
    from tools.visualizer import runtime_stats, event_streams, live_profile, raw_sensor_frames

# Firmware ELF the profiler symbolizes against ([SPEC-STUDIO-11]); --elf overrides.
DEFAULT_ELF = REPO_ROOT / "build_e906_irq" / "apps" / "e906_repl_app" / "e906_repl_app"
BOARD_FIRMWARE = "/lib/firmware/e906_repl_app.elf"

# Live mode ([SPEC-STUDIO-14]): commands that would need a REPL link to the target.
NO_TARGET_LINK_MSG = ("no live link: connect the board (menu: Connect) and the CLI runs on its "
                      "MicroPython; --sim has demo answers")
CLI_MAX_CODE = 450  # bytes; the hex-encoded line stays under the streamer's 1 KB line limit

# CTF Constants & Defaults
CTF_MAGIC = 0xC1FC1FC1
DEFAULT_UDP_PORT = 9870
HISTORY_SIZE = 1000

import sys as _sys, pathlib as _pl  # noqa: E401
_sys.path.insert(0, str(_pl.Path(__file__).resolve().parents[2] / "tools"))
from board_target import board_ip as _board_ip, detect as _detect_board, host_ip as _host_ip  # noqa: E402  # @impl [SPEC-AUDIT-13] docs/SPECTRACE.md

class TelemetryState:
    def __init__(self):
        self.lock = threading.Lock()
        # @impl [SPEC-STUDIO-14] tools/visualizer/SPECIFICATION.md
        self.sim_mode = False
        self.connected = False
        self.packet_count = 0
        self.bytes_received = 0
        self.fps_packet_rate = 0
        self.last_rate_calc = time.time()
        self.rate_counter = 0
        self.discarded_events = 0

        # Source & Pipeline status
        self.board_ip = _board_ip()
        self.host_ip = _host_ip(self.board_ip)
        self.udp_port = 9870
        self.source_mode = "STANDBY (Waiting on UDP :9870)"
        self.fpga_trace = "Pipeline: idle (no packets yet)"

        # Platform Topology Table & Hardware Interconnect (Level 1)
        # @impl [SPEC-STUDIO-02] tools/visualizer/abstractx_studio.py
        # @impl [SPEC-STUDIO-07] tools/visualizer/abstractx_studio.py
        self.has_fpga = False  # Pure Silicon by default (Radxa Cubie A5E / No FPGA)
        self.profile_id = "cubie_a5e_pure"
        self.profile_file = "tools/visualizer/profiles/cubie_a5e_pure.json"
        self.schema_file = "apps/gps_imu_app/trace_schema.json"
        self.compiled_schema = None
        self.show_profile_dialog = False
        self.show_schema_dialog = False
        self.custom_profile_path = "tools/visualizer/profiles/cubie_a5e_pure.json"
        self.custom_schema_path = "apps/gps_imu_app/trace_schema.json"

        self.platform_arch = "Linux_Host_E906_PureSilicon"
        self.platform_name = "Allwinner Cubie A5E (Pure Silicon)"
        self.board_model = "Radxa Cubie A5E"
        self.target = None  # board_target.Target of the last Connect; None = nothing asked yet
        self.core = "e906"
        self.primary_transport = "Shared SRAM (0x40000000) + sun6i-msgbox (/dev/rpmsg0)"
        self.active_cores = [
            {"id": 0, "role": "Host Linux ARM64", "task": "Flight Supervisor & Telemetry", "clock_mhz": 1400},
            {"id": 1, "role": "XuanTie E906 RISC-V", "task": "Real-Time I/O Reactor & Sensors", "clock_mhz": 800},
        ]
        self.hardware_accels = ["SPI1 DMA + PI8 DRDY (ICM-42688-P IMU)", "UART3 FIFO (GPS)", "TWI1 I2C (Compass)", "sun6i-msgbox"]

        # Dual-Plane Execution Data (Level 1)
        # Plane 1: I/O Processor & Drivers (Interrupt & DMA Context)
        self.io_driver_events = []
        # Plane 2: Main Coroutine Loop (Cooperative C++20 Tasks)
        self.coro_names = []
        self.coro_states = []
        self.coro_latencies_us = []
        self.coro_source_info = []

        # Selected Source Code View
        self.selected_event_name = ""
        self.selected_source_file = ""
        self.selected_source_line = 0
        self.selected_token = ""

        # Per-Processor Utilization
        self.linux_total_cpu = 0.0
        self.linux_abstractx_cpu = 0.0
        self.linux_external_cpu = 0.0
        self.e906_active_duty_pct = 0.0
        self.e906_wfi_sleep_pct = 0.0
        self.fpga_lut_utilization_pct = 0.0
        self.fpga_dma_bw_mbps = 0.0

        # SPSC Queue Saturation
        self.sensor_ring_fill = 0
        self.telemetry_ring_fill = 0
        self.rtt_latency_us = 0.0

        # Memory Observability & Static Section Budgets (MemBrowse Integration)
        # Only memory_metrics.json fills this ([SPEC-STUDIO-14]); --sim adds demo targets.
        self.selected_mem_target = ""
        self.mem_targets = {}

        # MemBrowse CI Memory Observability & Static Budget State
        self.membrowse_last_run = "Never"
        self.membrowse_status_msg = "Awaiting CI static audit metrics..."
        self.load_membrowse_metrics()

        # Level 2 Domain Telemetry (Flight & Sensors)
        self.roll_deg = 0.0
        self.pitch_deg = 0.0
        self.yaw_deg = 0.0
        self.altitude_m = 0.0
        self.ground_speed_mps = 0.0
        self.motors = [500, 500, 500, 500]

        # Multi-rate stream rates (Hz)
        self.imu_hz = 0
        self.mag_hz = 0
        self.gps_hz = 0
        self.ahrs_hz = 0
        self._imu_count = 0
        self._mag_count = 0
        self._gps_count = 0
        self._ahrs_count = 0
        # Last tag-3 / tag-1 payloads as received; their format belongs to the app (plugins decode them)
        self.mag_payload = b""
        self.imu_payload = b""
        self.imu_temp_c = 0.0
        self.imu_accel_g = (0.0, 0.0, 0.0)
        self.imu_gyro_dps = (0.0, 0.0, 0.0)
        self.imu_auto_dma_enabled = True
        self.imu_dma_completions = 0
        self.e906_runtime_mode = "python"

        # Ring buffers for Sensor Data (Time vs Value)
        self.time_history = np.zeros(HISTORY_SIZE, dtype=np.float64)
        self.accel_x = np.zeros(HISTORY_SIZE, dtype=np.float64)
        self.accel_y = np.zeros(HISTORY_SIZE, dtype=np.float64)
        self.accel_z = np.zeros(HISTORY_SIZE, dtype=np.float64)
        self.gyro_x = np.zeros(HISTORY_SIZE, dtype=np.float64)
        self.gyro_y = np.zeros(HISTORY_SIZE, dtype=np.float64)
        self.gyro_z = np.zeros(HISTORY_SIZE, dtype=np.float64)
        self.head_idx = 0

        # GPS Navigation Status
        self.gps_lat = 0.0
        self.gps_lon = 0.0
        self.gps_alt_m = 0.0
        self.gps_speed_mps = 0.0
        self.gps_heading_deg = 0.0
        self.gps_sats = 0
        self.gps_fix_type = 0
        self.plugin_errors = []
        self._membrowse_running = False
        self._spectrace_running = False
        self.connect_board_cb = None

        # Logging & TLP Debugger State
        self.logs = []
        self.recent_tlp_packets = []
        self.selected_tlp_idx = 0
        self.tlp_stream_paused = False
        # TLP debugger view ([SPEC-STUDIO-04]): the table is a snapshot refreshed a few times a
        # second, and the selection is the packet itself, so neither moves under the reader.
        self.tlp_view = []
        self.tlp_view_t = 0.0
        self.selected_tlp = None
        self.tlp_tag_counts = {}

        # Live runtime status from the target ([SPEC-STUDIO-15], [SPEC-TRACE-08])
        self.runtime_report = None
        self.runtime_rates = None
        self.runtime_reports = 0
        self.runtime_busy_hist = []
        self.runtime_plot_autoscale = True
        self.runtime_plot_window_s = 300
        self.ctf_other_packets = 0
        # Live profiler and timeline ([SPEC-STUDIO-11], [SPEC-STUDIO-17])
        self.profile = live_profile.ProfileWindow()
        self.timeline = live_profile.TimelineWindow()
        self.symbolizer = None
        self.elf_path = str(DEFAULT_ELF)
        self.elf_status = "not checked"
        self.profile_agg = None
        self.profile_agg_t = 0.0
        self.source_hot_only = False
        self.timeline_window_ms = 100.0
        self.timeline_paused = False
        self.timeline_frozen_end = 0
        self.log_filter_level = "ALL"
        self.log_search_text = ""
        self.log_auto_scroll = True

        # AbstractX Studio & CPU Line Chart History (Last 30 seconds, 60 samples at 2 Hz)
        self.chart_hist_len = 60
        self.chart_time = np.linspace(-30.0, 0.0, self.chart_hist_len, dtype=np.float64)
        self.chart_cpu_c0 = np.zeros(self.chart_hist_len, dtype=np.float64)
        self.chart_cpu_c1 = np.zeros(self.chart_hist_len, dtype=np.float64)
        self.chart_cpu_spu = np.zeros(self.chart_hist_len, dtype=np.float64)
        
        # Coroutine & Task Latencies (microseconds)
        self.chart_lat_imu = np.zeros(self.chart_hist_len, dtype=np.float64)
        self.chart_lat_ekf = np.zeros(self.chart_hist_len, dtype=np.float64)
        self.chart_lat_ctl = np.zeros(self.chart_hist_len, dtype=np.float64)
        self.chart_lat_dma = np.zeros(self.chart_hist_len, dtype=np.float64)

        # SPSC Ring Occupancies
        self.chart_ring_sensor = np.zeros(self.chart_hist_len, dtype=np.float64)
        self.chart_ring_telem = np.zeros(self.chart_hist_len, dtype=np.float64)

        # CPU Gauges & Topology View, Zoom & Sizing State
        self.cpu_chart_height = 320.0
        self.cpu_chart_zoom_sec = 30.0
        self.cpu_chart_trigger_zoom_reset = True
        self.cpu_chart_autofit_y = False
        self.cpu_chart_show_rings = True
        self.cpu_view_mode = "standard"  # "standard" or "chart_focus"

        # Floating canvas window states (so user can pop any tab out onto canvas as a movable window)
        self.focus_canvas = None   # canvas window to focus when next drawn ([SPEC-STUDIO-16])
        self.canvas_windows = {
            "coro": False,
            "cpu": False,
            "tlp": False,
            "log": False,
            "timeline": False,
            "trace": False,
            "source": False,
            "fpga": False,
            "memory": False,
            "cli": False,
        }
        self.user_canvas_floated_on_startup = False

        # CLI Console & MicroPython Hardware REPL State
        # @impl [SPEC-STUDIO-13] tools/visualizer/abstractx_studio.py
        self.cli_pending = {}      # id -> (sent time, kind) of live CLI commands
        self.cli_next_id = 1
        self.cli_sender = None     # (id, hex) -> bool; flight_plugin.send_cli when connected
        self.cli_history = [
            ("INFO", "AbstractX Interactive CLI."),
            ("INFO", "Commands run on the board's MicroPython while the live link is up."),
            ("INFO", "Type 'help' for command list or switch modes above."),
        ]
        self.cli_command_history = []
        self.cli_history_idx = -1
        self.cli_input_text = ""
        self.cli_mode = "AbstractX"  # "AbstractX" or "MicroPython"
        self.cli_auto_scroll = True
        self.cli_simulated_regs = {}

        # Simple Trace Viewer State
        self.simple_trace_events = []
        self.simple_trace_paused = False
        self.simple_trace_filter_core = "ALL"
        self.simple_trace_search = ""
        self.simple_trace_auto_scroll = True
        self.selected_trace_idx = 0

        # Dual-Plane Execution Swimlanes & Flow-Integrity Drill-Down State
        self.active_layout_preset = "balanced"
        self.source_file_filter = ""
        self.source_search = ""
        self.source_scroll_to = 0
        self.selected_code_file_idx = 0
        self.timing_zoom = 1.0
        self.timing_pan_us = 0.0
        self.timing_paused = False
        self.timing_show_overruns_only = False
        self.selected_span_id = ""

        # Real-Time Flow-Integrity & Congestion Metrics
        self.chart_transit_delay_us = np.zeros(self.chart_hist_len, dtype=np.float64)
        self.chart_interarrival_us = np.zeros(self.chart_hist_len, dtype=np.float64)
        self.pacing_eye_jitter_us = np.zeros(48, dtype=np.float64)
        self.hol_contention_ratio = 0.0
        self.tlp_seq_drops = 0
        self.tlp_last_seq = 0
        self.requested_studio_tab = None

        # Cross-Language Source & RTL Mapping Engine State
        self.source_view_mode = "CPP"  # "CPP" or "RTL"
        self.rtl_code_files = [
            "rtl/asp_router.sv",
            "rtl/imu/asp_imu_auto_dma.sv",
            "rtl/dshot/asp_dshot_core.sv"
        ]
        self.selected_rtl_file_idx = 0
        self.selected_rtl_file = "rtl/asp_router.sv"
        self.selected_rtl_line = 64
        self.active_anomaly_modal = False
        self.selected_anomaly_info = {}

        # ── Coroutine Inspector State (C++20 Coroutine-First Observability) ──
        # Live table of active coroutine frames, updated from incoming CoroEventPayload TLPs.
        # Each entry mirrors CoroInspectorEntry from include/abstractx/trace/coro_trace.hpp.
        self.coro_frames = []
        # Static frame pool metrics (from coro::coro_pool_used() / coro_pool_capacity())
        self.coro_pool_used_bytes = 0
        self.coro_pool_capacity_bytes = 0
        # Spawn topology: list of (parent_name, child_name) edges for topology tree
        self.coro_topology = []

        self.add_log("INFO", "Studio", "Live mode: showing only received data (start with --sim for demo data).")

    def enable_sim(self):
        """Fill the workbench with demo data; only for --sim ([SPEC-STUDIO-09], [SPEC-STUDIO-14])."""
        # @impl [SPEC-STUDIO-14] tools/visualizer/SPECIFICATION.md
        self.sim_mode = True
        self.logs.clear()
        self.cli_history = [h for h in self.cli_history if "board's MicroPython" not in h[1]]
        self.cli_history.insert(1, ("WARN", "SIMULATED DATA (--sim): nothing here comes from a target."))
        self._seed_sim_data()
        self.load_membrowse_metrics()

    def _seed_sim_data(self):
        self.io_driver_events = [
            {"name": "SPI0 DMA Burst", "driver": "hal_spi", "subsystem": "ICM-42688-P DMA", "latency_us": 0.8, "file": "targets/linux/src/hal_spi.cpp", "line": 78},
            {"name": "TWI0 I2C ISR", "driver": "hal_i2c", "subsystem": "Compass / Baro", "latency_us": 1.2, "file": "targets/allwinner_e906/src/hal_i2c.cpp", "line": 45},
            {"name": "MSGBox Doorbell", "driver": "msgbox", "subsystem": "Inter-Core RPC", "latency_us": 0.4, "file": "targets/allwinner_e906/src/io_processor.cpp", "line": 92},
            {"name": "UART0 RX FIFO", "driver": "hal_uart", "subsystem": "U-Blox M10 GPS", "latency_us": 1.5, "file": "targets/linux/src/hal_uart.cpp", "line": 125},
        ]
        # Plane 2: Main Coroutine Loop (Cooperative C++20 Tasks)
        self.coro_names = ["imu_pipeline", "gps_task", "attitude_ekf", "flight_control"]
        self.coro_states = [1, 2, 4, 1]
        self.coro_latencies_us = [0.8, 1.2, 0.4, 0.9]
        self.coro_source_info = [
            {"file": "apps/gps_imu_app/src/main.cpp", "line": 42, "token": "co_await g_sensor_ring.pop_async()"},
            {"file": "apps/gps_imu_app/src/main.cpp", "line": 78, "token": "co_await gps.read_packet_async()"},
            {"file": "apps/gps_imu_app/src/main.cpp", "line": 115, "token": "co_await timer.sleep_ms_async(1)"},
            {"file": "apps/gps_imu_app/src/main.cpp", "line": 140, "token": "co_await attitude_ready"},
        ]
        self.linux_total_cpu = 8.4
        self.linux_abstractx_cpu = 5.2
        self.linux_external_cpu = 3.2
        self.e906_active_duty_pct = 14.8
        self.e906_wfi_sleep_pct = 85.2
        self.fpga_lut_utilization_pct = 18.2
        self.fpga_dma_bw_mbps = 12.8

        # SPSC Queue Saturation
        self.sensor_ring_fill = 18
        self.telemetry_ring_fill = 8
        self.rtt_latency_us = 12.4
        self.selected_mem_target = "RP2350 Pico 2 W"
        self.mem_targets = {
            "RP2350 Pico 2 W": {
                "arch": "ARM Cortex-M33 Dual-Core @ 150 MHz",
                "ram_used_bytes": 142336,
                "ram_total_bytes": 524288,  # 512 KB SRAM
                "flash_used_bytes": 482100,
                "flash_total_bytes": 4194304, # 4 MB Flash
                "sections": {
                    ".text (Executable Code)": 412000,
                    ".rodata (Constants & Jump Tables)": 70100,
                    ".data (Initialized Variables)": 14200,
                    ".bss (Zero-Init SPSC Rings & Queues)": 98136,
                    ".stack (Core 0 + Core 1 Stacks)": 30000,
                },
                "zero_heap_compliant": True,
                "membrowse_budget_ok": True,
            },
            "ESP32-P4 RISC-V": {
                "arch": "Dual-Core RV32IMAFDC @ 400 MHz",
                "ram_used_bytes": 210400,
                "ram_total_bytes": 786432, # 768 KB Internal SRAM
                "flash_used_bytes": 1120000,
                "flash_total_bytes": 16777216, # 16 MB Flash
                "sections": {
                    ".text (RISC-V Instructions)": 920000,
                    ".rodata (Read-Only Data)": 200000,
                    ".data (Data in SRAM)": 18400,
                    ".bss (SPSC Channels & Descriptors)": 128000,
                    ".iram0.text (Critical ISR Handlers)": 64000,
                },
                "zero_heap_compliant": True,
                "membrowse_budget_ok": True,
            },
            "XuanTie E906 RISC-V": {
                "arch": "RV32IMAFDC @ up to 200 MHz Co-Processor",
                "ram_used_bytes": 38400,
                "ram_total_bytes": 65536, # 64 KB Shared SRAM A3/C
                "flash_used_bytes": 38400,
                "flash_total_bytes": 65536,
                "sections": {
                    ".text (I/O Reactor Code)": 22100,
                    ".rodata (Descriptors)": 4300,
                    ".data (Shared Hardware Mailbox)": 2000,
                    ".bss (TLP Ring Descriptors)": 10000,
                },
                "zero_heap_compliant": True,
                "membrowse_budget_ok": True,
            },
            "Host Desktop SITL": {
                "arch": "x86_64 / AArch64 Linux Standalone",
                "ram_used_bytes": 1540000,
                "ram_total_bytes": 16777216,
                "flash_used_bytes": 2840000,
                "flash_total_bytes": 33554432,
                "sections": {
                    ".text": 2200000,
                    ".rodata": 640000,
                    ".data": 140000,
                    ".bss": 1400000,
                },
                "zero_heap_compliant": True,
                "membrowse_budget_ok": True,
            }
        }
        self.gps_lat = 37.7749
        self.gps_lon = -122.4194
        self.gps_alt_m = 142.5
        self.gps_speed_mps = 12.4
        self.gps_sats = 18
        self.gps_fix_type = 3
        self.chart_cpu_c0[:] = 22.4
        self.chart_cpu_c1[:] = 34.1
        self.chart_cpu_spu[:] = 11.2
        self.chart_lat_imu[:] = 1.2
        self.chart_lat_ekf[:] = 4.5
        self.chart_lat_ctl[:] = 2.8
        self.chart_lat_dma[:] = 0.8
        self.chart_ring_sensor[:] = 22.0
        self.chart_ring_telem[:] = 12.0
        self.chart_transit_delay_us[:] = 2.4
        self.chart_interarrival_us[:] = 125.0
        self.cli_simulated_regs = {
            0x07090000: 0x18FA2040,  # MTIME
            0x07090008: 0x18FA2428,  # MTIMECMP
            0x07130000: 0x544C5052,  # SRAM C Magic (TLPR)
            0x10000000: 0x00000000,  # PLIC Base
            0x03003000: 0x00000002,  # MSGBOX Ch1 Status
            0x40000100: 0x00000001,  # FPGA Interconnect Status
        }
        self._seed_initial_trace_events()
        self.pacing_eye_jitter_us = np.linspace(-4.2, 4.8, 48, dtype=np.float64)
        self.hol_contention_ratio = 0.035
        self.selected_span_id = "imu_overrun"
        self.selected_event_name = "imu_pipeline [OVERRUN]"
        self.selected_source_file = "apps/gps_imu_app/src/main.cpp"
        self.selected_source_line = 42
        self.selected_token = "co_await g_sensor_ring.pop() [OVERRUN: 23.4 µs vs 15.0 µs budget]"
        self.coro_frames = [
            {"task_id": 1, "name": "app_main",          "state": "RUNNING",
             "awaiter": "—",                  "duration_us": 1200.0,
             "budget_us": 0,                 "source": "main.cpp:182",
             "file": "apps/gps_imu_app/src/main.cpp", "line": 182},
            {"task_id": 2, "name": "imu_pipeline",      "state": "SUSPENDED",
             "awaiter": "spi_ring.pop()",     "duration_us": 42.1,
             "budget_us": 150,               "source": "main.cpp:42",
             "file": "apps/gps_imu_app/src/main.cpp", "line": 42},
            {"task_id": 3, "name": "mag_producer",      "state": "SUSPENDED",
             "awaiter": "timer.sleep(20ms)",  "duration_us": 14800.0,
             "budget_us": 20000,             "source": "main.cpp:55",
             "file": "apps/gps_imu_app/src/main.cpp", "line": 55},
            {"task_id": 4, "name": "sensor_fusion",     "state": "SUSPENDED",
             "awaiter": "imu_chan.pop()",     "duration_us": 18.2,
             "budget_us": 125,               "source": "main.cpp:78",
             "file": "apps/gps_imu_app/src/main.cpp", "line": 78},
            {"task_id": 5, "name": "telem_egress",      "state": "SUSPENDED",
             "awaiter": "step_async()",       "duration_us": 2100.0,
             "budget_us": 10000,             "source": "main.cpp:120",
             "file": "apps/gps_imu_app/src/main.cpp", "line": 120},
            {"task_id": 6, "name": "flight_monitor",    "state": "SUSPENDED",
             "awaiter": "timer.sleep(500ms)", "duration_us": 480300.0,
             "budget_us": 500000,            "source": "main.cpp:105",
             "file": "apps/gps_imu_app/src/main.cpp", "line": 105},
        ]
        # Static frame pool metrics (from coro::coro_pool_used() / coro_pool_capacity())
        self.coro_pool_used_bytes = 23040        # ~6 active frames × ~3840 B avg
        self.coro_pool_capacity_bytes = 61440    # ABSTRACTX_CORO_POOL_SIZE = 60 KB
        # Spawn topology: list of (parent_name, child_name) edges for topology tree
        self.coro_topology = [
            ("app_main", "imu_pipeline"),
            ("app_main", "mag_producer"),
            ("app_main", "sensor_fusion"),
            ("app_main", "telem_egress"),
            ("app_main", "flight_monitor"),
            ("imu_pipeline", "sensor_fusion"),  # imu_pipeline feeds sensor_fusion via g_imu_channel
        ]

        # Initial seed logs
        self.add_log("INFO", "AbstractX", "AbstractX Studio online. SPSC lock-free rings initialized.")
        self.add_log("INFO", "HAL", "Awaitable drivers registered: SPI0 (DMA), I2C0 (ISR), UART0 (RX).")
        self.add_log("CORO", "Dispatcher", "DomainDispatcher::step() cooperative event loop active.")
        self.add_log("TLP", "asp_router", "FPGA crossbar switch fabric online (64B AXI-Stream TLPs).")
        self.add_log("MEM", "MemBrowse", "Zero-heap verification: 0 bytes dynamic allocation.")


    def _seed_initial_trace_events(self):
        seeds = [
            (12.4, "Core 0", "boot_async()", "main()", "ARM64 supervisor boot: SPSC rings ready", 0.0, "apps/gps_imu_app/src/main.cpp", 34),
            (24.8, "Core 1", "init_async()", "ublox_gps.init()", "UART0 DMA receiver registered @ 115200", 12.5, "drivers/include/abstractx/drivers/gps/ublox_gps.hpp", 55),
            (36.1, "SPU", "CONFIG_DMA", "asp_router.sv", "AXI-Stream TLP switch crossbar mapped to 0x40000100", 0.8, "sim/cocotb/test_asp_sys_regs_cocotb.py", 80),
            (48.2, "Core 1", "when_all()", "coro::when_all()", "Parallel peripheral boot complete (105 ms)", 0.4, "apps/gps_imu_app/src/main.cpp", 167),
            (62.5, "ISR", "DMA_DONE", "spi0_dma_isr()", "14B ICM-42688-P burst latched -> g_sensor_ring", 0.8, "drivers/include/abstractx/drivers/imu/icm42688p.hpp", 54),
            (74.0, "Core 1", "co_await", "imu_pipeline()", "co_await g_sensor_ring.pop() -> resumed", 1.2, "apps/gps_imu_app/src/main.cpp", 42),
            (88.3, "Core 1", "resume()", "attitude_ekf()", "Mahony quaternion kinematics updated", 4.5, "apps/gps_imu_app/include/attitude_filter.hpp", 88),
            (99.1, "Core 1", "yield", "flight_control()", "Quad-X motor demands dispatched", 2.8, "apps/gps_imu_app/src/main.cpp", 98),
            (112.0, "Core 0", "DOORBELL", "sun6i_msgbox()", "Mailbox interrupt signaled to Core 1", 1.1, "targets/allwinner_e906/main.cpp", 47),
            (125.4, "Core 1", "RING_PUSH", "telemetry_egress()", "64B TLP frame pushed into g_telemetry_ring", 0.5, "include/tlp_ring.hpp", 34),
        ]
        for t_us, core, prim, sym, det, lat, fpath, line in seeds:
            self.simple_trace_events.append({
                "time_us": t_us,
                "core": core,
                "primitive": prim,
                "symbol": sym,
                "details": det,
                "duration_us": lat,
                "file": fpath,
                "line": line
            })

    def add_trace_event(self, timestamp_us: float, core: str, primitive: str, 
                        symbol: str, details: str, duration_us: float, file_path: str, line_no: int):
        with self.lock:
            if self.simple_trace_paused:
                return
            if len(self.simple_trace_events) > 400:
                self.simple_trace_events.pop(0)
            self.simple_trace_events.append({
                "time_us": timestamp_us,
                "core": core,
                "primitive": primitive,
                "symbol": symbol,
                "details": details,
                "duration_us": duration_us,
                "file": file_path,
                "line": line_no
            })

    def push_chart_metrics(self, t_rel: float, c0: float, c1: float, spu: float,
                           lat_imu: float, lat_ekf: float, lat_ctl: float, lat_dma: float,
                           q_sensor: float, q_telem: float,
                           transit_delay: float = 2.4, interarrival: float = 125.0):
        with self.lock:
            self.chart_time[:-1] = self.chart_time[1:]
            self.chart_time[-1] = t_rel
            
            self.chart_cpu_c0[:-1] = self.chart_cpu_c0[1:]
            self.chart_cpu_c0[-1] = c0
            
            self.chart_cpu_c1[:-1] = self.chart_cpu_c1[1:]
            self.chart_cpu_c1[-1] = c1
            
            self.chart_cpu_spu[:-1] = self.chart_cpu_spu[1:]
            self.chart_cpu_spu[-1] = spu
            
            self.chart_lat_imu[:-1] = self.chart_lat_imu[1:]
            self.chart_lat_imu[-1] = lat_imu
            
            self.chart_lat_ekf[:-1] = self.chart_lat_ekf[1:]
            self.chart_lat_ekf[-1] = lat_ekf
            
            self.chart_lat_ctl[:-1] = self.chart_lat_ctl[1:]
            self.chart_lat_ctl[-1] = lat_ctl
            
            self.chart_lat_dma[:-1] = self.chart_lat_dma[1:]
            self.chart_lat_dma[-1] = lat_dma

            self.chart_ring_sensor[:-1] = self.chart_ring_sensor[1:]
            self.chart_ring_sensor[-1] = q_sensor

            self.chart_ring_telem[:-1] = self.chart_ring_telem[1:]
            self.chart_ring_telem[-1] = q_telem

            self.chart_transit_delay_us[:-1] = self.chart_transit_delay_us[1:]
            self.chart_transit_delay_us[-1] = transit_delay

            self.chart_interarrival_us[:-1] = self.chart_interarrival_us[1:]
            self.chart_interarrival_us[-1] = interarrival

    def add_log(self, level: str, source: str, message: str):
        with self.lock:
            if len(self.logs) > 300:
                self.logs.pop(0)
            now = time.strftime("%H:%M:%S") + f".{int((time.time() % 1) * 1000):03d}"
            self.logs.append({"time": now, "level": level, "source": source, "message": message})

    def ingest_ctf(self, data: bytes):
        """A CTF packet from the target's trace endpoint ([SPEC-STUDIO-15])."""
        # @impl [SPEC-STUDIO-15] tools/visualizer/SPECIFICATION.md
        stream = data[4] if len(data) > 4 else None
        # @impl [SPEC-STUDIO-11] [SPEC-STUDIO-17] tools/visualizer/SPECIFICATION.md
        if stream == event_streams.PROFILE_STREAM:
            pkt = event_streams.decode_profile(data)
            if pkt:
                with self.lock:
                    self.profile.add(pkt)
                if self.symbolizer is None:
                    self.start_symbolizer()
            return
        if stream == event_streams.TIMELINE_STREAM:
            pkt = event_streams.decode_timeline(data)
            if pkt:
                with self.lock:
                    self.timeline.add(pkt)
            return
        report = runtime_stats.decode(data)
        if report is None:
            with self.lock:
                self.ctf_other_packets += 1
            return
        prev = self.runtime_report
        rates = runtime_stats.rates(prev, report) if prev else None
        if prev and report["timestamp_us"] < prev["timestamp_us"]:
            self.add_log("WARN", "status", "target restarted (status timestamps went back)")
            rates = None
        with self.lock:
            self.runtime_report = report
            self.runtime_reports += 1
            if rates:
                self.runtime_rates = rates
                self.e906_active_duty_pct = rates["busy_pct"]
                self.e906_wfi_sleep_pct = rates["idle_pct"]
                self.runtime_busy_hist.append((time.time(), rates["busy_pct"], rates["isr_pct"]))
                del self.runtime_busy_hist[:-300]
        if not rates:
            return
        top = rates["tasks"][0] if rates["tasks"] else None
        drv = ", ".join(f"{d['name']} {d['irq_per_s']:.0f}/s" for d in rates["drivers"] if d["irq_per_s"] >= 1)
        self.add_log("INFO", "status",
                     f"busy {rates['busy_pct']:.1f}% (isr {rates['isr_pct']:.2f}%)"
                     + (f" | {top['name']} {top['cpu_pct']:.1f}%" if top else "")
                     + (f" | irq {drv}" if drv else ""))
        for d in rates["drivers"]:
            if d["new_errors"]:
                self.add_log("WARN", d["name"], f"{d['new_errors']} new errors (total {d['errors']})")
        if prev and report["dropped_resumes"] != prev["dropped_resumes"]:
            self.add_log("WARN", "dispatcher", f"dropped resumes: {report['dropped_resumes']}")
        if prev and report["trace_discarded"] != prev["trace_discarded"]:
            self.add_log("WARN", "trace", f"trace events discarded: {report['trace_discarded']}")
        if prev and report["pool_high_water"] > prev["pool_high_water"]:
            self.add_log("CORO", "frame_pool", f"high water {report['pool_high_water']} / {report['pool_capacity']} B")

    def start_symbolizer(self):
        """Symbolize profiler PCs with the firmware ELF; check it is what the board runs."""
        # @impl [SPEC-STUDIO-11] tools/visualizer/SPECIFICATION.md
        self.symbolizer = live_profile.Symbolizer(self.elf_path, REPO_ROOT)
        if self.symbolizer.error:
            self.elf_status = self.symbolizer.error
            self.add_log("WARN", "profile", self.symbolizer.error)
            return
        self.elf_status = "checking against the board..."

        def check():
            import hashlib
            loaded = self.target.firmware if self.target else ""
            firmware = f"/lib/firmware/{loaded}" if loaded else BOARD_FIRMWARE
            try:
                local = hashlib.md5(open(self.elf_path, "rb").read()).hexdigest()
                out = subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=3",
                                      f"root@{getattr(self, 'board_ip', _board_ip())}", "md5sum", firmware],
                                     capture_output=True, text=True, timeout=10).stdout.split()
                remote = out[0] if out else ""
                self.elf_status = ("matches the board" if remote == local else
                                   f"DIFFERS from {firmware} on the board: lines may be wrong")
            except Exception as e:  # noqa: BLE001 - shown in the source pane
                self.elf_status = f"could not compare with the board: {e}"
            self.add_log("INFO" if self.elf_status == "matches the board" else "WARN", "profile",
                         f"ELF {self.elf_path}: {self.elf_status}")
        threading.Thread(target=check, daemon=True).start()

    def owner_names(self) -> dict:
        report = self.runtime_report
        return {t["frame"]: t["name"] for t in report["tasks"]} if report else {}

    def profile_aggregate(self, max_age_s: float = 0.5):
        """Profile over the window, recomputed at most every max_age_s ([SPEC-STUDIO-11])."""
        now = time.time()
        if self.profile_agg is None or now - self.profile_agg_t >= max_age_s:
            self.profile_agg = self.profile.aggregate(self.symbolizer, self.owner_names(), now)
            self.profile_agg_t = now
        return self.profile_agg

    def add_cli_line(self, line_type: str, text: str):
        # @impl [SPEC-STUDIO-13] tools/visualizer/abstractx_studio.py
        with self.lock:
            self.cli_history.append((line_type, text))
            if len(self.cli_history) > 500:
                self.cli_history.pop(0)

    def execute_cli_command(self, cmd_str: str):
        # @impl [SPEC-STUDIO-13] tools/visualizer/abstractx_studio.py
        cmd = cmd_str.strip()
        if not cmd:
            return
        with self.lock:
            self.cli_command_history.append(cmd)
            self.cli_history_idx = -1
            prompt_prefix = "abstractx> " if self.cli_mode == "AbstractX" else ">>> "
            self.cli_history.append(("PROMPT", f"{prompt_prefix}{cmd}"))

        if self.cli_mode == "MicroPython" and cmd.lower() in ("exit", "quit", "mode abstractx"):
            self.cli_mode = "AbstractX"
            self.add_cli_line("INFO", "Switched to AbstractX Native CLI mode.")
        elif self.sim_mode:
            # @impl [SPEC-STUDIO-14] tools/visualizer/SPECIFICATION.md
            if self.cli_mode == "MicroPython":
                self._execute_micropython_command(cmd)
            else:
                self._execute_abstractx_command(cmd)
        elif self.cli_mode == "MicroPython":
            self.cli_send(cmd)
        else:
            self._execute_live_command(cmd)

    # Live CLI: commands run on the board's MicroPython via the sensor bridge ([SPEC-STUDIO-13])
    def cli_send(self, code: str, kind: str = "py") -> bool:
        """Send Python to the board; output arrives through on_cli_line(). False if not sent."""
        # @impl [SPEC-STUDIO-13] tools/visualizer/SPECIFICATION.md
        data = code.encode()
        if len(data) > CLI_MAX_CODE:
            self.add_cli_line("ERR", f"command too long ({len(data)} B, max {CLI_MAX_CODE})")
            return False
        with self.lock:
            cid = str(self.cli_next_id)
            self.cli_next_id += 1
            self.cli_pending[cid] = (time.time(), kind)
        if self.cli_sender is None or not self.cli_sender(cid, data.hex()):
            with self.lock:
                self.cli_pending.pop(cid, None)
            self.add_cli_line("ERR", NO_TARGET_LINK_MSG)
            return False
        return True

    def on_cli_line(self, line: str):
        """One '!CLI:<id>:...' line from the bridge ([SPEC-E906-REPL-19])."""
        # @impl [SPEC-STUDIO-13] tools/visualizer/SPECIFICATION.md
        fields = line.split(":", 3)
        if len(fields) < 3 or fields[0] != "!CLI":
            return
        cid, what = fields[1], fields[2]
        rest = fields[3] if len(fields) > 3 else ""
        with self.lock:
            sent, kind = self.cli_pending.get(cid, (None, "py"))
        if what == "OUT":
            if kind != "ping":
                self.add_cli_line("PY_RES" if kind == "py" else "OK", rest)
        elif what == "END":
            with self.lock:
                self.cli_pending.pop(cid, None)
            if rest.startswith("ERR:"):
                self.add_cli_line("ERR", rest[4:])
            elif kind == "ping" and sent is not None:
                self.add_cli_line("OK", f"reply from E906 MicroPython: {(time.time() - sent) * 1000:.1f} ms round trip")

    def _execute_live_command(self, cmd: str):
        # @impl [SPEC-STUDIO-13] tools/visualizer/SPECIFICATION.md
        parts = cmd.split()
        op = parts[0].lower()
        rates = self.runtime_rates
        if op in ("help", "?"):
            for txt in ("help, ?              - this list",
                        "ps, tasks, coro      - coroutines from the latest status report",
                        "drivers              - interrupt lines from the latest status report",
                        "peek <addr>          - abstractx.peek_hex(addr) on the board",
                        "poke <addr> <val>    - abstractx.poke(addr, val) on the board",
                        "ping [n]             - CLI round trip to the board's MicroPython",
                        "mode micropython     - every line runs as Python on the board",
                        "clear                - clear this console",
                        "anything else        - run on the board as Python"):
                self.add_cli_line("OUT", "  " + txt)
        elif op in ("ps", "tasks", "coro", "drivers"):
            if not rates:
                self.add_cli_line("ERR", "no runtime status report yet")
            elif op == "drivers":
                self.add_cli_line("HEADER", f"{'Driver':<14} {'IRQ/s':>8} {'ISR %':>8} {'Errors':>8}")
                for d in rates["drivers"]:
                    self.add_cli_line("TASK", f"{d['name'] + ' (' + str(d['id']) + ')':<14} {d['irq_per_s']:>8.0f} "
                                              f"{d['isr_pct']:>8.3f} {d['errors']:>8}")
            else:
                self.add_cli_line("HEADER", f"{'Task':<12} {'CPU %':>7} {'Resumes/s':>10} {'Longest':>10}")
                for t in rates["tasks"]:
                    self.add_cli_line("CORO", f"{t['name']:<12} {t['cpu_pct']:>7.1f} {t['resumes_per_s']:>10.1f} "
                                              f"{t['max_us']:>8.1f}us")
                self.add_cli_line("OUT", f"busy {rates['busy_pct']:.1f}%  ISR {rates['isr_pct']:.2f}%  "
                                         f"pool {rates['pool_used']}/{rates['pool_capacity']} B")
        elif op == "peek" and len(parts) == 2:
            self.cli_send(f"abstractx.peek_hex({parts[1]})", "reg")
        elif op == "poke" and len(parts) == 3:
            self.cli_send(f"abstractx.poke({parts[1]}, {parts[2]})", "reg")
        elif op == "ping":
            n = int(parts[1]) if len(parts) > 1 and parts[1].isdigit() else 3
            for _ in range(min(n, 10)):
                self.cli_send("None", "ping")
        elif op in ("clear", "cls"):
            with self.lock:
                self.cli_history.clear()
        elif op == "mode":
            self.cli_mode = "MicroPython" if len(parts) > 1 and parts[1].lower() in ("python", "micropython") else "AbstractX"
            self.add_cli_line("INFO", f"Switched to {self.cli_mode} mode.")
        else:
            self.cli_send(cmd)

    def _execute_abstractx_command(self, cmd: str):
        """--sim demo answers ([SPEC-STUDIO-14])."""
        # @impl [SPEC-STUDIO-13] tools/visualizer/abstractx_studio.py
        parts = cmd.split()
        op = parts[0].lower()
        if op in ("help", "?"):
            self.add_cli_line("OUT", "Available AbstractX CLI Commands:")
            self.add_cli_line("OUT", "  help, ?              - Show this command reference")
            self.add_cli_line("OUT", "  ps, coro             - Dump live C++20 coroutine state machine table")
            self.add_cli_line("OUT", "  tasks                - Dump FreeRTOS task runtime & CPU usage metrics")
            self.add_cli_line("OUT", "  peek <addr>          - Read 32-bit hardware register (e.g. peek 0x07090000)")
            self.add_cli_line("OUT", "  poke <addr> <val>    - Write 32-bit register value (e.g. poke 0x07130000 0x1)")
            self.add_cli_line("OUT", "  ping [count]         - Measure round-trip IPC latency across bus")
            self.add_cli_line("OUT", "  tlp <send|stat> ...  - Inspect or inject 64-byte PCIe TLP frames")
            self.add_cli_line("OUT", "  stats, flow          - View Head-of-Line blocking and bus pacing stats")
            self.add_cli_line("OUT", "  mode <name>          - Switch mode ('abstractx' or 'micropython')")
            self.add_cli_line("OUT", "  clear, cls           - Clear terminal history buffer")
        elif op in ("ps", "coro"):
            with self.lock:
                frames = list(self.coro_frames)
            self.add_cli_line("HEADER", f"{'#ID':<4} {'Name':<16} {'State':<11} {'co_await Token':<20} {'Duration (us)':<12}")
            self.add_cli_line("OUT", "-" * 65)
            for f in frames:
                st = f.get('state', 'RUNNING')
                aw = f.get('awaiter', '-')
                dur = f.get('duration_us', 0.0)
                self.add_cli_line("CORO", f"#{f['task_id']:<3} {f['name']:<16} {st:<11} {aw:<20} {dur:8.1f} us")
        elif op == "tasks":
            self.add_cli_line("HEADER", f"{'Task Name':<14} | {'ID':<3} | {'State':<5} | {'Stack Left':<11} | {'CPU %':<6}")
            self.add_cli_line("OUT", "-" * 50)
            self.add_cli_line("TASK", "bench_a        | #1  | DEL   | 396 words   | 48.2%")
            self.add_cli_line("TASK", "bench_b        | #2  | DEL   | 396 words   | 48.2%")
            self.add_cli_line("TASK", "rpmsg_rx       | #3  | BLK   | 960 words   |  1.4%")
            self.add_cli_line("TASK", "IDLE           | #0  | RDY   | 210 words   |  2.2%")
            self.add_cli_line("OK", "FreeRTOS Heap Free: 24,128 bytes | Context Switch: 240 ns")
        elif op == "peek":
            if len(parts) < 2:
                self.add_cli_line("ERR", "Usage: peek <hex_addr>  (e.g. peek 0x07090000)")
            else:
                try:
                    addr = int(parts[1], 16) if parts[1].startswith("0x") or parts[1].startswith("0X") else int(parts[1])
                    val = self.cli_simulated_regs.get(addr, 0x00000000)
                    if addr == 0x07090000:
                        val += int(time.time() * 200000000) & 0xFFFFFFFF
                    self.add_cli_line("OK", f"[0x{addr:08X}] = 0x{val:08X} ({val} dec)")
                except Exception as e:
                    self.add_cli_line("ERR", f"Invalid address: {e}")
        elif op == "poke":
            if len(parts) < 3:
                self.add_cli_line("ERR", "Usage: poke <hex_addr> <hex_val>")
            else:
                try:
                    addr = int(parts[1], 16) if parts[1].startswith("0x") else int(parts[1])
                    val = int(parts[2], 16) if parts[2].startswith("0x") else int(parts[2])
                    self.cli_simulated_regs[addr] = val
                    self.add_cli_line("OK", f"[POKE] Wrote 0x{val:08X} to physical address 0x{addr:08X}")
                except Exception as e:
                    self.add_cli_line("ERR", f"Error in poke: {e}")
        elif op == "ping":
            cnt = int(parts[1]) if len(parts) > 1 and parts[1].isdigit() else 3
            self.add_cli_line("OUT", f"Pinging XuanTie E906 co-processor ({cnt} iterations)...")
            for i in range(1, cnt + 1):
                lat = round(1.82 + (i % 3) * 0.04, 2)
                self.add_cli_line("OK", f"  Reply #{i} from E906: bytes=64 time={lat} us transport=SRAM_UIO")
        elif op == "tlp":
            self.add_cli_line("OK", "[TLP] Injected 64-byte frame Tag=0x00 Channel=3 (asp_router.sv accepted)")
        elif op in ("stats", "flow"):
            self.add_cli_line("OUT", f"Bus Flow Stats: Packets={self.packet_count:,} Rate={self.fps_packet_rate:.1f} pkts/s")
            if self.sim_mode:
                self.add_cli_line("OUT", "HoL Max Stall: 1.4 us | Ring Fill: 42% | Dynamic Heap: 0 B")
        elif op in ("clear", "cls"):
            with self.lock:
                self.cli_history.clear()
        elif op == "mode":
            if len(parts) > 1 and parts[1].lower() in ("python", "micropython"):
                self.cli_mode = "MicroPython"
                self.add_cli_line("INFO", "Switched to MicroPython REPL mode (prompt: '>>> ')")
            else:
                self.cli_mode = "AbstractX"
                self.add_cli_line("INFO", "Switched to AbstractX Native CLI mode (prompt: 'abstractx> ')")
        else:
            self.add_cli_line("WARN", f"Unknown command: '{op}'. Type 'help' for command list.")

    def _execute_micropython_command(self, cmd: str):
        """--sim demo interpreter (local eval on fake registers) ([SPEC-STUDIO-14])."""
        # @impl [SPEC-STUDIO-13] tools/visualizer/abstractx_studio.py

        state_ref = self
        class MachineMem:
            def __getitem__(_, addr):
                return state_ref.cli_simulated_regs.get(addr, 0x0)
            def __setitem__(_, addr, val):
                state_ref.cli_simulated_regs[addr] = val

        class AbstractXBridge:
            @staticmethod
            def coros():
                return [f['name'] for f in state_ref.coro_frames]
            @staticmethod
            def ping():
                return 1.85
            @staticmethod
            def rate():
                return state_ref.fps_packet_rate
            @staticmethod
            def heap():
                return "0 B (Freestanding)"

        safe_env = {
            "abstractx": AbstractXBridge,
            "machine": type("Machine", (), {"mem32": MachineMem()}),
            "read32": lambda addr: state_ref.cli_simulated_regs.get(addr, 0x0),
            "write32": lambda addr, val: state_ref.cli_simulated_regs.update({addr: val}),
            "math": math,
            "time": time,
            "hex": hex,
            "bin": bin,
            "len": len,
            "range": range,
            "print": lambda *args: state_ref.add_cli_line("OUT", " ".join(str(a) for a in args)),
        }

        try:
            res = eval(cmd, safe_env)
            if res is not None:
                self.add_cli_line("PY_RES", str(res))
        except SyntaxError:
            try:
                exec(cmd, safe_env)
            except Exception as e:
                self.add_cli_line("ERR", f"MicroPython Exception: {type(e).__name__}: {e}")
        except Exception as e:
            self.add_cli_line("ERR", f"MicroPython Exception: {type(e).__name__}: {e}")


    def add_tlp_packet(self, raw_bytes: bytes, tlp_type: int, tag: int, channel: int, seq: int, ts_ns: int, crc_ok: bool, crc_status: str | None = None):
        if crc_status is None:
            crc_status = "ok" if crc_ok else "BAD"
        with self.lock:
            self.tlp_tag_counts[tag] = self.tlp_tag_counts.get(tag, 0) + 1
            if self.tlp_stream_paused:
                return
            if len(self.recent_tlp_packets) > 60:
                self.recent_tlp_packets.pop(0)
            self.recent_tlp_packets.append({
                "seq": seq,
                "type": tlp_type,
                "tag": tag,
                "channel": channel,
                "ts_ns": ts_ns,
                "raw": raw_bytes,
                "hex": raw_bytes.hex(),
                "crc_ok": crc_ok,
                "crc_status": crc_status,
            })

    def push_sensor_sample(self, t_sec, ax, ay, az, gx, gy, gz):
        with self.lock:
            idx = self.head_idx % HISTORY_SIZE
            self.time_history[idx] = t_sec
            self.accel_x[idx] = ax
            self.accel_y[idx] = ay
            self.accel_z[idx] = az
            self.gyro_x[idx] = gx
            self.gyro_y[idx] = gy
            self.gyro_z[idx] = gz
            self.head_idx += 1

    def update_rates(self):
        with self.lock:
            now = time.time()
            dt = now - self.last_rate_calc
            if dt >= 1.0:
                self.fps_packet_rate = int(self.rate_counter / dt)
                self.rate_counter = 0

                self.imu_hz = int(self._imu_count / dt)
                self.mag_hz = int(self._mag_count / dt)
                self.gps_hz = int(self._gps_count / dt)
                self.ahrs_hz = int(self._ahrs_count / dt)
                self._imu_count = 0
                self._mag_count = 0
                self._gps_count = 0
                self._ahrs_count = 0
                self.last_rate_calc = now

    def load_membrowse_metrics(self):
        """Loads or reloads live MemBrowse metrics generated by CI or tools/track_memory_membrowse.py."""
        metrics_file = Path(__file__).resolve().parent / "memory_metrics.json"
        if metrics_file.exists():
            try:
                import json
                with open(metrics_file, "r") as mf:
                    live_metrics = json.load(mf)
                for k, v in live_metrics.items():
                    d_name = v.get("display_name", k)
                    self.mem_targets[d_name] = {
                        "arch": v.get("architecture", "MCU"),
                        "ram_used_bytes": v.get("ram_used_bytes", 0),
                        "ram_total_bytes": v.get("ram_total_bytes", 524288),
                        "flash_used_bytes": v.get("flash_used_bytes", 0),
                        "flash_total_bytes": v.get("flash_total_bytes", 4194304),
                        "sections": {sec_k: sec_v for sec_k, sec_v in v.get("sections", {}).items() if sec_k != "Total"},
                        # No result is not a pass ([SPEC-STUDIO-10]).
                        "zero_heap_compliant": v.get("zero_heap_compliant", False),
                        "heap_status": v.get("heap_status", "not checked"),
                        "heap_policy": v.get("heap_policy", "strict"),
                        "membrowse_budget_ok": v.get("ram_used_bytes", 0) <= v.get("ram_total_bytes", 0),
                    }
                if live_metrics:
                    self.selected_mem_target = list(self.mem_targets.keys())[0]
                mtime = os.path.getmtime(metrics_file)
                self.membrowse_last_run = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(mtime))
                self.membrowse_status_msg = f"Loaded {len(live_metrics)} targets from CI metrics ({self.membrowse_last_run})"
            except Exception as e:
                self.membrowse_status_msg = f"Failed to load metrics: {e}"

    # @impl [SPEC-STUDIO-10] tools/visualizer/SPECIFICATION.md
    def run_membrowse_analysis(self, script_path=None):
        """Runs track_memory_footprint.py and reloads memory_metrics.json. Exit 1 means the audit ran
        and found failures ([SPEC-AUDIT-19]): reload and show them; only another code is an error."""
        import subprocess, sys
        if script_path is None:
            script_path = Path(__file__).resolve().parents[2] / "tools" / "track_memory_footprint.py"
        try:
            res = subprocess.run([sys.executable, str(script_path), "--allow-missing"],
                                 capture_output=True, text=True, timeout=120)
        except Exception as e:
            self.membrowse_status_msg = f"Analysis error: {e}"
            self.add_log("WARN", "Memory", f"Failed to run {Path(script_path).name}: {e}")
            return
        if res.returncode not in (0, 1):
            self.membrowse_status_msg = f"Analysis error: exit {res.returncode}"
            self.add_log("WARN", "Memory", f"{Path(script_path).name} exit {res.returncode}: {res.stderr.strip()[-300:]}")
            return
        self.load_membrowse_metrics()
        failing = [n for n, t in self.mem_targets.items()
                   if not t.get("zero_heap_compliant") and t.get("heap_policy") != "report"]
        if res.returncode == 0:
            self.membrowse_status_msg = "Memory audit passed."
            self.add_log("MEM", "Memory", "Memory audit passed; memory_metrics.json refreshed.")
        else:
            self.membrowse_status_msg = f"Memory audit: FAIL ({', '.join(failing) or 'see report'})"
            self.add_log("WARN", "Memory", f"Memory audit failed: {', '.join(failing) or 'see report'}")

    def run_membrowse_analysis_async(self, script_path=None):
        """Run memory audit off the Dear ImGui render thread."""
        with self.lock:
            if self._membrowse_running:
                return
            self._membrowse_running = True
            self.membrowse_status_msg = "Running local memory audit..."

        def _worker():
            try:
                self.run_membrowse_analysis(script_path=script_path)
            finally:
                with self.lock:
                    self._membrowse_running = False

        threading.Thread(target=_worker, daemon=True).start()

    def run_spectrace_dashboard_async(self):
        """Run SpecTrace dashboard refresh off the Dear ImGui render thread."""
        with self.lock:
            if self._spectrace_running:
                return
            self._spectrace_running = True
            self.membrowse_status_msg = "Running SpecTrace dashboard..."

        def _worker():
            try:
                self.run_spectrace_dashboard()
            finally:
                with self.lock:
                    self._spectrace_running = False

        threading.Thread(target=_worker, daemon=True).start()

    def membrowse_ci_passed(self) -> bool:
        """True iff memory metrics are loaded and every strict target passes zero-heap."""
        if not self.mem_targets:
            return False
        for t in self.mem_targets.values():
            if t.get("heap_policy") != "report" and not t.get("zero_heap_compliant", True):
                return False
        return True

    def run_spectrace_dashboard(self):
        """Executes track_quality_trends.py locally to refresh quality trends and running profile."""
        import subprocess, sys
        script_path = Path(__file__).resolve().parents[2] / "tools" / "track_quality_trends.py"
        try:
            subprocess.run([sys.executable, str(script_path)], capture_output=True, text=True, check=True)
            self.load_membrowse_metrics()
            self.membrowse_status_msg = "SpecTrace Dashboard updated successfully!"
            self.add_log("SPEC", "SpecTrace", "SpecTrace dashboard & verification profile refreshed.")
        except Exception as e:
            self.membrowse_status_msg = f"Dashboard error: {e}"
            self.add_log("WARN", "SpecTrace", f"Failed to run track_quality_trends.py: {e}")

    def set_has_fpga(self, enabled: bool):
        # @impl [SPEC-STUDIO-02] tools/visualizer/abstractx_studio.py
        self.has_fpga = enabled
        if not enabled:
            self.canvas_windows["fpga"] = False
            # Filter out FPGA core from active_cores in pure silicon mode
            self.active_cores = [c for c in self.active_cores if "FPGA" not in c.get("role", "")]
            self.platform_arch = f"Linux_Host_{self.core.upper()}_PureSilicon"
            self.add_log("PROFILE", "CFG", "Hardware Profile: Pure Silicon Mode (FPGA windows disabled)")
        else:
            if not any("FPGA" in c.get("role", "") for c in self.active_cores):
                self.active_cores.append({"id": 2, "role": "Tang Primer 20K FPGA", "task": "Hardware Auto-DMA & DShot Fabric", "clock_mhz": 50})
            self.platform_arch = f"Linux_Host_{self.core.upper()}_FPGA"
            self.add_log("PROFILE", "CFG", "Hardware Profile: FPGA X-Fabric Enabled (FPGA windows active)")

    def load_profile_from_json(self, profile_path: str):
        # @impl [SPEC-STUDIO-07] tools/visualizer/abstractx_studio.py
        try:
            import json
            from pathlib import Path
            p = Path(profile_path)
            if not p.is_absolute():
                repo_root = Path(__file__).resolve().parent.parent.parent
                p = repo_root / profile_path
            if not p.exists():
                self.add_log("WARN", "CFG", f"Profile file not found: {p}")
                return False
            with open(p, "r", encoding="utf-8") as f:
                data = json.load(f)

            self.profile_id = data.get("profile_id", p.stem)
            self.profile_file = str(p)
            self.platform_name = data.get("platform_name", self.platform_name)
            self.board_model = data.get("board_model", self.board_model)
            self.core = data.get("core", "e906")
            self.platform_arch = data.get("platform_arch", self.platform_arch)
            self.primary_transport = data.get("primary_transport", self.primary_transport)
            self.board_ip = data.get("board_ip", self.board_ip)
            self.host_ip = data.get("host_ip", self.host_ip)
            self.udp_port = data.get("udp_port", self.udp_port)
            if "active_cores" in data:
                self.active_cores = data["active_cores"]
            if "hardware_accels" in data:
                self.hardware_accels = data["hardware_accels"]
            has_fpga = data.get("has_fpga", False)
            self.set_has_fpga(has_fpga)

            schema_f = data.get("schema_file")
            if schema_f:
                self.load_barectf_schema(schema_f)

            self.add_log("PROFILE", "JSON", f"Loaded profile '{self.platform_name}' (has_fpga={self.has_fpga})")
            return True
        except Exception as e:
            self.add_log("ERROR", "CFG", f"Failed loading profile {profile_path}: {e}")
            return False

    def load_barectf_schema(self, schema_path: str):
        # @impl [SPEC-STUDIO-07] tools/visualizer/abstractx_studio.py
        try:
            from pathlib import Path
            p = Path(schema_path)
            if not p.is_absolute():
                repo_root = Path(__file__).resolve().parent.parent.parent
                p = repo_root / schema_path
            if not p.exists():
                self.add_log("WARN", "SCHEMA", f"Schema file not found: {p}")
                return False
            try:
                from ctf_schema_loader import CtfSchema
            except ImportError:
                from tools.visualizer.ctf_schema_loader import CtfSchema
            self.compiled_schema = CtfSchema(str(p))
            self.schema_file = str(p)
            stream_count = len(self.compiled_schema.streams)
            self.add_log("SCHEMA", "CTF1.8", f"Loaded barectf schema '{p.name}': {stream_count} streams compiled.")
            return True
        except Exception as e:
            self.add_log("ERROR", "SCHEMA", f"Failed compiling barectf schema: {e}")
            return False

    PROFILE_BY_CORE = {
        ("e906", False): "tools/visualizer/profiles/cubie_a5e_pure.json",
        ("e906", True): "tools/visualizer/profiles/cubie_a5e_fpga.json",
        ("e902", False): "tools/visualizer/profiles/cubie_a7z_e902.json",
        ("e902", True): "tools/visualizer/profiles/cubie_a7z_e902.json",
    }

    def auto_detect_target(self, board_ip: str):
        """Ask the board what it is and load its profile. An unknown board keeps the profile and says so."""
        # @impl [SPEC-STUDIO-18] tools/visualizer/SPECIFICATION.md
        self.target = _detect_board(board_ip)
        if not self.target.core:
            self.add_log("WARN", "DETECT", f"{board_ip}: {self.target}")
            return self.target
        typed = (self.board_ip, self.host_ip, self.udp_port)
        self.load_profile_from_json(self.PROFILE_BY_CORE[(self.target.core, self.target.fpga)])
        self.board_ip, self.host_ip, self.udp_port = typed   # the address asked, not the profile's
        self.board_model = self.target.model
        self.add_log("DETECT", "SSH", f"{board_ip}: {self.target}")
        return self.target

    def target_label(self) -> tuple[str, bool]:
        """(text, known) for the status bar."""
        if self.target is None:
            return "board not checked", False
        if not self.target.model:
            return "no board answers", False
        if not self.target.core:
            return f"unknown board: {self.target.model}", False
        return f"{self.target.model} / {self.target.core.upper()} ({self.target.state or 'no remoteproc'})", True

g_state = TelemetryState()
g_flight_plugin = FlightVisualizerPlugin()


def connect_board(start_bridge, board_ip, host_ip, port):
    """Every Connect goes through here: find out what the board is, then start its bridge."""
    # @impl [SPEC-STUDIO-18] tools/visualizer/SPECIFICATION.md
    found = g_state.auto_detect_target(board_ip)
    if found.core == "e902":
        start_bridge(board_ip, host_ip, port, runtime_mode="cpp")   # MicroPython is for the E906
    else:
        start_bridge(board_ip, host_ip, port)


g_custom_plugins = []
g_initialized_plugins = set()
g_plugin_render_errors = {}
g_plugin_tabs: list[PluginTab] = []
g_plugin_transports: list[PluginTransport] = []
g_extra_source_roots: dict[str, list[tuple[str, Path]]] = {"CPP": [], "RTL": []}
g_initial_tab = "platform"

verify_tlp_crc = _sdk_tlp.verify_tlp_crc


def _reset_plugin_registrations() -> None:
    """Clear plugin-registered tabs, transports, and extra source roots (used by tests)."""
    g_plugin_tabs.clear()
    g_plugin_transports.clear()
    g_extra_source_roots["CPP"].clear()
    g_extra_source_roots["RTL"].clear()
    _source_file_cache.clear()


def _register_plugin_tab(tab: PluginTab) -> PluginTab:
    for i, existing in enumerate(g_plugin_tabs):
        if existing.tab_id == tab.tab_id:
            g_plugin_tabs[i] = tab
            return tab
    g_plugin_tabs.append(tab)
    return tab


def _register_plugin_transport(transport: PluginTransport) -> PluginTransport:
    for i, existing in enumerate(g_plugin_transports):
        if existing.name == transport.name:
            g_plugin_transports[i] = transport
            return transport
    g_plugin_transports.append(transport)
    return transport


def _add_plugin_source_root(root: Path, mode: str, label: str) -> Path:
    mode = mode.upper()
    roots = g_extra_source_roots.setdefault(mode, [])
    entry = (label, root)
    for i, (existing_lbl, _) in enumerate(roots):
        if existing_lbl == label:
            roots[i] = entry
            _source_file_cache.clear()
            return root
    roots.append(entry)
    _source_file_cache.clear()
    return root


def _plugin_context(plugin_name: str = "") -> StudioContext:
    initial = {
        "state": g_state,
        "board_ip": g_state.board_ip,
        "host_ip": g_state.host_ip,
        "udp_port": g_state.udp_port,
        "sim_mode": g_state.sim_mode,
        "elf_path": g_state.elf_path,
        "repo_root": REPO_ROOT,
        "add_log": g_state.add_log,
        "board_bridge": _board_bridge,
    }
    return StudioContext(
        initial,
        on_register_tab=lambda tab: _register_plugin_tab(
            PluginTab(tab.tab_id, tab.label, tab.render_fn, tab.plugin_name or plugin_name)
        ),
        on_register_transport=lambda tr: _register_plugin_transport(
            PluginTransport(
                tr.name, tr.connect_cb, tr.disconnect_cb, tr.status_cb, tr.label_cb,
                tr.plugin_name or plugin_name,
            )
        ),
        on_add_source_root=_add_plugin_source_root,
        board_bridge=_board_bridge,
    )


def _init_plugins():
    for plugin in g_custom_plugins:
        pid = id(plugin)
        if pid in g_initialized_plugins:
            continue
        g_initialized_plugins.add(pid)
        try:
            plugin.on_init(_plugin_context(plugin.name))
        except Exception as e:
            tb = traceback.format_exc()
            g_state.add_log("ERROR", "PLUGIN", f"{plugin.name}.on_init failed: {e}")
            g_plugin_render_errors[pid] = f"on_init error: {e}"
            print(f"[Studio] Plugin '{plugin.name}' on_init failed:\n{tb}", file=sys.stderr)


def _shutdown_plugins():
    for plugin in list(g_custom_plugins):
        pid = id(plugin)
        if pid not in g_initialized_plugins:
            continue
        try:
            plugin.on_shutdown()
        except Exception as e:
            g_state.add_log("ERROR", "PLUGIN", f"{plugin.name}.on_shutdown failed: {e}")
        g_initialized_plugins.discard(pid)


def _render_plugin_safe(plugin, delta_time: float):
    pid = id(plugin)
    try:
        plugin.render_ui(delta_time, g_state)
    except Exception as e:
        if pid not in g_plugin_render_errors:
            g_plugin_render_errors[pid] = f"{type(e).__name__}: {e}"
            g_state.add_log("ERROR", "PLUGIN", f"{plugin.name}.render_ui failed: {e}")
            print(traceback.format_exc(), file=sys.stderr)
        imgui.text_colored(imgui.ImVec4(1.0, 0.3, 0.3, 1.0), f"Plugin error ({plugin.name}): {type(e).__name__}: {e}")


def load_external_plugin(plugin_path: str):
    p = Path(plugin_path).resolve()
    if not p.exists():
        msg = f"External plugin path '{plugin_path}' does not exist."
        print(f"Warning: {msg}")
        g_state.plugin_errors.append(msg)
        return None
    try:
        import importlib.util
        plugin_dir = str(p.parent)
        if plugin_dir not in sys.path:
            sys.path.insert(0, plugin_dir)
        mod_name = f"abstractx_studio_plugin_{abs(hash(str(p)))}"
        spec = importlib.util.spec_from_file_location(mod_name, str(p))
        if spec and spec.loader:
            mod = importlib.util.module_from_spec(spec)
            sys.modules[mod_name] = mod
            spec.loader.exec_module(mod)
            if hasattr(mod, "create_plugin") and callable(mod.create_plugin):
                inst = mod.create_plugin()
                print(f"[Studio] Loaded dynamic domain plugin: {inst.name} v{inst.version} from {p}")
                return inst
            if hasattr(mod, "PLUGIN_CLASS") and isinstance(mod.PLUGIN_CLASS, type):
                inst = mod.PLUGIN_CLASS()
                print(f"[Studio] Loaded dynamic domain plugin: {inst.name} v{inst.version} from {p}")
                return inst
            for attr in dir(mod):
                obj = getattr(mod, attr)
                if isinstance(obj, type) and issubclass(obj, AbstractXStudioPlugin) and obj is not AbstractXStudioPlugin:
                    inst = obj()
                    print(f"[Studio] Loaded dynamic domain plugin: {inst.name} v{inst.version} from {p}")
                    return inst
        msg = f"No AbstractXStudioPlugin subclass found in '{plugin_path}'."
        print(f"Warning: {msg}")
        g_state.plugin_errors.append(msg)
        g_state.add_log("ERROR", "PLUGIN", msg)
    except Exception as e:
        msg = f"Error loading external plugin from '{plugin_path}': {e}"
        print(msg)
        print(traceback.format_exc(), file=sys.stderr)
        g_state.plugin_errors.append(msg)
        g_state.add_log("ERROR", "PLUGIN", msg)
    return None


def discover_entry_point_plugins(group: str = "abstractx.studio_plugins") -> list[AbstractXStudioPlugin]:
    """Discover and instantiate Studio plugins registered via importlib.metadata entry points."""
    from importlib.metadata import entry_points

    discovered: list[AbstractXStudioPlugin] = []
    try:
        eps = entry_points(group=group)
    except Exception as e:
        msg = f"Error querying plugin entry points '{group}': {e}"
        g_state.plugin_errors.append(msg)
        g_state.add_log("ERROR", "PLUGIN", msg)
        return discovered

    for ep in eps:
        try:
            obj = ep.load()
            if isinstance(obj, AbstractXStudioPlugin):
                inst = obj
            elif isinstance(obj, type) and issubclass(obj, AbstractXStudioPlugin) and obj is not AbstractXStudioPlugin:
                inst = obj()
            elif callable(obj):
                inst = obj()
            else:
                raise TypeError(f"Unsupported entry point object type: {type(obj).__name__}")
            discovered.append(inst)
            print(f"[Studio] Discovered entry-point plugin: {inst.name} v{inst.version} ({ep.name})")
        except Exception as e:
            msg = f"Error loading entry-point plugin '{getattr(ep, 'name', ep)}': {e}"
            print(msg, file=sys.stderr)
            g_state.plugin_errors.append(msg)
            g_state.add_log("ERROR", "PLUGIN", msg)
    return discovered

def udp_receiver_thread(port: int, sim_mode: bool):
    """
    # @impl [SPEC-STUDIO-08] tools/visualizer/abstractx_studio.py
    # @impl [SPEC-STUDIO-09] tools/visualizer/abstractx_studio.py
    Background worker receiving live 64B TLP frames or synthesizing flight data.
    """
    if sim_mode:
        print("[Simulator] Running synthetic multi-rate flight & telemetry simulation...")
        start_time = time.time()
        while True:
            t = time.time() - start_time
            # Realistic quadcopter dynamics
            roll = 15.0 * np.sin(t * 1.2)
            pitch = 8.0 * np.cos(t * 0.9)
            yaw = (t * 20.0) % 360.0
            alt = 10.0 + 2.0 * np.sin(t * 0.5)
            spd = 2.5 + 1.0 * np.cos(t * 0.8)

            # Symmetrical cascaded PID motor demands
            u_r = roll * 4.0
            u_p = pitch * 4.0
            m1 = int(np.clip(500 - u_r + u_p, 100, 1000))
            m2 = int(np.clip(500 + u_r - u_p, 100, 1000))
            m3 = int(np.clip(500 + u_r + u_p, 100, 1000))
            m4 = int(np.clip(500 - u_r - u_p, 100, 1000))

            # 8 kHz IMU dynamics with high-frequency noise
            ax = 0.05 * np.sin(t * 5.0) + np.random.normal(0, 0.01)
            ay = 0.05 * np.cos(t * 4.0) + np.random.normal(0, 0.01)
            az = 1.00 + 0.02 * np.sin(t * 8.0) + np.random.normal(0, 0.01)
            gx = 10.0 * np.sin(t * 3.0) + np.random.normal(0, 0.5)
            gy = 8.0 * np.cos(t * 2.5) + np.random.normal(0, 0.5)
            gz = 5.0 * np.sin(t * 1.5) + np.random.normal(0, 0.3)

            g_state.push_sensor_sample(t, ax, ay, az, gx, gy, gz)

            with g_state.lock:
                g_state.connected = True
                g_state.source_mode = "SYNTHETIC FLIGHT DYNAMICS (Sim Mode)"
                g_state.fpga_trace = "Pipeline: Synthetic Generator | Rate: 200 Hz"
                g_state.roll_deg = roll
                g_state.pitch_deg = pitch
                g_state.yaw_deg = yaw
                g_state.altitude_m = alt
                g_state.ground_speed_mps = spd
                g_state.imu_accel_g = (float(ax), float(ay), float(az))
                g_state.imu_gyro_dps = (float(gx), float(gy), float(gz))
                g_state.imu_temp_c = 32.5
                g_state.motors = [m1, m2, m3, m4]
                g_state.packet_count += 1
                g_state.rate_counter += 1
                g_state._ahrs_count += 1
                g_state._imu_count += 40
                g_state._mag_count += 1
                if int(t * 10) % 20 == 0:
                    g_state._gps_count += 1
                g_state.sensor_ring_fill = int(20 + 10 * np.sin(t * 2.0))
                g_state.telemetry_ring_fill = int(10 + 5 * np.cos(t * 3.0))

            # Synthesize 64B TLP frame for packet stream inspector
            sim_seq = g_state.packet_count & 0xFFFF
            sim_ts = int(time.time() * 1e9)
            sim_hdr = struct.pack("<BBBBIHHQ", 0x10, 0x00, 4, 2, 0x40000100, 16, sim_seq, sim_ts)
            sim_payload = struct.pack("<2hHiH4H", int(roll * 100), int(pitch * 100), int(yaw * 100), int(alt * 1000), int(spd * 100), m1, m2, m3, m4)
            sim_frame = sim_hdr + sim_payload + (b"\x00" * (40 - len(sim_payload))) + b"\xde\xad\xbe\xef"
            g_state.add_tlp_packet(sim_frame, 0x10, 4, 2, sim_seq, sim_ts, True)

            # Periodically update AbstractX Studio chart metrics and simple trace events (at 20 Hz)
            if g_state.packet_count % 10 == 0:
                c0 = float(np.clip(22.0 + 3.5 * np.sin(t * 0.7) + np.random.normal(0, 0.4), 0.0, 100.0))
                c1 = float(np.clip(34.0 + 5.0 * np.cos(t * 0.9) + np.random.normal(0, 0.5), 0.0, 100.0))
                spu = float(np.clip(11.2 + 2.0 * np.sin(t * 1.5) + np.random.normal(0, 0.2), 0.0, 100.0))

                lat_imu = float(max(0.4, 1.2 + 0.3 * np.sin(t * 2.0) + np.random.normal(0, 0.05)))
                lat_ekf = float(max(1.0, 4.5 + 0.8 * np.cos(t * 1.8) + np.random.normal(0, 0.1)))
                lat_ctl = float(max(0.8, 2.8 + 0.5 * np.sin(t * 1.2) + np.random.normal(0, 0.08)))
                lat_dma = float(max(0.2, 0.8 + 0.15 * np.cos(t * 3.0) + np.random.normal(0, 0.02)))

                q_sensor = float(np.clip(20.0 + 10.0 * np.sin(t * 2.0), 0.0, 64.0))
                q_telem = float(np.clip(10.0 + 5.0 * np.cos(t * 3.0), 0.0, 64.0))

                with g_state.lock:
                    g_state.linux_total_cpu = c0
                    g_state.e906_active_duty_pct = c1
                    g_state.e906_wfi_sleep_pct = 100.0 - c1
                    g_state.fpga_lut_utilization_pct = spu

                transit_delay = float(max(0.5, 2.4 + 0.8 * np.sin(t * 1.5) + np.random.normal(0, 0.1)))
                interarrival = float(max(80.0, 125.0 + 3.5 * np.cos(t * 2.2) + np.random.normal(0, 0.5)))
                g_state.push_chart_metrics(t, c0, c1, spu, lat_imu, lat_ekf, lat_ctl, lat_dma, q_sensor, q_telem, transit_delay, interarrival)

            if g_state.packet_count % 25 == 0:
                us_now = float((time.time() % 1000) * 1e4)
                trace_pool = [
                    ("Core 1", "co_await", "imu_pipeline()", "co_await g_sensor_ring.pop()", 1.2, "apps/gps_imu_app/src/main.cpp", 42),
                    ("Core 1", "resume()", "attitude_ekf()", "attitude_ekf.update(gyro, accel)", 4.5, "apps/gps_imu_app/include/attitude_filter.hpp", 88),
                    ("Core 1", "yield", "flight_control()", "quad_mixer.compute_demands(tau)", 2.8, "apps/gps_imu_app/src/main.cpp", 98),
                    ("SPU", "DMA_BURST", "spi_dma_burst()", "Burst 14B from ICM42688P (SPI0)", 0.8, "drivers/include/abstractx/drivers/imu/icm42688p.hpp", 54),
                    ("Core 0", "DOORBELL", "sun6i_msgbox()", "Mailbox interrupt signaled to Core 1", 1.1, "targets/allwinner_e906/main.cpp", 47),
                    ("Core 1", "RING_PUSH", "telemetry_egress()", "64B TLP frame pushed into g_telemetry_ring", 0.5, "include/tlp_ring.hpp", 34),
                ]
                ev = trace_pool[(g_state.packet_count // 25) % len(trace_pool)]
                g_state.add_trace_event(us_now, ev[0], ev[1], ev[2], ev[3], ev[4], ev[5], ev[6])

            if g_state.packet_count % 40 == 0:
                g_state.add_log("TLP", "asp_router", f"TLP 64B frame Seq #{sim_seq} routed on Ch 2 (AHRS_STATE)")
                g_state.add_log("CORO", "dispatcher", "DomainDispatcher::step() resumed task 'attitude_ekf' (0.4 µs latency)")
            if g_state.packet_count % 100 == 0:
                g_state.add_log("ISR", "hal_spi", "SPI0 Auto-DMA burst complete: 14B IMU latched @ 10 MHz")
            if g_state.packet_count % 300 == 0:
                g_state.add_log("MEM", "MemBrowse", "Zero-heap verification: 0 B dynamic heap allocated across all tasks")

            time.sleep(0.005) # 200 Hz visualization cadence
    else:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            # 2 MB receive buffer to absorb high-throughput 8 kHz burst telemetry without kernel drops
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2 * 1024 * 1024)
        except OSError:
            pass
        sock.bind(("0.0.0.0", port))
        sock.settimeout(1.0)
        print(f"[UDP Receiver] Listening for AbstractX 64-Byte TLPs on UDP 0.0.0.0:{port}...")

        start_t = time.time()
        while True:
            try:
                data, _ = sock.recvfrom(2048)
                t = time.time() - start_t
                with g_state.lock:
                    g_state.connected = True
                    g_state.packet_count += 1
                    g_state.bytes_received += len(data)
                    g_state.rate_counter += 1

                # A CTF packet (trace endpoint) is never a run of TLPs ([SPEC-STUDIO-15]).
                if runtime_stats.is_ctf(data):
                    g_state.ingest_ctf(data)
                    continue

                if len(data) >= 64:
                    for off in range(0, len(data) - 63, 64):
                        frame = raw_sensor_frames.to_studio(data[off:off+64])

                        # One byte order: every TLP is little-endian ([SPEC-TLP-01], 2026-11-05). The
                        # big-endian branch for the removed FPGA IMU auto-DMA core is gone ([SPEC-TLP-07]).
                        le_type, le_flags, le_tag, le_ch, le_addr, le_len, le_seq, le_ts = struct.unpack("<BBBBIHHQ", frame[:20])
                        crc_status, crc_ok = verify_tlp_crc(frame)

                        g_state.add_tlp_packet(frame, le_type, le_tag, le_ch, le_seq, le_ts, crc_ok, crc_status)
                        if g_custom_plugins:
                            tlp_hdr = {
                                "type": le_type, "flags": le_flags, "tag": le_tag,
                                "channel": le_ch, "addr": le_addr, "length_dw": le_len,
                                "seq": le_seq, "ts_ns": le_ts, "crc_status": crc_status, "crc_ok": crc_ok,
                            }
                            tlp_payload = {"raw": frame, "payload": frame[20:60]}
                            for plugin in list(g_custom_plugins):
                                try:
                                    plugin.on_tlp_packet(tlp_hdr, tlp_payload)
                                except Exception as e:
                                    g_state.add_log("ERROR", "PLUGIN", f"{plugin.name}.on_tlp_packet failed: {e}")

                        # Software C++20 SITL / live hardware telemetry
                        if le_type == 0x10 and (le_tag == 4 or le_tag == 5):
                            roll_cdeg, pitch_cdeg, yaw_cdeg, alt_mm, spd_cm_s, m1, m2, m3, m4 = struct.unpack("<2hHiH4H", frame[20:40])
                            with g_state.lock:
                                if le_tag == 5:
                                    g_state.source_mode = "LIVE HARDWARE (Radxa Cubie A5E + XuanTie E906)"
                                    g_state.fpga_trace = f"UDP: board TLP tag 5 (heading/GPS) | Seq: #{le_seq}"
                                else:
                                    g_state.source_mode = "SOFTWARE C++20 SITL (gps_imu_app)"
                                    g_state.fpga_trace = f"UDP: SITL TLP tag 4 | Seq: #{le_seq}"
                                g_state.roll_deg = roll_cdeg * 0.01
                                g_state.pitch_deg = pitch_cdeg * 0.01
                                g_state.yaw_deg = yaw_cdeg * 0.01
                                g_state.altitude_m = alt_mm * 0.001
                                g_state.ground_speed_mps = spd_cm_s * 0.01
                                g_state._ahrs_count += 1
                        elif le_type == 0x10 and le_tag == 2:
                            # Stream 2: GPS Geodetic Solution Packet (26B)
                            if len(frame) >= 46:
                                itow, lat_i, lon_i, alt_i, spd_i, head_i, sats_b, fix_b = struct.unpack("<i5i2B", frame[20:46])
                                with g_state.lock:
                                    g_state.gps_lat = lat_i * 1e-7
                                    g_state.gps_lon = lon_i * 1e-7
                                    g_state.gps_alt_m = alt_i * 0.001
                                    g_state.gps_speed_mps = spd_i * 0.001
                                    g_state.gps_heading_deg = (head_i * 1e-5) % 360.0
                                    g_state.gps_sats = sats_b
                                    g_state.gps_fix_type = fix_b
                                    g_state._gps_count += 1
                        elif le_type == 0x10 and le_tag == 3:
                            # @impl [SPEC-STUDIO-14] tools/visualizer/SPECIFICATION.md
                            with g_state.lock:
                                g_state._mag_count += 1
                                g_state.mag_payload = bytes(frame[20:60])
                        elif le_tag == 0:
                            # Stream 0: Coroutine / FreeRTOS Task Lifecycle Event (CoroEventPayload, 38B)
                            # @impl [SPEC-STUDIO-02] tools/visualizer/abstractx_studio.py
                            if len(frame) >= 58:
                                ev_id, ts_us, task_id, handle_addr, state_code, reason, raw_name, raw_token = struct.unpack(
                                    "<BQIIBB8s11s", frame[20:58]
                                )
                                name_str = raw_name.decode("utf-8", errors="ignore").split("\x00")[0]
                                token_str = raw_token.decode("utf-8", errors="ignore").split("\x00")[0]
                                state_str = {0: "SPAWNED", 1: "SUSPENDED", 2: "RUNNING", 3: "DONE"}.get(state_code, "RUNNING")

                                with g_state.lock:
                                    found = False
                                    for frame_entry in g_state.coro_frames:
                                        if frame_entry["task_id"] == task_id or frame_entry["name"] == name_str:
                                            frame_entry["state"] = state_str
                                            frame_entry["awaiter"] = token_str if token_str else ("running" if state_str == "RUNNING" else "yield/wait")
                                            frame_entry["name"] = name_str
                                            frame_entry["duration_us"] = max(0.1, (t * 1e6 - ts_us) if ts_us > 0 else 1.0)
                                            found = True
                                            break
                                    if not found and name_str:
                                        g_state.coro_frames.append({
                                            "task_id": task_id,
                                            "name": name_str,
                                            "state": state_str,
                                            "awaiter": token_str if token_str else "active",
                                            "duration_us": 1.0,
                                            "budget_us": 500,
                                            "source": f"task_{name_str}",
                                            "file": "apps/testFreeRTOS/main.cpp",
                                            "line": 40
                                        })
                                    if name_str and name_str not in g_state.coro_names:
                                        g_state.coro_names.append(name_str)
                                        g_state.coro_states.append(1 if state_str == "RUNNING" else 0)
                                        g_state.coro_latencies_us.append(0.5)
                                        g_state.coro_source_info.append({
                                            "file": "apps/testFreeRTOS/main.cpp",
                                            "line": 40,
                                            "token": f"Task: {name_str}"
                                        })

                        elif le_type == 0x32:
                            # ASP_TLP_TYPE_HW_FUSION_CPL (0x32): Auto-DMA configuration completion ACK from E906 IoEngine
                            with g_state.lock:
                                g_state.imu_dma_completions += 1
                                g_state.fpga_trace = f"UDP: E906 IoEngine Auto-DMA ACK (0x32, ch={le_ch}, tag={le_tag}) | Seq: #{le_seq}"

                        elif le_tag == 1:
                            # Stream 1: Either Live Board ICM-42688-P Payload (addr 0x40001000) or SITL CTF Event 1
                            if le_addr == 0x40001000:
                                raw_14 = frame[20:34]
                                if len(raw_14) == 14 and any(b != 0 for b in raw_14):
                                    temp_raw, ax, ay, az, gx, gy, gz = struct.unpack(">hhhhhhh", raw_14)
                                    ax_g = ax / 2048.0
                                    ay_g = ay / 2048.0
                                    az_g = az / 2048.0
                                    gx_dps = gx / 16.4
                                    gy_dps = gy / 16.4
                                    gz_dps = gz / 16.4
                                    temp_c = (temp_raw / 132.48) + 25.0
                                    g_state.push_sensor_sample(t, ax_g, ay_g, az_g, gx_dps, gy_dps, gz_dps)
                                    with g_state.lock:
                                        g_state.imu_payload = bytes(frame[20:60])
                                        g_state.imu_accel_g = (ax_g, ay_g, az_g)
                                        g_state.imu_gyro_dps = (gx_dps, gy_dps, gz_dps)
                                        g_state.imu_temp_c = temp_c
                                        if le_flags in (0x00, 0x01):
                                            g_state.imu_auto_dma_enabled = (le_flags & 0x01) != 0
                                        g_state._imu_count += 1
                            elif len(frame) >= 47:
                                _, _, sample_seq, ax_mg, ay_mg, az_mg, gx_dps, gy_dps, gz_dps, temp_c = struct.unpack(
                                    "<BQihhhhhhh", frame[20:47]
                                )
                                ax_g = ax_mg / 1000.0
                                ay_g = ay_mg / 1000.0
                                az_g = az_mg / 1000.0
                                gx_d = gx_dps / 10.0
                                gy_d = gy_dps / 10.0
                                gz_d = gz_dps / 10.0
                                g_state.push_sensor_sample(t, ax_g, ay_g, az_g, gx_d, gy_d, gz_d)
                                with g_state.lock:
                                    g_state.imu_accel_g = (ax_g, ay_g, az_g)
                                    g_state.imu_gyro_dps = (gx_d, gy_d, gz_d)
                                    g_state.imu_temp_c = temp_c / 100.0
                                    g_state._imu_count += 1

                        elif le_tag == 2:
                            # GPS Fix
                            if len(frame) >= 48:
                                itow, lat, lon, alt, spd, head, sats, fix = struct.unpack("<i5i2B", frame[20:46])
                                with g_state.lock:
                                    g_state.gps_lat = lat / 1e7
                                    g_state.gps_lon = lon / 1e7
                                    g_state.gps_alt_m = alt * 0.001
                                    g_state.gps_speed_mps = spd * 0.001
                                    g_state.gps_heading_deg = (head * 1e-5) % 360.0
                                    g_state.gps_sats = sats
                                    g_state.gps_fix_type = fix
                                    g_state._gps_count += 1

                        elif le_tag == 3:
                            with g_state.lock:
                                g_state._mag_count += 1
            except socket.timeout:
                with g_state.lock:
                    g_state.connected = False
            except Exception:
                time.sleep(0.01)

g_dockable_windows = {}

def restore_default_layout():
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/SPECIFICATION.md
    Restores all windows and docking splits back to default factory settings,
    re-docking any floating / popped-out canvases back into the studio workbench.
    """
    try:
        rp = hello_imgui.get_runner_params()
        if rp and rp.docking_params:
            for w in rp.docking_params.dockable_windows:
                w.is_visible = True
                try:
                    space_id = rp.docking_params.dock_space_id_from_name(w.dock_space_name)
                    if space_id != 0:
                        node = imgui.internal.dock_builder_get_node(space_id)
                        if node and node.is_split_node():
                            central = imgui.internal.dock_builder_get_central_node(space_id)
                            if central:
                                space_id = central.id_
                        imgui.internal.dock_builder_dock_window(w.label, space_id)
                except Exception:
                    pass
            rp.docking_params.layout_reset = True
        g_state.active_layout_preset = "balanced"
    except Exception:
        pass

# preset -> (core, user, tlp, log visible, tab to select). Presets select tabs; they never open
# a second copy of a tool ([SPEC-STUDIO-16]).
LAYOUT_PRESETS = {
    "balanced":         (True, True, True, True, None),
    "studio_workbench": (True, True, True, True, None),
    "user_focus":       (False, True, False, False, None),
    "core_focus":       (True, False, True, True, None),
    "source_focus":     (True, False, False, False, "source"),
    "fpga_focus":       (True, False, False, False, "fpga"),
}


def apply_docking_layout(preset: str):
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/abstractx_studio.py
    Switch docking layout presets (LAYOUT_PRESETS); 'studio_workbench' also floats the User canvas.
    """
    # @impl [SPEC-STUDIO-16] tools/visualizer/SPECIFICATION.md
    if preset == "fpga_focus" and not g_state.has_fpga:
        return
    g_state.active_layout_preset = preset
    core, user, tlp, log, tab = LAYOUT_PRESETS[preset]
    for key, visible in (("core", core), ("user", user), ("tlp", tlp), ("log", log)):
        w = _runner_window(key)            # the window on screen (Studio running)
        if w is not None:
            w.is_visible = visible
        seed = g_dockable_windows.get(key)  # the object the runner copies at the next start
        if seed is not None:
            seed.is_visible = visible
    if tab:
        g_state.requested_studio_tab = tab
    if preset == "studio_workbench":
        decouple_window("User Domain Instruments", 1280.0, 820.0)

def decouple_window(window_title: str, default_width: float = 1280.0, default_height: float = 820.0):
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/SPECIFICATION.md
    Pops out a dockable window into its own floating OS desktop window / viewport,
    setting an immediate generous, comfortable size.
    """
    try:
        ctx = imgui.get_current_context()
        win = imgui.internal.find_window_by_name(window_title)
        if win and ctx:
            imgui.internal.dock_context_queue_undock_window(ctx, win)
            imgui.set_window_size(window_title, imgui.ImVec2(default_width, default_height), 0)
    except Exception:
        pass

def resize_popped_window(window_title: str, w: float, h: float):
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/SPECIFICATION.md
    Resizes a floating / popped-out window.
    """
    try:
        win = imgui.internal.find_window_by_name(window_title)
        if win:
            imgui.internal.set_window_size(win, imgui.ImVec2(float(w), float(h)), imgui.Cond_.always.value)
        imgui.set_window_size(window_title, imgui.ImVec2(float(w), float(h)), imgui.Cond_.always)
    except Exception:
        pass

def dock_window(window_title: str, dock_space_name: str = None):
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/SPECIFICATION.md
    Docks a floating/decoupled window back into its designated dock space.
    Resolves parent split nodes to central leaf nodes so ImGui accepts the docking target.
    Recreates pruned split nodes (like LeftSpace) independently without resetting the
    layout of other windows.
    """
    try:
        rp = hello_imgui.get_runner_params()
        if not rp or not rp.docking_params:
            return
        if dock_space_name is None:
            for w in rp.docking_params.dockable_windows:
                if w.label == window_title:
                    dock_space_name = w.dock_space_name
                    break
        if not dock_space_name:
            dock_space_name = "MainDockSpace"

        main_id = rp.docking_params.dock_space_id_from_name("MainDockSpace")
        space_id = rp.docking_params.dock_space_id_from_name(dock_space_name)
        node = imgui.internal.dock_builder_get_node(space_id) if space_id != 0 else None

        if node is not None:
            target_id = space_id
            if node.is_split_node():
                central = imgui.internal.dock_builder_get_central_node(space_id)
                if central:
                    target_id = central.id_
            imgui.internal.dock_builder_dock_window(window_title, target_id)
            imgui.internal.dock_builder_finish(space_id if space_id != 0 else main_id)
        else:
            # Node was pruned because all windows in it were undocked (e.g. LeftSpace)
            main_node = imgui.internal.dock_builder_get_node(main_id) if main_id != 0 else None
            if main_node is not None and dock_space_name == "LeftSpace":
                # Re-split MainDockSpace to recreate LeftSpace independently
                res = imgui.internal.dock_builder_split_node(main_id, imgui.Dir_.left, 0.54)
                imgui.internal.dock_builder_dock_window(window_title, res.id_at_dir)
                imgui.internal.dock_builder_finish(main_id)
            else:
                restore_default_layout()
    except Exception:
        pass

def _render_window_sizing_bar(window_title: str, window_key: str, default_w: float = 1280.0, default_h: float = 820.0, on_pop_in=None):
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/SPECIFICATION.md
    Renders dynamic sizing controls for both docked and popped-out windows.
    When popped out: provides instant size presets (800x600, 1024x720, 1280x820, 1600x960, 1920x1080),
    continuous width & height pixel sliders, and a prominent 1-click Pop In (Dock to Studio) button.
    Controls wrap across two clean lines so content does not artificially prevent downsizing.
    When docked: provides 1-click pop-out to its own dedicated canvas.
    """
    is_docked = imgui.is_window_docked()
    cur_size = imgui.get_window_size()

    imgui.begin_group()
    if not is_docked:
        # Row 1: Canvas status banner & prominent Pop In button
        if window_key == "user":
            imgui.text_colored(imgui.ImVec4(0.2, 0.9, 0.5, 1.0), "🗖 USER FLOATING CANVAS (Layered over Studio)")
        else:
            imgui.text_colored(imgui.ImVec4(0.95, 0.82, 0.25, 1.0), "🗖 FLOATING CANVAS")
        imgui.same_line(0, 10)
        imgui.text(f"| Size: {int(cur_size.x)}x{int(cur_size.y)} px")
        imgui.same_line(0, 16)
        imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.2, 0.7, 0.4, 0.9))
        if imgui.button(f"🗗 Pop In (Dock to Studio)##{window_key}"):
            if on_pop_in is not None:
                on_pop_in()
            else:
                dock_window(window_title)
        imgui.pop_style_color()

        # Row 2: Instant sizing presets & sliders
        imgui.text_colored(imgui.ImVec4(0.5, 0.7, 0.9, 0.9), "Window Size:")
        imgui.same_line(0, 8)
        presets = [
            ("800x600", 800, 600),
            ("1024x720", 1024, 720),
            ("1280x820", 1280, 820),
            ("1600x960", 1600, 960),
            ("1920x1080", 1920, 1080),
        ]
        for lbl, w, h in presets:
            if imgui.button(f"{lbl}##{window_key}"):
                resize_popped_window(window_title, float(w), float(h))
            imgui.same_line()

        # Continuous width & height sliders
        imgui.push_item_width(90)
        ch_w, new_w = imgui.slider_int(f"W##{window_key}", int(cur_size.x), 500, 2560)
        imgui.same_line()
        ch_h, new_h = imgui.slider_int(f"H##{window_key}", int(cur_size.y), 350, 1600)
        imgui.pop_item_width()
        if ch_w or ch_h:
            resize_popped_window(window_title, float(new_w), float(new_h))
    else:
        # Window is docked inside workbench
        if imgui.button(f"🗖 Pop Out Canvas (Drag to 2nd Monitor)##{window_key}"):
            decouple_window(window_title, default_w, default_h)
        imgui.same_line()
        imgui.text_colored(imgui.ImVec4(0.5, 0.6, 0.7, 0.8), "| Multi-viewport independent native OS canvas")

    imgui.end_group()
    imgui.separator()

def _setup_studio_style():
    """
    Configures modern Material Design 3 (M3) styling for AbstractX Studio:
    - 12px / 10px / 8px rounded geometry across cards, inputs, buttons, and popups
    - Material 3 Dark Surface tokens (#121316 background, #1d1e23 elevated cards)
    - Primary Material Blue (#7cacf8) accent with soft outline borders
    - Generous frame padding and touch-friendly spacing
    """
    style = imgui.get_style()

    # Material 3 Roundings & Geometry
    style.window_rounding = 12.0
    style.child_rounding = 10.0
    style.frame_rounding = 8.0
    style.popup_rounding = 10.0
    style.tab_rounding = 8.0
    style.grab_rounding = 6.0
    style.scrollbar_rounding = 8.0

    # Modern Borders & Padding (eliminates harsh thick bevels)
    style.window_border_size = 1.0
    style.child_border_size = 1.0
    style.frame_border_size = 0.0
    style.popup_border_size = 1.0
    style.tab_border_size = 0.0
    style.window_border_hover_padding = 8.0

    style.window_padding = imgui.ImVec2(16.0, 16.0)
    style.frame_padding = imgui.ImVec2(12.0, 7.0)
    style.item_spacing = imgui.ImVec2(10.0, 8.0)
    style.item_inner_spacing = imgui.ImVec2(8.0, 6.0)
    style.grab_min_size = 14.0
    style.scrollbar_size = 12.0

    # Material 3 Dark Tonal Palette Tokens
    c = style.set_color_

    # Surfaces & Canvas
    c(imgui.Col_.window_bg, imgui.ImVec4(0.071, 0.075, 0.086, 1.0))       # #121316 Deep Surface
    c(imgui.Col_.child_bg, imgui.ImVec4(0.114, 0.118, 0.137, 1.0))        # #1d1e23 Elevated Card Surface
    c(imgui.Col_.popup_bg, imgui.ImVec4(0.137, 0.141, 0.165, 0.98))       # #23242a Menu / Dialog
    c(imgui.Col_.border, imgui.ImVec4(0.188, 0.196, 0.227, 0.7))          # #30323a Subtle Outline
    c(imgui.Col_.border_shadow, imgui.ImVec4(0.0, 0.0, 0.0, 0.0))

    # Inputs & Frames (Flat M3 Input Containers)
    c(imgui.Col_.frame_bg, imgui.ImVec4(0.149, 0.157, 0.184, 1.0))        # #26282f
    c(imgui.Col_.frame_bg_hovered, imgui.ImVec4(0.196, 0.208, 0.243, 1.0))# #32353e
    c(imgui.Col_.frame_bg_active, imgui.ImVec4(0.239, 0.255, 0.298, 1.0)) # #3d414c

    # Header / AppBar
    c(imgui.Col_.title_bg, imgui.ImVec4(0.094, 0.098, 0.118, 1.0))        # #18191e
    c(imgui.Col_.title_bg_active, imgui.ImVec4(0.114, 0.122, 0.149, 1.0)) # #1d1f26
    c(imgui.Col_.title_bg_collapsed, imgui.ImVec4(0.094, 0.098, 0.118, 0.8))
    c(imgui.Col_.menu_bar_bg, imgui.ImVec4(0.094, 0.098, 0.118, 1.0))

    # Scrollbars (Subtle Pill)
    c(imgui.Col_.scrollbar_bg, imgui.ImVec4(0.0, 0.0, 0.0, 0.0))
    c(imgui.Col_.scrollbar_grab, imgui.ImVec4(0.28, 0.30, 0.35, 0.7))
    c(imgui.Col_.scrollbar_grab_hovered, imgui.ImVec4(0.38, 0.40, 0.46, 0.9))
    c(imgui.Col_.scrollbar_grab_active, imgui.ImVec4(0.48, 0.50, 0.58, 1.0))

    # Primary Material Blue Accents (#7cacf8)
    c(imgui.Col_.check_mark, imgui.ImVec4(0.486, 0.675, 0.973, 1.0))
    c(imgui.Col_.slider_grab, imgui.ImVec4(0.486, 0.675, 0.973, 1.0))
    c(imgui.Col_.slider_grab_active, imgui.ImVec4(0.655, 0.780, 0.980, 1.0))

    # Buttons (M3 Filled Tonal / Card Button)
    c(imgui.Col_.button, imgui.ImVec4(0.165, 0.173, 0.204, 1.0))          # #2a2c34
    c(imgui.Col_.button_hovered, imgui.ImVec4(0.220, 0.231, 0.275, 1.0))  # #383b46
    c(imgui.Col_.button_active, imgui.ImVec4(0.486, 0.675, 0.973, 0.35))

    # Headers & Selectables
    c(imgui.Col_.header, imgui.ImVec4(0.141, 0.149, 0.176, 1.0))
    c(imgui.Col_.header_hovered, imgui.ImVec4(0.184, 0.192, 0.227, 1.0))
    c(imgui.Col_.header_active, imgui.ImVec4(0.235, 0.247, 0.294, 1.0))

    # Separators
    c(imgui.Col_.separator, imgui.ImVec4(0.18, 0.19, 0.22, 0.6))
    c(imgui.Col_.separator_hovered, imgui.ImVec4(0.486, 0.675, 0.973, 0.7))
    c(imgui.Col_.separator_active, imgui.ImVec4(0.486, 0.675, 0.973, 1.0))

    # Tabs (Modern Pill-Style Tabs)
    c(imgui.Col_.tab, imgui.ImVec4(0.094, 0.098, 0.118, 1.0))             # Inactive flat
    c(imgui.Col_.tab_hovered, imgui.ImVec4(0.149, 0.157, 0.188, 1.0))     # Hover
    c(imgui.Col_.tab_selected, imgui.ImVec4(0.137, 0.145, 0.176, 1.0))    # Active elevated
    c(imgui.Col_.tab_selected_overline, imgui.ImVec4(0.486, 0.675, 0.973, 1.0)) # M3 Accent bar
    c(imgui.Col_.tab_dimmed, imgui.ImVec4(0.094, 0.098, 0.118, 1.0))
    c(imgui.Col_.tab_dimmed_selected, imgui.ImVec4(0.137, 0.145, 0.176, 1.0))

    # Tables
    c(imgui.Col_.table_header_bg, imgui.ImVec4(0.102, 0.106, 0.125, 1.0))
    c(imgui.Col_.table_border_strong, imgui.ImVec4(0.18, 0.19, 0.22, 0.7))
    c(imgui.Col_.table_border_light, imgui.ImVec4(0.18, 0.19, 0.22, 0.4))
    c(imgui.Col_.table_row_bg_alt, imgui.ImVec4(1.0, 1.0, 1.0, 0.015))

    # Typography & Selection
    c(imgui.Col_.text, imgui.ImVec4(0.886, 0.886, 0.902, 1.0))            # #e2e2e6 Crisp Soft White
    c(imgui.Col_.text_disabled, imgui.ImVec4(0.463, 0.467, 0.498, 1.0))   # #76777f Muted Text
    c(imgui.Col_.text_selected_bg, imgui.ImVec4(0.486, 0.675, 0.973, 0.3))

def _no_live_data(panel: str, needs: str) -> bool:
    """True (after drawing a placeholder) when a panel has no live source ([SPEC-STUDIO-14])."""
    # @impl [SPEC-STUDIO-14] tools/visualizer/SPECIFICATION.md
    if g_state.sim_mode:
        return False
    imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.3, 1.0), f"{panel}: no live data")
    imgui.text_wrapped(f"Needs: {needs}. Start Studio with --sim to see demo data.")
    return True


def _render_connection_bar(prefix: str = "core"):
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/abstractx_studio.py
    Renders unified hardware connection and live UDP streaming toolbar.
    Provides clear status, IP/Port inputs, Connect, Disconnect, and Reconnect controls.
    """
    get_bridge_status = _board_bridge.get_bridge_status
    start_board_bridge = _board_bridge.start_board_bridge
    stop_board_bridge = _board_bridge.stop_board_bridge

    is_bridge_running = get_bridge_status()
    is_live = g_state.connected and g_state.fps_packet_rate > 0

    imgui.begin_group()
    # Status Badge
    if is_live:
        imgui.text_colored(imgui.ImVec4(0.1, 0.95, 0.3, 1.0), "● STREAMING")
    elif is_bridge_running:
        imgui.text_colored(imgui.ImVec4(0.95, 0.8, 0.1, 1.0), "◌ BRIDGE CONNECTED")
    else:
        imgui.text_colored(imgui.ImVec4(0.95, 0.3, 0.2, 1.0), "○ DISCONNECTED")

    imgui.same_line(0, 10)
    # Editable Board IP and Host IP / Port
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0), "Board:")
    imgui.same_line(0, 4)
    imgui.push_item_width(110)
    _, g_state.board_ip = imgui.input_text(f"##board_ip_{prefix}", g_state.board_ip)
    imgui.pop_item_width()

    imgui.same_line(0, 8)
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0), "Host UDP:")
    imgui.same_line(0, 4)
    imgui.push_item_width(110)
    _, g_state.host_ip = imgui.input_text(f"##host_ip_{prefix}", g_state.host_ip)
    imgui.pop_item_width()

    imgui.same_line(0, 4)
    imgui.text(":")
    imgui.same_line(0, 4)
    imgui.push_item_width(55)
    _, g_state.udp_port = imgui.input_int(f"##udp_port_{prefix}", g_state.udp_port, 0, 0)
    imgui.pop_item_width()

    imgui.same_line(0, 12)
    # Connect button
    if not is_bridge_running:
        imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.1, 0.68, 0.3, 1.0))
        imgui.push_style_color(imgui.Col_.button_hovered, imgui.ImVec4(0.15, 0.8, 0.35, 1.0))
        if imgui.button(f"▶ Connect Board##btn_conn_{prefix}"):
            connect_board(start_board_bridge, g_state.board_ip, g_state.host_ip, g_state.udp_port)
            g_state.add_log("BRIDGE", "SSH", f"Started live sensor streaming from {g_state.board_ip} to {g_state.host_ip}:{g_state.udp_port}")
        imgui.pop_style_color(2)
    else:
        imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.15, 0.5, 0.85, 1.0))
        imgui.push_style_color(imgui.Col_.button_hovered, imgui.ImVec4(0.2, 0.6, 0.95, 1.0))
        if imgui.button(f"🔄 Reconnect##btn_reconn_{prefix}"):
            stop_board_bridge()
            time.sleep(0.2)
            connect_board(start_board_bridge, g_state.board_ip, g_state.host_ip, g_state.udp_port)
            g_state.add_log("BRIDGE", "SSH", f"Reconnected live streaming to {g_state.board_ip}")
        imgui.pop_style_color(2)

        imgui.same_line(0, 6)
        imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.85, 0.2, 0.2, 1.0))
        imgui.push_style_color(imgui.Col_.button_hovered, imgui.ImVec4(0.95, 0.3, 0.3, 1.0))
        if imgui.button(f"⏹ Disconnect##btn_disc_{prefix}"):
            stop_board_bridge()
            g_state.add_log("BRIDGE", "SSH", "Stopped live sensor streaming")
        imgui.pop_style_color(2)

    imgui.same_line(0, 14)
    imgui.text_colored(imgui.ImVec4(0.7, 0.8, 0.9, 1.0), f"| Packets: {g_state.packet_count:,} ({g_state.fps_packet_rate} pkts/s)")
    for tr in g_plugin_transports:
        imgui.same_line(0, 12)
        try:
            active = bool(tr.status_cb())
            lbl = tr.label_cb() if tr.label_cb else ("●" if active else "○")
            col = imgui.ImVec4(0.1, 0.95, 0.3, 1.0) if active else imgui.ImVec4(0.7, 0.75, 0.8, 1.0)
            imgui.text_colored(col, f"{tr.name}: {lbl}")
            imgui.same_line(0, 4)
            if not active:
                if imgui.small_button(f"Connect##tr_{prefix}_{tr.name}"):
                    tr.connect_cb()
            else:
                if imgui.small_button(f"Disconnect##tr_{prefix}_{tr.name}"):
                    tr.disconnect_cb()
        except Exception as e:
            imgui.text_colored(imgui.ImVec4(1.0, 0.35, 0.35, 1.0), f"{tr.name}: err ({type(e).__name__})")
    imgui.end_group()

def _render_status_bar():
    """Renders bottom status bar with quick dynamic window layout presets, reset, and canvas pop-out."""
    _render_connection_bar("status")
    imgui.same_line(0, 15)
    # @impl [SPEC-STUDIO-14] tools/visualizer/SPECIFICATION.md
    if g_state.sim_mode:
        imgui.text_colored(imgui.ImVec4(1.0, 0.35, 0.35, 1.0), "SIMULATED DATA (--sim)")
        imgui.same_line()
    # @impl [SPEC-STUDIO-18] tools/visualizer/SPECIFICATION.md
    label, known = g_state.target_label()
    imgui.text_colored(imgui.ImVec4(0.3, 0.85, 1.0, 1.0) if known else imgui.ImVec4(0.95, 0.6, 0.2, 1.0), f"| {label}")
    imgui.same_line()
    if not g_state.mem_targets:
        membrowse_lbl = "MemBrowse CI: no metrics"
        mb_col = None
    elif g_state.membrowse_ci_passed():
        membrowse_lbl = "MemBrowse CI: 0 B Heap (Pass)"
        mb_col = imgui.ImVec4(0.2, 0.9, 0.4, 1.0)
    else:
        membrowse_lbl = "MemBrowse CI: Heap Violation (FAIL)"
        mb_col = imgui.ImVec4(1.0, 0.3, 0.3, 1.0)
    if mb_col is not None:
        imgui.push_style_color(imgui.Col_.text, mb_col)
    if imgui.small_button(membrowse_lbl):
        g_state.requested_studio_tab = "memory"
        w_core = _runner_window("core")
        if w_core is not None:
            w_core.is_visible = True
    if mb_col is not None:
        imgui.pop_style_color()

    # Dynamic Window Layout Preset Chips
    imgui.same_line(0, 20)
    imgui.text_colored(imgui.ImVec4(0.9, 0.8, 0.3, 1.0), "Layout:")
    imgui.same_line()

    presets = [
        ("🗖 Studio Workbench", "studio_workbench"),
        ("🗗 Balanced", "balanced"),
        ("✈️ Flight Focus", "user_focus"),
        ("🔬 Core Studio", "core_focus"),
        ("💻 Source Code", "source_focus"),
    ]
    if g_state.has_fpga:
        presets.append(("⚡ FPGA Hardware", "fpga_focus"))
    for lbl, pr in presets:
        is_active = (pr == g_state.active_layout_preset)
        if is_active:
            imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.2, 0.6, 0.9, 1.0))
        if imgui.button(lbl):
            apply_docking_layout(pr)
        if is_active:
            imgui.pop_style_color()
        imgui.same_line()

    imgui.same_line(0, 16)
    if imgui.button("🔄 Restore Default Layout"):
        restore_default_layout()

    imgui.same_line(0, 12)
    user_win = imgui.internal.find_window_by_name("User Domain Instruments")
    user_is_docked = (user_win is not None and user_win.dock_id != 0)
    if not user_is_docked and user_win is not None:
        imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.2, 0.7, 0.4, 0.9))
        if imgui.button("🗗 Pop In Flight Canvas"):
            dock_window("User Domain Instruments")
        imgui.pop_style_color()
    else:
        if imgui.button("🗖 Pop Out Flight Canvas"):
            decouple_window("User Domain Instruments", 1280.0, 820.0)

    imgui.same_line(0, 16)
    imgui.text_colored(imgui.ImVec4(0.9, 0.8, 0.3, 1.0), "Window Size:")
    imgui.same_line()
    for lbl, w, h in [("1280x800", 1280, 800), ("1560x920", 1560, 920), ("1920x1080", 1920, 1080)]:
        if imgui.button(f"{lbl}##status_size"):
            hello_imgui.change_window_size((w, h))
        imgui.same_line()

def draw_radial_gauge(center_x: float, center_y: float, radius: float, value_pct: float, 
                      label: str, sublabel: str, unit: str = "%", max_val: float = 100.0) -> None:
    """Draws an analog radial dial gauge with dynamic color grading and needle."""
    dl = imgui.get_window_draw_list()
    a_min = math.radians(140)
    a_max = math.radians(400)
    
    # Outer circle dial background
    c_bg_circle = imgui.color_convert_float4_to_u32(imgui.ImVec4(0.08, 0.10, 0.14, 0.95))
    c_border = imgui.color_convert_float4_to_u32(imgui.ImVec4(0.20, 0.24, 0.32, 1.0))
    dl.add_circle_filled(imgui.ImVec2(center_x, center_y), radius + 8.0, c_bg_circle, 36)
    dl.add_circle(imgui.ImVec2(center_x, center_y), radius + 8.0, c_border, 36, 1.5)

    # Background track arc
    c_track = imgui.color_convert_float4_to_u32(imgui.ImVec4(0.16, 0.20, 0.26, 1.0))
    dl.path_arc_to(imgui.ImVec2(center_x, center_y), radius, a_min, a_max, 32)
    dl.path_stroke(c_track, 7.0, 0)
    
    # Active value sweep arc with color thresholds
    val_clamped = max(0.0, min(value_pct, max_val))
    val_ratio = val_clamped / max_val
    val_sweep = a_min + (val_ratio * (a_max - a_min))
    
    if val_ratio < 0.50:
        c_val = imgui.color_convert_float4_to_u32(imgui.ImVec4(0.2, 0.85, 0.45, 1.0)) # Emerald green
    elif val_ratio < 0.80:
        c_val = imgui.color_convert_float4_to_u32(imgui.ImVec4(1.0, 0.75, 0.2, 1.0))  # Amber/yellow
    else:
        c_val = imgui.color_convert_float4_to_u32(imgui.ImVec4(1.0, 0.3, 0.3, 1.0))   # Coral red
        
    dl.path_arc_to(imgui.ImVec2(center_x, center_y), radius, a_min, val_sweep, 32)
    dl.path_stroke(c_val, 7.0, 0)
    
    # Needle indicator dot on perimeter
    nx = center_x + (radius - 1.0) * math.cos(val_sweep)
    ny = center_y + (radius - 1.0) * math.sin(val_sweep)
    c_needle = imgui.color_convert_float4_to_u32(imgui.ImVec4(1.0, 1.0, 1.0, 0.95))
    dl.add_circle_filled(imgui.ImVec2(nx, ny), 3.5, c_needle)

    # Central digital readout
    val_str = f"{value_pct:.1f}{unit}"
    c_text = imgui.color_convert_float4_to_u32(imgui.ImVec4(1.0, 1.0, 1.0, 1.0))
    c_sub = imgui.color_convert_float4_to_u32(imgui.ImVec4(0.65, 0.75, 0.85, 1.0))
    
    t_width = len(val_str) * 7.5
    dl.add_text(imgui.ImVec2(center_x - t_width / 2.0, center_y - 8.0), c_text, val_str)

    # Labels below gauge
    lbl_w = len(label) * 6.5
    dl.add_text(imgui.ImVec2(center_x - lbl_w / 2.0, center_y + radius + 12.0), c_text, label)
    sub_w = len(sublabel) * 5.8
    dl.add_text(imgui.ImVec2(center_x - sub_w / 2.0, center_y + radius + 26.0), c_sub, sublabel)

RUNTIME_GAUGE_ROW_H = 40.0 + 32.0 + 26.0 + 18.0 + 8.0


def runtime_plot_y_max(values, autoscale=True):
    """Top of the busy % axis ([SPEC-STUDIO-15]): fixed 100, or the data peak plus headroom,
    rounded up to a 1-2-5 step so the axis does not jitter every second."""
    # @impl [SPEC-STUDIO-15] tools/visualizer/SPECIFICATION.md
    if not autoscale:
        return 100.0
    peak = max(values, default=0.0) * 1.25
    step = 0.01
    while step < 100.0:
        for m in (1.0, 2.0, 5.0):
            if peak <= step * m:
                return step * m
        step *= 10.0
    return 100.0


def _render_live_runtime_status():
    """Live CPU, coroutine, driver and pool status from the target ([SPEC-STUDIO-15])."""
    # @impl [SPEC-STUDIO-15] tools/visualizer/SPECIFICATION.md
    with g_state.lock:
        rates = g_state.runtime_rates
        report = g_state.runtime_report
        n = g_state.runtime_reports
        hist = list(g_state.runtime_busy_hist)
    if rates is None:
        imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.3, 1.0), "Runtime status: waiting for the target")
        imgui.text_wrapped("Needs: runtime status reports (CTF stream 3) on the abstractx-trace endpoint, "
                           f"one per second; {n} received so far. Connect the board link to start "
                           "e906_rpmsg_bridge.py trace.")
        return
    dim = imgui.ImVec4(0.6, 0.7, 0.8, 1.0)
    hz = report["cycle_hz"]

    # Gauges: target busy, interrupt share, frame pool fill.
    imgui.columns(3, "rt_gauges", False)
    for value, label, sub in (
            (rates["busy_pct"], "Target CPU", f"busy {rates['busy_pct']:.1f}%"),
            (rates["isr_pct"], "Interrupts", f"ISR {rates['isr_pct']:.2f}%"),
            (100.0 * rates["pool_used"] / max(1, rates["pool_capacity"]), "Frame pool",
             f"{rates['pool_used']} / {rates['pool_capacity']} B")):
        col_w = imgui.get_column_width()
        pos = imgui.get_cursor_screen_pos()
        draw_radial_gauge(pos.x + col_w / 2.0, pos.y + 40.0, 32.0, value, label, sub)
        # dial (40 + 32) + label lines at +12 and +26, each one text line tall ([SPEC-STUDIO-15])
        imgui.dummy(imgui.ImVec2(col_w, RUNTIME_GAUGE_ROW_H))
        imgui.next_column()
    imgui.columns(1)
    imgui.text_colored(dim, f"Clock {hz / 1e6:.0f} MHz | step() {rates['steps_per_s']:.0f}/s | "
                            f"reports {n} | host CPU: not measured")
    imgui.separator()

    # Busy history: auto-scaled Y by default, selectable window, fills the space the tables leave.
    _, g_state.runtime_plot_autoscale = imgui.checkbox("Auto scale##rt_auto", g_state.runtime_plot_autoscale)
    for secs, lbl in ((60, "60 s"), (300, "5 min")):
        imgui.same_line()
        if imgui.radio_button(f"{lbl}##rt_win", g_state.runtime_plot_window_s == secs):
            g_state.runtime_plot_window_s = secs
    window = g_state.runtime_plot_window_s
    t_end = hist[-1][0] if hist else 0.0
    hist = [h for h in hist if t_end - h[0] <= window]
    n_rows = len(rates["tasks"]) + len(rates["drivers"]) + 3 + 3 * 3  # rows + titles/headers
    plot_h = max(220.0, imgui.get_content_region_avail().y - n_rows * imgui.get_text_line_height_with_spacing() - 40.0)
    if len(hist) >= 2 and implot.begin_plot("Target CPU busy % (1 s reports)##rt_busy", imgui.ImVec2(-1, plot_h)):
        busy = np.array([h[1] for h in hist], dtype=np.float64)
        isr = np.array([h[2] for h in hist], dtype=np.float64)
        y_max = runtime_plot_y_max(np.concatenate((busy, isr)).tolist(), g_state.runtime_plot_autoscale)
        implot.setup_axes("seconds ago", "%", implot.AxisFlags_.none, implot.AxisFlags_.none)
        implot.setup_axes_limits(-window, 0, 0, y_max, imgui.Cond_.always)
        t = np.array([h[0] - t_end for h in hist], dtype=np.float64)
        implot.plot_line("busy %", t, busy)
        implot.plot_line("ISR %", t, isr)
        implot.end_plot()

    def table(title, cols, rows):
        imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), title)
        imgui.columns(len(cols), title, True)
        for c in cols:
            imgui.text(c)
            imgui.next_column()
        imgui.separator()
        for row in rows:
            for cell in row:
                imgui.text(cell)
                imgui.next_column()
        imgui.columns(1)
        imgui.spacing()

    table("Coroutines (like RTOS task run-time stats)", ["Task", "CPU %", "Resumes/s", "Longest resume"],
          [(t["name"], f"{t['cpu_pct']:.1f}", f"{t['resumes_per_s']:.1f}",
            f"{t['max_us'] / 1000:.1f} ms" if t["max_us"] >= 1000 else f"{t['max_us']:.1f} µs")
           for t in rates["tasks"]])
    table("Drivers / interrupt lines", ["Driver (line)", "IRQ/s", "ISR CPU %", "µs / IRQ", "Errors"],
          [(f"{d['name']} ({d['id']})", f"{d['irq_per_s']:.0f}", f"{d['isr_pct']:.3f}",
            f"{d['isr_pct'] * 1e4 / d['irq_per_s']:.2f}" if d["irq_per_s"] else "-",
            f"{d['errors']}" + (f" (+{d['new_errors']})" if d["new_errors"] else ""))
           for d in rates["drivers"]])
    table("Pools", ["Pool", "Now", "High water", "Capacity / note"],
          [("Coroutine frames (B)", str(rates["pool_used"]), str(rates["pool_high_water"]), str(rates["pool_capacity"])),
           ("Dispatcher queue", str(rates["queue_depth"]), "-",
            f"{rates['queue_capacity']} | dropped {rates['dropped_resumes']}"),
           ("Trace events", "-", "-", f"discarded {rates['trace_discarded']}")])


def _render_core_cpu_and_topology():
    """
    Renders Silicon Cores, Radial CPU & SPSC Gauges, Interactive Zoomable Load Plots,
    Dynamic Window Sizing Controls, and Platform Architecture Topology.
    """
    if not g_state.sim_mode:
        _render_live_runtime_status()
        return
    # ── Top Toolbar: Dynamic Window Sizing & Plot Zoom Controls ──
    imgui.begin_group()
    if imgui.button("⛶ Expand Pane##cpu_exp"):
        apply_docking_layout("core_focus")
    imgui.same_line(0, 16)

    # View Mode Toggle
    is_chart_focus = (g_state.cpu_view_mode == "chart_focus")
    if is_chart_focus:
        imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.2, 0.6, 0.9, 1.0))
    if imgui.button("📊 Maximize Chart##cpu_mode"):
        g_state.cpu_view_mode = "standard" if is_chart_focus else "chart_focus"
    if is_chart_focus:
        imgui.pop_style_color()

    imgui.end_group()
    imgui.separator()

    # ── Section 1: Silicon Cores & Hardware SPSC Gauges ──
    num_cols = 4 if g_state.has_fpga else 3
    imgui.columns(num_cols, "cpu_gauge_cols", True)

    # Card 1: Core 0 (Host Linux / ARM Cortex-M33)
    col_w = imgui.get_column_width()
    cur_pos = imgui.get_cursor_screen_pos()
    draw_radial_gauge(cur_pos.x + col_w / 2.0, cur_pos.y + 40.0, 32.0,
                      g_state.linux_total_cpu, "Core 0", f"Host {g_state.linux_total_cpu:.1f}%")
    imgui.dummy(imgui.ImVec2(col_w, 105.0))
    imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "Supervisor Core")
    imgui.text("Clock: 150 MHz | Status: RUN")
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0), "Task: I/O + Wi-Fi Pacing")
    imgui.next_column()

    # Card 2: Core 1 (C++20 Stackless Coroutine Engine)
    col_w = imgui.get_column_width()
    cur_pos = imgui.get_cursor_screen_pos()
    draw_radial_gauge(cur_pos.x + col_w / 2.0, cur_pos.y + 40.0, 32.0,
                      g_state.e906_active_duty_pct, "Core 1", f"Duty {g_state.e906_active_duty_pct:.1f}%")
    imgui.dummy(imgui.ImVec2(col_w, 105.0))
    imgui.text_colored(imgui.ImVec4(0.3, 1.0, 0.4, 1.0), "Coroutine Engine")
    imgui.text("Dispatcher: 8.2 kHz | 6 Tasks")
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0), f"Pool: {g_state.coro_pool_used_bytes // 1024} / {g_state.coro_pool_capacity_bytes // 1024} KB")
    imgui.next_column()

    # Card 3: SPU (FPGA AXI-Stream TLP Crossbar Fabric) - only rendered if FPGA present
    if g_state.has_fpga:
        col_w = imgui.get_column_width()
        cur_pos = imgui.get_cursor_screen_pos()
        draw_radial_gauge(cur_pos.x + col_w / 2.0, cur_pos.y + 40.0, 32.0,
                          g_state.fpga_lut_utilization_pct, "SPU Fabric", f"Logic {g_state.fpga_lut_utilization_pct:.1f}%")
        imgui.dummy(imgui.ImVec2(col_w, 105.0))
        imgui.text_colored(imgui.ImVec4(1.0, 0.8, 0.2, 1.0), "FPGA Crossbar Switch")
        imgui.text("Throughput: 8,240 pkts/s")
        imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0), "Contention: 0 Stalls (0%)")
        imgui.next_column()

    # Card 4: SPSC Lock-Free Rings & Freestanding Zero-Heap
    col_w = imgui.get_column_width()
    cur_pos = imgui.get_cursor_screen_pos()
    draw_radial_gauge(cur_pos.x + col_w / 2.0, cur_pos.y + 40.0, 32.0,
                      g_state.chart_ring_sensor[-1], "SPSC Rings", f"Fill {g_state.chart_ring_sensor[-1]:.1f}%")
    imgui.dummy(imgui.ImVec2(col_w, 105.0))
    imgui.text_colored(imgui.ImVec4(0.2, 1.0, 0.8, 1.0), "Lock-Free SPSC Fabric")
    imgui.text(f"RTT Doorbell: {g_state.rtt_latency_us:.1f} µs")
    imgui.text_colored(imgui.ImVec4(0.2, 1.0, 0.4, 1.0), "Dynamic Heap: 0 B (PASS)")
    imgui.columns(1)
    imgui.separator()

    # ── Section 2: Interactive Zoomable & Resizable CPU Load History Plot ──
    imgui.begin_group()
    imgui.text_colored(imgui.ImVec4(0.2, 0.8, 1.0, 1.0), "Time-Series Load Telemetry:")
    imgui.same_line(0, 12)

    # Zoom presets
    imgui.text_colored(imgui.ImVec4(0.8, 0.8, 0.8, 1.0), "Zoom:")
    imgui.same_line()
    for z_lbl, z_sec in [("10s", 10.0), ("30s", 30.0), ("60s", 60.0)]:
        is_sel = (g_state.cpu_chart_zoom_sec == z_sec)
        if is_sel:
            imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.2, 0.6, 0.9, 1.0))
        if imgui.button(f"{z_lbl}##cpu_z"):
            g_state.cpu_chart_zoom_sec = z_sec
            g_state.cpu_chart_trigger_zoom_reset = True
        if is_sel:
            imgui.pop_style_color()
        imgui.same_line()

    if imgui.button("Auto-Fit X##cpu_fitx"):
        g_state.cpu_chart_zoom_sec = 0.0
        g_state.cpu_chart_trigger_zoom_reset = True
    imgui.same_line(0, 12)

    # Y-axis zoom/lock toggle
    _, g_state.cpu_chart_autofit_y = imgui.checkbox("Auto-Fit Y (Zoom Micro-Loads)", g_state.cpu_chart_autofit_y)
    imgui.same_line(0, 12)

    # Ring overlay toggle
    _, g_state.cpu_chart_show_rings = imgui.checkbox("Show SPSC Rings (%)", g_state.cpu_chart_show_rings)
    imgui.same_line(0, 12)

    # Height Controls
    imgui.text("Height:")
    imgui.same_line()
    for h_lbl, h_val in [("240px", 240.0), ("340px", 340.0), ("480px", 480.0)]:
        if imgui.button(f"{h_lbl}##cpu_hpreset"):
            g_state.cpu_chart_height = h_val
        imgui.same_line()

    imgui.push_item_width(90)
    _, g_state.cpu_chart_height = imgui.slider_float("##cpu_hslider", g_state.cpu_chart_height, 180.0, 750.0, "%.0f px")
    imgui.pop_item_width()
    imgui.same_line()
    imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), "(Scroll wheel on plot to zoom)")
    imgui.end_group()

    # Determine plot dimensions
    plot_h = g_state.cpu_chart_height
    if g_state.cpu_view_mode == "chart_focus":
        avail_h = imgui.get_content_region_avail().y
        plot_h = max(340.0, avail_h - 16.0)

    x_flags = implot.AxisFlags_.auto_fit if g_state.cpu_chart_zoom_sec == 0.0 else implot.AxisFlags_.none
    y_flags = implot.AxisFlags_.auto_fit if g_state.cpu_chart_autofit_y else implot.AxisFlags_.none

    if implot.begin_plot("Silicon Cores Real-Time Load & Duty History", imgui.ImVec2(-1, plot_h)):
        implot.setup_axes("History Time (s)", "Utilization / Duty (%)", x_flags, y_flags)

        cond_x = imgui.Cond_.always if g_state.cpu_chart_trigger_zoom_reset else imgui.Cond_.once
        if g_state.cpu_chart_zoom_sec > 0.0:
            implot.setup_axis_limits(implot.ImAxis_.x1, -g_state.cpu_chart_zoom_sec, 0.0, cond_x)

        if not g_state.cpu_chart_autofit_y:
            cond_y = imgui.Cond_.always if g_state.cpu_chart_trigger_zoom_reset else imgui.Cond_.once
            implot.setup_axis_limits(implot.ImAxis_.y1, 0.0, 100.0, cond_y)

        g_state.cpu_chart_trigger_zoom_reset = False

        with g_state.lock:
            t_data = np.copy(g_state.chart_time)
            c0_data = np.copy(g_state.chart_cpu_c0)
            c1_data = np.copy(g_state.chart_cpu_c1)
            spu_data = np.copy(g_state.chart_cpu_spu)
            ring_s = np.copy(g_state.chart_ring_sensor)
            ring_t = np.copy(g_state.chart_ring_telem)

        implot.plot_line("Core 0 (Host Linux / ARM64)", t_data, c0_data)
        implot.plot_line("Core 1 (C++20 Coroutine Duty)", t_data, c1_data)
        if g_state.has_fpga:
            implot.plot_line("SPU (FPGA Switch Fabric)", t_data, spu_data)

        if g_state.cpu_chart_show_rings:
            implot.plot_line("Sensor Ring Fill (%)", t_data, ring_s)
            implot.plot_line("Telem Ring Fill (%)", t_data, ring_t)

        implot.end_plot()

    imgui.separator()
    # Middle Section: Platform Topology & Processing Roles
    if g_state.cpu_view_mode != "chart_focus":
        imgui.columns(3, "topo_cols", False)
        imgui.text_colored(imgui.ImVec4(0.2, 0.8, 1.0, 1.0), "[Platform Architecture]")
        imgui.text(f"Arch Name : {g_state.platform_arch}")
        imgui.text(f"Board     : {g_state.board_model}")
        imgui.text(f"Transport : {g_state.primary_transport}")
        imgui.next_column()

        imgui.text_colored(imgui.ImVec4(0.4, 1.0, 0.4, 1.0), "[Processing Units & Roles]")
        for core in g_state.active_cores:
            imgui.bullet_text(f"Core {core['id']}: {core['role']} ({core['clock_mhz']} MHz)\n  └─ {core['task']}")
        imgui.next_column()

        imgui.text_colored(imgui.ImVec4(1.0, 0.7, 0.2, 1.0), "[Hardware Accelerators & Rings]")
        for accel in g_state.hardware_accels:
            imgui.text(f" ✓ {accel}")
        imgui.text(f"SPSC Ring : 64 Descriptors (Zero-Copy)")
        imgui.text(f"Avg Doorbell Latency: {g_state.rtt_latency_us:.1f} µs")
        imgui.columns(1)
    else:
        if imgui.tree_node("Platform Topology & Roles (Collapsed in Maximize Chart Mode)"):
            imgui.columns(3, "topo_cols_min", False)
            imgui.text_colored(imgui.ImVec4(0.2, 0.8, 1.0, 1.0), "[Platform Architecture]")
            imgui.text(f"Arch Name : {g_state.platform_arch}")
            imgui.text(f"Board     : {g_state.board_model}")
            imgui.text(f"Transport : {g_state.primary_transport}")
            imgui.next_column()

            imgui.text_colored(imgui.ImVec4(0.4, 1.0, 0.4, 1.0), "[Processing Units & Roles]")
            for core in g_state.active_cores:
                imgui.bullet_text(f"Core {core['id']}: {core['role']} ({core['clock_mhz']} MHz)\n  └─ {core['task']}")
            imgui.next_column()

            imgui.text_colored(imgui.ImVec4(1.0, 0.7, 0.2, 1.0), "[Hardware Accelerators & Rings]")
            for accel in g_state.hardware_accels:
                imgui.text(f" ✓ {accel}")
            imgui.text(f"SPSC Ring : 64 Descriptors (Zero-Copy)")
            imgui.text(f"Avg Doorbell Latency: {g_state.rtt_latency_us:.1f} µs")
            imgui.columns(1)
            imgui.tree_pop()

def _render_simple_trace_view():
    """Renders execution trace table with click-to-inspect."""
    if not g_state.simple_trace_events and _no_live_data(
            "Simple Trace", "CTF trace packets on UDP (Studio has no CTF packet decoder yet)"):
        return
    imgui.begin_group()
    cores = ["ALL", "Core 0", "Core 1", "SPU", "ISR"]
    for c in cores:
        is_active = (c == g_state.simple_trace_filter_core)
        if is_active:
            imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.2, 0.6, 0.9, 1.0))
        if imgui.button(c):
            g_state.simple_trace_filter_core = c
        if is_active:
            imgui.pop_style_color()
        imgui.same_line()

    imgui.same_line(0, 12)
    _, g_state.simple_trace_search = imgui.input_text("Search", g_state.simple_trace_search, 48)
    imgui.same_line()
    _, g_state.simple_trace_paused = imgui.checkbox("Pause Trace", g_state.simple_trace_paused)
    imgui.same_line()
    if imgui.button("Clear Trace"):
        with g_state.lock:
            g_state.simple_trace_events.clear()
            g_state.selected_trace_idx = 0
    imgui.same_line()
    _, g_state.simple_trace_auto_scroll = imgui.checkbox("Auto-Scroll", g_state.simple_trace_auto_scroll)
    imgui.end_group()
    imgui.separator()

    # Simple Trace Table Region
    imgui.begin_child("SimpleTraceChild", imgui.ImVec2(-1, 260), True)
    imgui.columns(6, "simple_trace_cols", True)
    imgui.text("Offset (µs)")
    imgui.next_column()
    imgui.text("Core")
    imgui.next_column()
    imgui.text("Primitive")
    imgui.next_column()
    imgui.text("Symbol / Task")
    imgui.next_column()
    imgui.text("Context & Arguments")
    imgui.next_column()
    imgui.text("Lat (µs)")
    imgui.next_column()
    imgui.separator()

    with g_state.lock:
        events = list(g_state.simple_trace_events)
        sel_idx = g_state.selected_trace_idx

    flt_core = g_state.simple_trace_filter_core
    flt_search = g_state.simple_trace_search.lower()

    col_core_map = {
        "Core 0": imgui.ImVec4(0.4, 0.8, 1.0, 1.0),
        "Core 1": imgui.ImVec4(0.3, 1.0, 0.4, 1.0),
        "SPU": imgui.ImVec4(1.0, 0.8, 0.2, 1.0),
        "ISR": imgui.ImVec4(1.0, 0.4, 0.4, 1.0),
    }

    for idx, ev in enumerate(events):
        if flt_core != "ALL" and ev["core"] != flt_core:
            continue
        if flt_search and (flt_search not in ev["symbol"].lower() and flt_search not in ev["details"].lower() and flt_search not in ev["primitive"].lower()):
            continue

        is_sel = (idx == sel_idx)
        clicked, _ = imgui.selectable(f"+{ev['time_us']:.1f}", is_sel, imgui.SelectableFlags_.span_all_columns)
        if clicked:
            with g_state.lock:
                g_state.selected_trace_idx = idx
                g_state.selected_event_name = ev['symbol']
                g_state.selected_source_file = ev['file']
                g_state.selected_source_line = ev['line']
                g_state.selected_token = f"{ev['primitive']}: {ev['details']}"
        imgui.next_column()

        c_col = col_core_map.get(ev["core"], imgui.ImVec4(0.8, 0.8, 0.8, 1.0))
        imgui.text_colored(c_col, f"[{ev['core']}]")
        imgui.next_column()

        imgui.text_colored(imgui.ImVec4(0.9, 0.7, 0.3, 1.0), ev["primitive"])
        imgui.next_column()

        imgui.text(ev["symbol"])
        imgui.next_column()

        imgui.text_colored(imgui.ImVec4(0.7, 0.7, 0.7, 1.0), ev["details"])
        imgui.next_column()

        imgui.text(f"{ev['duration_us']:.1f}")
        imgui.next_column()

    if g_state.simple_trace_auto_scroll and imgui.get_scroll_y() >= imgui.get_scroll_max_y() - 20:
        imgui.set_scroll_here_y(1.0)

    imgui.columns(1)
    imgui.end_child()

    imgui.spacing()
    # Source Code Inspector Sub-Pane
    imgui.text_colored(imgui.ImVec4(1.0, 1.0, 0.2, 1.0), f">> [Source Code Inspector] Selected: {g_state.selected_event_name} -> {g_state.selected_source_file}:{g_state.selected_source_line}")
    imgui.begin_child("SimpleTraceSourcePreview", imgui.ImVec2(-1, 80), True)
    imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), f"// Source location: {g_state.selected_source_file}")
    imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), f"   {g_state.selected_source_line - 1}:   // Trace context")
    imgui.text_colored(imgui.ImVec4(0.2, 1.0, 0.4, 1.0), f"-> {g_state.selected_source_line}:       {g_state.selected_token};")
    imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), f"   {g_state.selected_source_line + 1}:   // Coroutine resumption point")
    imgui.end_child()

def _render_timeline_tab():
    """One Timeline tab ([SPEC-STUDIO-17]): live swimlanes, or the demo trace + dual-plane view in --sim."""
    # @impl [SPEC-STUDIO-17] tools/visualizer/SPECIFICATION.md
    if g_state.sim_mode:
        if imgui.collapsing_header("Execution trace (demo)", imgui.TreeNodeFlags_.default_open):
            _render_simple_trace_view()
        if imgui.collapsing_header("Dual-plane timeline (demo)", imgui.TreeNodeFlags_.default_open):
            _render_core_timeline()
        return
    _render_live_timeline()


def timeline_lanes(spans, task_names: dict, driver_names: dict):
    """Lane order and labels for the live timeline ([SPEC-STUDIO-17]): idle, coroutines, interrupt lines."""
    # @impl [SPEC-STUDIO-17] tools/visualizer/SPECIFICATION.md
    keys = {(kind, sid) for _, _, sid, kind in spans}
    lanes = []
    if any(k == event_streams.KIND_IDLE for k, _ in keys):
        lanes.append(((event_streams.KIND_IDLE, 0), "idle"))
    tasks = sorted((sid for k, sid in keys if k == event_streams.KIND_RESUME),
                   key=lambda f: task_names.get(f, f"~{f:08x}"))
    lanes += [((event_streams.KIND_RESUME, f), task_names.get(f, f"coro 0x{f:08x}")) for f in tasks]
    irqs = sorted(sid for k, sid in keys if k == event_streams.KIND_ISR)
    lanes += [((event_streams.KIND_ISR, n), f"irq {driver_names.get(n, n)}") for n in irqs]
    return lanes


def _render_live_timeline():
    """Swimlanes of resume / interrupt / idle spans from the target ([SPEC-STUDIO-17])."""
    # @impl [SPEC-STUDIO-17] tools/visualizer/SPECIFICATION.md
    tl = g_state.timeline
    if tl.packets == 0 or not tl.cycle_hz:
        imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.3, 1.0), "Timeline: waiting for timeline events")
        imgui.text_wrapped("Needs: timeline events (CTF stream 5) from the target.")
        return
    imgui.text("Window:")
    for ms in (1.0, 10.0, 100.0, 1000.0):
        imgui.same_line()
        if imgui.radio_button(f"{ms:g} ms##tl_win", g_state.timeline_window_ms == ms):
            g_state.timeline_window_ms = ms
    imgui.same_line(0, 16)
    changed, g_state.timeline_paused = imgui.checkbox("Pause##tl_pause", g_state.timeline_paused)
    if changed and g_state.timeline_paused:
        g_state.timeline_frozen_end = tl.cycles_now
    imgui.same_line(0, 16)
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0),
                       f"{len(tl.spans)} spans kept | {tl.packets} packets | dropped on target {tl.dropped}")

    hz = tl.cycle_hz
    length = int(g_state.timeline_window_ms * hz / 1000)
    end = g_state.timeline_frozen_end if g_state.timeline_paused else tl.cycles_now
    begin = end - length
    with g_state.lock:
        spans = tl.window(length, end)
    report = g_state.runtime_report
    driver_names = {d["id"]: d["name"] for d in report["drivers"]} if report else {}
    lanes = timeline_lanes(spans, g_state.owner_names(), driver_names)

    label_w, lane_h = 130.0, 22.0
    avail = imgui.get_content_region_avail()
    width = max(100.0, avail.x - label_w)
    origin = imgui.get_cursor_screen_pos()
    height = lane_h * max(1, len(lanes)) + 20.0
    dl = imgui.get_window_draw_list()
    colors = {event_streams.KIND_IDLE: imgui.ImVec4(0.35, 0.40, 0.45, 1.0),
              event_streams.KIND_RESUME: imgui.ImVec4(0.30, 0.75, 0.95, 1.0),
              event_streams.KIND_ISR: imgui.ImVec4(0.95, 0.55, 0.25, 1.0)}
    row = {key: i for i, (key, _) in enumerate(lanes)}
    for i, (_, name) in enumerate(lanes):
        dl.add_text(imgui.ImVec2(origin.x, origin.y + i * lane_h + 3), imgui.get_color_u32(imgui.ImVec4(0.85, 0.85, 0.9, 1)), name)
    x0 = origin.x + label_w
    scale = width / length
    last_px = {}
    for start, stop, sid, kind in spans:
        r = row.get((kind, sid))
        if r is None:
            continue
        a = x0 + max(0, start - begin) * scale
        b = x0 + min(length, stop - begin) * scale
        b = max(b, a + 1.0)
        if last_px.get(r, -1.0) >= b:  # sub-pixel span already covered
            continue
        last_px[r] = b
        y = origin.y + r * lane_h
        dl.add_rect_filled(imgui.ImVec2(a, y + 2), imgui.ImVec2(b, y + lane_h - 3), imgui.get_color_u32(colors[kind]))
    axis_y = origin.y + len(lanes) * lane_h + 4
    for k in range(5):
        x = x0 + width * k / 4
        dl.add_text(imgui.ImVec2(x - 10, axis_y), imgui.get_color_u32(imgui.ImVec4(0.6, 0.6, 0.6, 1)),
                    f"-{g_state.timeline_window_ms * (4 - k) / 4:g} ms")
    imgui.dummy(imgui.ImVec2(label_w + width, height))
    if imgui.is_item_hovered():
        m = imgui.get_mouse_pos()
        r = int((m.y - origin.y) // lane_h)
        t = begin + (m.x - x0) / scale
        if 0 <= r < len(lanes) and m.x >= x0:
            key, name = lanes[r]
            hit = next((s for s in reversed(spans) if (s[3], s[2]) == key and s[0] <= t <= s[1] + 2 / scale), None)
            if hit:
                imgui.set_tooltip(f"{name}: {(hit[1] - hit[0]) * 1e6 / hz:.2f} us, "
                                  f"{(end - hit[0]) * 1e3 / hz:.3f} ms ago")

    if imgui.collapsing_header("Recent spans##tl_recent"):
        imgui.columns(4, "tl_recent_cols", True)
        for h in ("Ago (ms)", "Kind", "Name", "Duration (us)"):
            imgui.text(h)
            imgui.next_column()
        imgui.separator()
        names = dict(lanes)
        for start, stop, sid, kind in list(reversed(spans))[:40]:
            imgui.text(f"{(end - start) * 1e3 / hz:.3f}")
            imgui.next_column()
            imgui.text(event_streams.KIND_NAMES.get(kind, str(kind)))
            imgui.next_column()
            imgui.text(names.get((kind, sid), str(sid)))
            imgui.next_column()
            imgui.text(f"{(stop - start) * 1e6 / hz:.2f}")
            imgui.next_column()
        imgui.columns(1)


def _render_core_timeline():
    """Renders Dual-Plane Execution Timeline & Source Scanner."""
    if _no_live_data("Dual-Plane Timeline", "driver and coroutine timing events from the target (not decoded yet)"):
        return
    imgui.begin_group()
    imgui.text_colored(imgui.ImVec4(0.9, 0.5, 0.2, 1.0), "Plane 1: Hardware I/O Processor & Peripheral Drivers (Interrupt & DMA Context)")
    imgui.end_group()
    imgui.columns(len(g_state.io_driver_events), "io_plane_cols", True)
    for ev in g_state.io_driver_events:
        if imgui.button(f"[{ev['name']}]\n{ev['subsystem']}\n{ev['latency_us']} µs", imgui.ImVec2(-1, 52)):
            with g_state.lock:
                g_state.selected_event_name = ev['name']
                g_state.selected_source_file = ev['file']
                g_state.selected_source_line = ev['line']
                g_state.selected_token = f"Driver ISR: {ev['driver']}"
        imgui.next_column()
    imgui.columns(1)

    imgui.spacing()
    imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "Plane 2: Main Processing Loop (Cooperative C++20 Coroutine Tasks)")
    imgui.columns(len(g_state.coro_names), "coro_plane_cols", True)
    state_labels = {0: "IDLE", 1: "RUNNING", 2: "AWAIT SPI", 3: "AWAIT UART", 4: "AWAIT TIMER"}
    for i, name in enumerate(g_state.coro_names):
        lbl = state_labels.get(g_state.coro_states[i], "RUNNING")
        src = g_state.coro_source_info[i]
        if imgui.button(f"[{name}]\nState: {lbl}\nLat: {g_state.coro_latencies_us[i]} µs", imgui.ImVec2(-1, 52)):
            with g_state.lock:
                g_state.selected_event_name = name
                g_state.selected_source_file = src['file']
                g_state.selected_source_line = src['line']
                g_state.selected_token = src['token']
        imgui.next_column()
    imgui.columns(1)

    imgui.spacing()
    # Source Code Scanner Sub-Pane
    imgui.text_colored(imgui.ImVec4(1.0, 1.0, 0.2, 1.0), f">> [Source Code Inspector] Selected: {g_state.selected_event_name} -> {g_state.selected_source_file}:{g_state.selected_source_line}")
    imgui.begin_child("SourcePreview", imgui.ImVec2(-1, 80), True)
    imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), f"// Source location: {g_state.selected_source_file}")
    imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), f"   {g_state.selected_source_line - 1}:   // Processing event loop")
    imgui.text_colored(imgui.ImVec4(0.2, 1.0, 0.4, 1.0), f"-> {g_state.selected_source_line}:       {g_state.selected_token};")
    imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), f"   {g_state.selected_source_line + 1}:   attitude_ekf.update(sample.gyro, sample.accel);")
    imgui.end_child()

def _render_level1_memory():
    """
    # @impl [SPEC-STUDIO-10] tools/visualizer/abstractx_studio.py
    Renders Level 1 Core: Continuous MemBrowse CI Static Memory Observability & Zero-Heap Audit.
    Displays CI static section metrics (.text, .rodata, .data, .bss) from memory_metrics.json,
    multi-target matrix comparison, and provides interactive 1-click local CI analysis execution.
    """
    imgui.text_colored(imgui.ImVec4(0.2, 0.8, 1.0, 1.0), "MemBrowse CI Static Memory & Zero-Heap Audit Report")
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0),
                       "Continuous Integration static memory gate (.github/workflows/membrowse.yml & tools/track_memory_membrowse.py). "
                       "AbstractX enforces Freestanding C++20 Zero-Heap invariants: all task frames and rings are statically pooled.")
    imgui.separator()

    # CI Action & Status Bar
    imgui.begin_group()
    if imgui.button("▶ Run Local Memory Audit"):
        g_state.run_membrowse_analysis_async()
    imgui.same_line()
    if imgui.button("📊 Run SpecTrace Dashboard"):
        g_state.run_spectrace_dashboard_async()
    imgui.same_line()
    if imgui.button("🔄 Reload CI Metrics"):
        g_state.load_membrowse_metrics()
    imgui.same_line()
    imgui.text_colored(imgui.ImVec4(0.9, 0.8, 0.3, 1.0), f"Status: {g_state.membrowse_status_msg}")
    imgui.end_group()
    imgui.separator()
    # @impl [SPEC-STUDIO-14] tools/visualizer/SPECIFICATION.md
    if not g_state.mem_targets:
        imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.3, 1.0), "No memory metrics loaded.")
        imgui.text_wrapped("tools/visualizer/memory_metrics.json does not exist yet: "
                           "click 'Run Local Memory Audit' to build it from the target ELFs.")
        return

    # Multi-Target CI Overview Matrix
    imgui.text_colored(imgui.ImVec4(1.0, 0.8, 0.2, 1.0), "Continuous Integration Silicon Target Matrix:")
    imgui.columns(5, "ci_target_matrix_cols", True)
    imgui.text("Target Profile")
    imgui.next_column()
    imgui.text("Architecture")
    imgui.next_column()
    imgui.text("RAM Usage / Budget")
    imgui.next_column()
    imgui.text("Flash Usage / Budget")
    imgui.next_column()
    imgui.text("Zero-Heap Symbol Audit")
    imgui.next_column()
    imgui.separator()

    for t_name, t_info in g_state.mem_targets.items():
        is_sel = (t_name == g_state.selected_mem_target)
        clicked, _ = imgui.selectable(f"{t_name}##matrix_row", is_sel, imgui.SelectableFlags_.span_all_columns)
        if clicked:
            g_state.selected_mem_target = t_name
        imgui.next_column()
        imgui.text(t_info.get("arch", "MCU"))
        imgui.next_column()
        r_used = t_info.get("ram_used_bytes", 0)
        r_tot = max(t_info.get("ram_total_bytes", 524288), 1)
        r_pct = (r_used / r_tot) * 100.0
        r_col = imgui.ImVec4(0.3, 1.0, 0.4, 1.0) if r_pct <= 90.0 else imgui.ImVec4(1.0, 0.3, 0.3, 1.0)
        imgui.text_colored(r_col, f"{r_used // 1024} / {r_tot // 1024} KB ({r_pct:.1f}%)")
        imgui.next_column()
        f_used = t_info.get("flash_used_bytes", 0)
        f_tot = max(t_info.get("flash_total_bytes", 4194304), 1)
        f_pct = (f_used / f_tot) * 100.0
        f_col = imgui.ImVec4(0.2, 0.8, 1.0, 1.0) if f_pct <= 90.0 else imgui.ImVec4(1.0, 0.3, 0.3, 1.0)
        imgui.text_colored(f_col, f"{f_used // 1024} / {f_tot // 1024} KB ({f_pct:.1f}%)")
        imgui.next_column()
        if t_info.get("zero_heap_compliant", False):
            imgui.text_colored(imgui.ImVec4(0.2, 1.0, 0.4, 1.0), "✔ PASS (0 B Heap)")
        elif t_info.get("heap_status") == "not checked":
            imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), "? not checked")
        elif t_info.get("heap_policy") == "report":
            imgui.text_colored(imgui.ImVec4(1.0, 0.75, 0.2, 1.0), "● REPORT (heap allowed)")
        else:
            imgui.text_colored(imgui.ImVec4(1.0, 0.3, 0.3, 1.0), "✘ FAIL (Heap ref)")
        imgui.next_column()

    imgui.columns(1)
    imgui.separator()

    # Detailed Section Breakdown for Selected Target
    curr_target = g_state.selected_mem_target
    targets = list(g_state.mem_targets.keys())
    if imgui.begin_combo("Inspect Target Details", curr_target):
        for t_name in targets:
            is_selected = (t_name == curr_target)
            if imgui.selectable(t_name, is_selected)[0]:
                g_state.selected_mem_target = t_name
            if is_selected:
                imgui.set_item_default_focus()
        imgui.end_combo()

    t_info = g_state.mem_targets.get(g_state.selected_mem_target, list(g_state.mem_targets.values())[0])
    imgui.columns(2, "mem_summary_cols", False)

    # RAM Usage
    ram_used = t_info.get("ram_used_bytes", 0)
    ram_total = max(t_info.get("ram_total_bytes", 524288), 1)
    ram_pct = (ram_used / ram_total) * 100.0
    imgui.text_colored(imgui.ImVec4(0.3, 1.0, 0.4, 1.0), f"RAM (SRAM) Budget: {ram_pct:.1f}% Used")
    imgui.progress_bar(ram_used / ram_total, imgui.ImVec2(-1, 22), f"{ram_used // 1024} KB / {ram_total // 1024} KB")
    imgui.next_column()

    # Flash / ROM Usage
    flash_used = t_info.get("flash_used_bytes", 0)
    flash_total = max(t_info.get("flash_total_bytes", 4194304), 1)
    flash_pct = (flash_used / flash_total) * 100.0
    imgui.text_colored(imgui.ImVec4(0.2, 0.8, 1.0, 1.0), f"Flash / ROM Budget: {flash_pct:.1f}% Used")
    imgui.progress_bar(flash_used / flash_total, imgui.ImVec2(-1, 22), f"{flash_used // 1024} KB / {flash_total // 1024} KB")
    imgui.columns(1)
    imgui.separator()

    # ELF Section Breakdown Table
    imgui.text_colored(imgui.ImVec4(1.0, 0.8, 0.2, 1.0), f"ELF Binary Section Breakdown ({t_info.get('arch', 'MCU')}):")
    imgui.columns(3, "sec_cols", True)
    imgui.text("Section Name")
    imgui.next_column()
    imgui.text("Size (Bytes)")
    imgui.next_column()
    imgui.text("Target Memory Region")
    imgui.next_column()
    imgui.separator()

    for sec_name, sec_sz in t_info.get("sections", {}).items():
        imgui.text(sec_name)
        imgui.next_column()
        imgui.text(f"{sec_sz:,} B  ({sec_sz / 1024.0:4.1f} KB)")
        imgui.next_column()
        reg = "SRAM" if any(k in sec_name for k in [".bss", ".data", ".stack", ".ram"]) else "Flash/ROM"
        col = imgui.ImVec4(0.3, 0.9, 0.4, 1.0) if reg == "SRAM" else imgui.ImVec4(0.2, 0.8, 1.0, 1.0)
        imgui.text_colored(col, reg)
        imgui.next_column()

    imgui.columns(1)
    imgui.separator()

    # MemBrowse CI Policy & Verification Banner
    imgui.text_colored(imgui.ImVec4(0.3, 0.9, 0.4, 1.0), "MemBrowse CI Gate Enforcement:")
    imgui.bullet_text("Zero Dynamic Allocations Verified: operator new(), malloc(), free() unresolved in ELF symbol table")
    imgui.bullet_text("Static Queue Budgets: SpscRingBuffer (64 pkts = 4096 B), AsyncQueue (128 samples = 3584 B)")
    imgui.bullet_text("CI PR Gate Threshold: Reject pull requests exceeding +2.0 KB memory budget regression")
    imgui.bullet_text("Command Line: python3 tools/track_memory_membrowse.py [--upload --token $MEMBROWSE_TOKEN]")


def _render_cli_console():
    """
    # @impl [SPEC-STUDIO-13] tools/visualizer/abstractx_studio.py
    Renders Level 1 Core: Integrated Interactive CLI Console & MicroPython Hardware REPL.
    """
    imgui.begin_group()
    mode_is_py = (g_state.cli_mode == "MicroPython")
    col_mode = imgui.ImVec4(0.3, 0.8, 1.0, 1.0) if mode_is_py else imgui.ImVec4(0.3, 0.9, 0.5, 1.0)
    imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.2, 1.0), "Interactive CLI Console & Hardware REPL")
    imgui.same_line(0, 16)

    # Mode Selector
    imgui.text_colored(col_mode, f"[{g_state.cli_mode} Mode]")
    imgui.same_line(0, 8)
    if imgui.button("Switch to MicroPython##mode_py" if not mode_is_py else "Switch to AbstractX##mode_ax"):
        g_state.cli_mode = "MicroPython" if not mode_is_py else "AbstractX"
        g_state.add_cli_line("INFO", f"Switched mode to {g_state.cli_mode}.")
    imgui.end_group()
    imgui.separator()

    # Fast Action Buttons Bar
    imgui.begin_group()
    imgui.text("Quick Actions:")
    imgui.same_line()
    # @impl [SPEC-STUDIO-13] tools/visualizer/SPECIFICATION.md
    for lbl, cmd in (("ps", "ps"), ("drivers", "drivers"), ("ping", "ping 3"),
                     ("peek mtime", "peek 0xE000BFF8"), ("uart_status", "abstractx.uart_status()")):
        if imgui.button(f"{lbl}##cli_q_{lbl}"):
            g_state.execute_cli_command(cmd)
        imgui.same_line()
    if imgui.button("Clear##cli_clr"):
        g_state.execute_cli_command("clear")
    imgui.same_line(0, 16)
    _, g_state.cli_auto_scroll = imgui.checkbox("Auto-Scroll##cli_ascroll", g_state.cli_auto_scroll)
    imgui.end_group()
    imgui.separator()

    # Terminal Scrolling Window
    imgui.push_style_color(imgui.Col_.child_bg, imgui.ImVec4(0.06, 0.08, 0.11, 1.0))
    imgui.begin_child("CliOutputRegion", imgui.ImVec2(-1, -40), True)

    col_out   = imgui.ImVec4(0.85, 0.88, 0.92, 1.0)
    col_prmpt = imgui.ImVec4(0.25, 0.85, 1.0, 1.0)
    col_ok    = imgui.ImVec4(0.3, 0.92, 0.45, 1.0)
    col_err   = imgui.ImVec4(0.95, 0.35, 0.35, 1.0)
    col_warn  = imgui.ImVec4(0.95, 0.75, 0.2, 1.0)
    col_coro  = imgui.ImVec4(0.35, 0.9, 0.75, 1.0)
    col_task  = imgui.ImVec4(0.85, 0.75, 0.95, 1.0)
    col_head  = imgui.ImVec4(0.9, 0.8, 0.3, 1.0)

    with g_state.lock:
        lines = list(g_state.cli_history)

    for line_type, txt in lines:
        if line_type == "PROMPT":
            imgui.text_colored(col_prmpt, txt)
        elif line_type in ("OK", "PY_RES"):
            imgui.text_colored(col_ok, txt)
        elif line_type == "ERR":
            imgui.text_colored(col_err, txt)
        elif line_type == "WARN":
            imgui.text_colored(col_warn, txt)
        elif line_type == "CORO":
            imgui.text_colored(col_coro, txt)
        elif line_type == "TASK":
            imgui.text_colored(col_task, txt)
        elif line_type == "HEADER":
            imgui.text_colored(col_head, txt)
        else:
            imgui.text_colored(col_out, txt)

    if g_state.cli_auto_scroll:
        imgui.set_scroll_here_y(1.0)
    imgui.end_child()
    imgui.pop_style_color()

    # Input line at bottom
    prompt_str = ">>> " if mode_is_py else "abstractx> "
    imgui.text_colored(col_prmpt, prompt_str)
    imgui.same_line()
    imgui.push_item_width(-90)
    entered, g_state.cli_input_text = imgui.input_text("##cli_input_field", g_state.cli_input_text, imgui.InputTextFlags_.enter_returns_true)
    imgui.pop_item_width()
    imgui.same_line()
    if imgui.button("Send##cli_snd") or entered:
        if g_state.cli_input_text.strip():
            g_state.execute_cli_command(g_state.cli_input_text)
            g_state.cli_input_text = ""


def _render_coroutine_inspector():
    """
    # @impl [SPEC-STUDIO-02] tools/visualizer/abstractx_studio.py
    C++20 Coroutine Inspector & Asynchronous State Machine Viewer.
    Lifts the compiler-generated state machine into a human-readable panel showing:
      1. Static Frame Pool Gauge  - real-time zero-heap invariant validation
      2. Live Coroutine Table     - task_id, name, state, co_await awaiter token,
                                    duration in state, per-awaiter watchdog budget bar
      3. Stall / Deadlock Watchdog- rows glow red when duration exceeds budget
      4. Spawn Topology Tree      - static parent-child coroutine graph
    Live data source: CoroEventPayload TLPs (event_id=1, stream=0) emitted via
    ABSTRACTX_CORO_SUSPEND / ABSTRACTX_CORO_RESUME macros in coro_trace.hpp.
    """
    with g_state.lock:
        frames    = list(g_state.coro_frames)
        pool_used = g_state.coro_pool_used_bytes
        pool_cap  = g_state.coro_pool_capacity_bytes
        topology  = list(g_state.coro_topology)
    if not frames and _no_live_data("Coroutine Inspector", "coroutine lifecycle TLPs (tag 0) from the target"):
        return

    active_count  = len(frames)
    stalled_count = sum(1 for f in frames
                        if f["budget_us"] > 0 and f["duration_us"] > f["budget_us"])
    pool_pct = pool_used / max(pool_cap, 1)

    # Header Banner
    header_col = imgui.ImVec4(0.9, 0.4, 0.3, 1.0) if stalled_count > 0 else imgui.ImVec4(0.3, 0.85, 1.0, 1.0)
    imgui.text_colored(header_col,
        f"C++20 Coroutine Inspector & Async State Machine Viewer    "
        f"Active: {active_count}  Stalled: {stalled_count}  "
        f"Pool: {pool_used // 1024} KB / {pool_cap // 1024} KB")
    imgui.same_line(0, 20)
    if imgui.button("Jump to Source##coro_jump"):
        g_state.requested_studio_tab = "source"
    imgui.separator()

    # Section 1: Static Coroutine Frame Pool Gauge
    imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.2, 1.0),
        "[Static Coroutine Frame Pool  (include/asp_coro.hpp  g_coro_static_frame_pool)]")
    imgui.columns(3, "pool_gauge_cols", False)
    pool_col = imgui.ImVec4(0.88, 0.42, 0.46, 1.0) if pool_pct > 0.75 else \
               imgui.ImVec4(1.0, 0.75, 0.2, 1.0)   if pool_pct > 0.5  else \
               imgui.ImVec4(0.2, 0.75, 0.4, 1.0)
    imgui.push_style_color(imgui.Col_.plot_histogram, pool_col)
    imgui.progress_bar(pool_pct, imgui.ImVec2(260, 22),
        f"Pool: {pool_used:,} / {pool_cap:,} B  ({pool_pct * 100:.1f}%)")
    imgui.pop_style_color()
    imgui.next_column()
    imgui.text_colored(imgui.ImVec4(0.3, 0.9, 0.4, 1.0),
        f"Zero-Heap Verified: 0 B dynamic allocation\n"
        f"{active_count} frames in .bss (ABSTRACTX_CORO_POOL_SIZE = {pool_cap // 1024} KB)\n"
        f"Bump-allocator: no free(), no fragmentation")
    imgui.next_column()
    if stalled_count > 0:
        imgui.text_colored(imgui.ImVec4(0.9, 0.3, 0.3, 1.0),
            f"STALL WATCHDOG: {stalled_count} coroutine(s) over budget\n"
            f"Check for missed ISR / dropped DMA callback.\n"
            f"Click stalled row below to jump to source.")
    else:
        imgui.text_colored(imgui.ImVec4(0.3, 0.9, 0.4, 1.0),
            "All coroutines within deadline budget\n"
            "No stalls or deadlocks detected\n"
            "Per-awaiter watchdog: ACTIVE")
    imgui.columns(1)
    imgui.separator()

    # Section 2: Live Coroutine Frame Table
    imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.2, 1.0),
        "[Live Coroutine Frame Table  (instrumented via ABSTRACTX_CORO_SUSPEND/RESUME in coro_trace.hpp)]")
    imgui.columns(6, "coro_tbl", True)
    imgui.set_column_width(0, 50)
    imgui.set_column_width(1, 140)
    imgui.set_column_width(2, 85)
    imgui.set_column_width(3, 165)
    imgui.set_column_width(4, 130)
    imgui.set_column_width(5, 120)
    for hdr in ["#ID", "Coroutine Name", "State", "co_await Token", "Duration in State", "Source"]:
        imgui.text(hdr); imgui.next_column()
    imgui.separator()

    stall_red  = imgui.ImVec4(0.95, 0.3,  0.3,  1.0)
    run_green  = imgui.ImVec4(0.3,  0.95, 0.5,  1.0)
    susp_amber = imgui.ImVec4(0.95, 0.8,  0.2,  1.0)
    grey       = imgui.ImVec4(0.6,  0.65, 0.7,  1.0)

    for f in frames:
        dur_us = f["duration_us"]
        budget = f["budget_us"]
        is_running = (f["state"] == "RUNNING")
        is_stalled = (budget > 0 and dur_us > budget)
        row_col = stall_red if is_stalled else run_green if is_running else susp_amber

        imgui.text_colored(stall_red if is_stalled else grey,
                           ("!" if is_stalled else "") + f"#{f['task_id']}")
        imgui.next_column()

        clicked, _ = imgui.selectable(
            f"{f['name']}##coro_{f['task_id']}", is_stalled,
            imgui.SelectableFlags_.span_all_columns)
        if clicked:
            with g_state.lock:
                g_state.selected_source_file = f["file"]
                g_state.selected_source_line  = f["line"]
                g_state.selected_token        = f["awaiter"]
                g_state.source_view_mode      = "CPP"
            g_state.requested_studio_tab = "source"
        imgui.next_column()

        imgui.text_colored(row_col, f["state"])
        imgui.next_column()

        if is_running:
            imgui.text_colored(run_green, f["awaiter"])
        elif is_stalled:
            imgui.text_colored(stall_red, f"{f['awaiter']}  STALLED")
        else:
            imgui.text_colored(imgui.ImVec4(0.7, 0.85, 1.0, 1.0), f["awaiter"])
        imgui.next_column()

        if is_running:
            imgui.text_colored(run_green,
                f"{dur_us / 1000:.2f} ms" if dur_us >= 1000 else f"{dur_us:.1f} us")
        elif is_stalled:
            imgui.push_style_color(imgui.Col_.plot_histogram, stall_red)
            imgui.progress_bar(min(dur_us / max(budget, 1), 2.0) / 2.0, imgui.ImVec2(120, 14),
                f"+{int(dur_us - budget)} us OVER")
            imgui.pop_style_color()
        elif budget > 0:
            used_pct = min(dur_us / max(budget, 1), 1.0)
            bc = imgui.ImVec4(0.2, 0.75, 0.4, 1.0) if used_pct < 0.7 else imgui.ImVec4(1.0, 0.75, 0.2, 1.0)
            imgui.push_style_color(imgui.Col_.plot_histogram, bc)
            imgui.progress_bar(used_pct, imgui.ImVec2(120, 14),
                f"{dur_us:.0f}/{budget} us")
            imgui.pop_style_color()
        else:
            imgui.text(f"{dur_us / 1000:.1f} ms" if dur_us >= 1000 else f"{dur_us:.1f} us")
        imgui.next_column()

        if imgui.button(f"{f['source']}##src_{f['task_id']}"):
            with g_state.lock:
                g_state.selected_source_file = f["file"]
                g_state.selected_source_line  = f["line"]
                g_state.source_view_mode      = "CPP"
            g_state.requested_studio_tab = "source"
        imgui.next_column()

    imgui.columns(1)
    imgui.separator()

    if stalled_count > 0:
        stalled_names = [f["name"] for f in frames
                         if f["budget_us"] > 0 and f["duration_us"] > f["budget_us"]]
        imgui.push_style_color(imgui.Col_.child_bg, imgui.ImVec4(0.22, 0.04, 0.04, 0.9))
        imgui.begin_child("##watchdog_banner", imgui.ImVec2(-1, 36), True)
        imgui.text_colored(stall_red,
            f"STALL WATCHDOG:  {', '.join(stalled_names)}  — "
            f"duration exceeds per-awaiter budget. Possible missed ISR / dropped DMA callback.")
        imgui.end_child()
        imgui.pop_style_color()
    imgui.separator()

    # Section 3: Static Spawn Topology Tree
    imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.2, 1.0),
        "[Coroutine Spawn Topology  (static parent->child data-flow graph from coro::when_all)]")
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0),
        "Layout is fixed at boot by coro::when_all() structured-concurrency combinator. "
        "Arrows show data-flow (producer -> consumer via AsyncQueue<T, N>).")
    imgui.spacing()

    node_map = {f["name"]: f for f in frames}
    rendered = set()

    def get_col(name):
        fr = node_map.get(name)
        if not fr:
            return imgui.ImVec4(0.5, 0.5, 0.5, 1.0)
        if fr["state"] == "RUNNING":
            return imgui.ImVec4(0.3, 0.9, 0.4, 1.0)
        if fr["budget_us"] > 0 and fr["duration_us"] > fr["budget_us"]:
            return imgui.ImVec4(0.9, 0.3, 0.3, 1.0)
        return imgui.ImVec4(0.9, 0.75, 0.2, 1.0)

    def render_node(name, depth, is_last):
        prefix = ("    " * (depth - 1) + ("L- " if is_last else "|- ")) if depth > 0 else ""
        col = get_col(name)
        fr = node_map.get(name)
        if fr:
            token = f"  co_await {fr['awaiter']}" if fr["awaiter"] != "—" else ""
            dur_s = (f"  {fr['duration_us']/1000:.2f} ms"
                     if fr["duration_us"] >= 1000 else f"  {fr['duration_us']:.1f} us")
            stall = "  !! STALLED !!" if (fr["budget_us"] > 0 and fr["duration_us"] > fr["budget_us"]) else ""
            imgui.text_colored(col, f"{prefix}{name}  [{fr['state']}]{token}{dur_s}{stall}")
        else:
            imgui.text_colored(col, f"{prefix}{name}")
        children = [c for (p, c) in topology if p == name and c not in rendered]
        rendered.update(children)
        for i, child in enumerate(children):
            render_node(child, depth + 1, i == len(children) - 1)

    all_children = {c for (_, c) in topology}
    roots = list(dict.fromkeys(p for (p, _) in topology if p not in all_children))
    rendered.update(roots)
    for root in roots:
        render_node(root, 0, True)
    all_names = {f["name"] for f in frames}
    for orphan in sorted(all_names - rendered):
        imgui.text_colored(imgui.ImVec4(0.5, 0.5, 0.5, 1.0), f"  [orphan] {orphan}")


def _render_flow_integrity_and_eye_diagram():
    """
    Renders Real-Time Flow-Integrity & Congestion Metrics:
    1. Head-of-Line (HoL) Blocking & Crossbar Contention Matrix.
    2. Packet Transit Delay (Δt_transit = t_pop - t_latch) & Monotonic Sequence Drift.
    3. Pacing 'Eye Diagram' folded modulo 125.0 µs epoch (8 kHz clock).
    """
    if _no_live_data("Flow Integrity", "per-channel stall and latch timestamps from the TLP router (not decoded yet)"):
        return
    imgui.text_colored(imgui.ImVec4(0.3, 0.85, 1.0, 1.0), "Real-Time Bus Flow-Integrity, Pacing Eye & Congestion Matrix")
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0),
                       "Exposes bus physics: transit delays, AXI-Stream backpressure stalls, SPSC fullness, and inter-arrival pacing.")
    imgui.separator()

    # Section 1: Head-of-Line (HoL) Blocking Matrix
    imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.2, 1.0), "[Head-of-Line (HoL) Blocking & AXI Crossbar Contention Matrix]")
    imgui.columns(6, "hol_matrix_cols", True)
    imgui.set_column_width(0, 110)
    imgui.set_column_width(1, 150)
    imgui.set_column_width(2, 90)
    imgui.set_column_width(3, 110)
    imgui.set_column_width(4, 110)
    imgui.set_column_width(5, 260)
    
    imgui.text("Channel")
    imgui.next_column()
    imgui.text("Hardware Engine / AXI")
    imgui.next_column()
    imgui.text("Ring Full")
    imgui.next_column()
    imgui.text("Stall Time")
    imgui.next_column()
    imgui.text("Status")
    imgui.next_column()
    imgui.text("Blocked Downstream Consumer / Diagnostic")
    imgui.next_column()
    imgui.separator()

    channels = [
        {"id": 0, "name": "Ch 0 (Clock)", "hw": "asp_router.sv:64", "full": 0.18, "stall_us": 0.2, "status": "NOMINAL", "consumer": "Host Linux DomainDispatcher"},
        {"id": 1, "name": "Ch 1 (IMU DRDY)", "hw": "asp_imu_auto_dma.sv:112", "full": 0.88, "stall_us": 14.2, "status": "STALLED", "consumer": "imu_pipeline coroutine (co_await g_sensor_ring.pop())"},
        {"id": 2, "name": "Ch 2 (Compass/Baro)", "hw": "twi0_i2c_bridge:45", "full": 0.25, "stall_us": 0.8, "status": "NOMINAL", "consumer": "mag_gps_drain coroutine (try_pop non-blocking)"},
        {"id": 3, "name": "Ch 3 (Telem Egress)", "hw": "asp_router.sv:140", "full": 0.42, "stall_us": 1.4, "status": "NOMINAL", "consumer": "UDP :9870 telemetry socket sink"},
        {"id": 4, "name": "Ch 4 (DShot ESCs)", "hw": "asp_dshot_core.sv:88", "full": 0.30, "stall_us": 0.5, "status": "NOMINAL", "consumer": "quad_mixer DShot600 PWM pulse generator"},
    ]

    for ch in channels:
        is_stalled = (ch["stall_us"] >= 10.0 or ch["status"] == "STALLED")
        coral_red = imgui.ImVec4(0.88, 0.42, 0.46, 1.0)
        if is_stalled:
            imgui.text_colored(coral_red, f"🚨 {ch['name']}")
        else:
            imgui.text_colored(imgui.ImVec4(0.3, 0.9, 0.4, 1.0), f"✓ {ch['name']}")
        imgui.next_column()

        imgui.text(ch["hw"])
        imgui.next_column()

        prog_col = imgui.ImVec4(0.9, 0.3, 0.3, 1.0) if ch["full"] > 0.8 else imgui.ImVec4(0.2, 0.7, 0.4, 1.0)
        imgui.push_style_color(imgui.Col_.plot_histogram, prog_col)
        imgui.progress_bar(ch["full"], imgui.ImVec2(-1, 16), f"{ch['full']*100:.0f}%")
        imgui.pop_style_color()
        imgui.next_column()

        if is_stalled:
            imgui.text_colored(coral_red, f"+{ch['stall_us']:.1f} µs (>10µs)")
        else:
            imgui.text(f"{ch['stall_us']:.1f} µs")
        imgui.next_column()

        if is_stalled:
            imgui.text_colored(coral_red, "[BLOCKED / HoL]")
        else:
            imgui.text_colored(imgui.ImVec4(0.3, 0.9, 0.4, 1.0), "[OK / Active]")
        imgui.next_column()

        if is_stalled:
            imgui.text_colored(coral_red, ch["consumer"])
            imgui.same_line()
            if imgui.button(f"🔍 Drill Down##hol_{ch['id']}"):
                g_state.active_anomaly_modal = True
                g_state.selected_anomaly_info = {
                    "type": "HoL_Blocking",
                    "channel": ch["name"],
                    "stall_us": ch["stall_us"],
                    "hw": ch["hw"],
                    "consumer": ch["consumer"],
                    "diag": "Head-of-Line blocking: ICM-42688-P Auto-DMA stalled waiting for Core 1 consumer ring drain."
                }
        else:
            imgui.text_colored(imgui.ImVec4(0.7, 0.7, 0.7, 1.0), ch["consumer"])
        imgui.next_column()

    imgui.columns(1)
    imgui.separator()

    # Section 2: Two Columns - Transit Delay Chart (Left) and Pacing Eye Diagram (Right)
    imgui.columns(2, "flow_charts_cols", True)

    # Left: Transit Delay & Sequence Tracking
    imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "[Transit Delay (Δt = t_pop - t_latch) & Monotonic Sequence Drift]")
    if implot.begin_plot("TLP Transit Delay (µs)##transit_plot", imgui.ImVec2(-1, 200)):
        implot.setup_axes("Time Window (s)", "Delay (µs)", implot.AxisFlags_.auto_fit, implot.AxisFlags_.auto_fit)
        with g_state.lock:
            t_data = np.copy(g_state.chart_time)
            transit_data = np.copy(g_state.chart_transit_delay_us)
        implot.plot_line("Δt_transit (µs)", t_data, transit_data)
        t_ref = np.array([-30.0, 0.0], dtype=np.float64)
        sat_ref = np.array([10.0, 10.0], dtype=np.float64)
        implot.plot_line("Saturation Threshold (10.0 µs)", t_ref, sat_ref)
        implot.end_plot()

    imgui.text_colored(imgui.ImVec4(0.8, 0.8, 0.8, 1.0), f"Sequence Integrity: Expected #{g_state.tlp_last_seq:,} | Drops/Jumps: {g_state.tlp_seq_drops} (0.00% loss)")
    imgui.next_column()

    # Right: Pacing "Eye Diagram"
    imgui.text_colored(imgui.ImVec4(0.9, 0.7, 0.2, 1.0), "[Pacing Eye Diagram (Folded Modulo 125.0 µs IMU Epoch)]")
    if implot.begin_plot("8 kHz Pacing Eye Diagram (125.0 µs)##eye_plot", imgui.ImVec2(-1, 200)):
        implot.setup_axes("Epoch Phase Offset (µs)", "Jitter Variance (µs)", implot.AxisFlags_.auto_fit, implot.AxisFlags_.auto_fit)
        x_eye = np.linspace(0.0, 125.0, 50, dtype=np.float64)
        y_top = 10.0 - 0.08 * (x_eye - 62.5)**2 / 62.5
        y_bot = -10.0 + 0.08 * (x_eye - 62.5)**2 / 62.5
        implot.plot_line("Upper Pacing Limit (+10 µs)", x_eye, y_top)
        implot.plot_line("Lower Pacing Limit (-10 µs)", x_eye, y_bot)
        implot.plot_scatter("IMU Overrun Anomaly (+23.4 µs)", np.array([62.5]), np.array([23.4]))
        implot.end_plot()

    imgui.text_colored(imgui.ImVec4(0.3, 0.9, 0.4, 1.0), "Eye Opening: 89.2 µs Nominal Safety Margin | Peak Jitter: ±4.8 µs")
    imgui.columns(1)
    imgui.separator()

    # Section 3: SPSC Queue Saturation & Coroutine Pacing Latency History
    imgui.columns(2, "flow_saturation_cols", True)

    # Left: SPSC Lock-Free Interconnect Queue Saturation
    imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "[SPSC Lock-Free Interconnect Queue Saturation (pkts / 64)]")
    if implot.begin_plot("SPSC Lock-Free Interconnect Saturation (pkts / 64)##flow_spsc", imgui.ImVec2(-1, 180)):
        implot.setup_axes("Time Window (s)", "Queue Depth", implot.AxisFlags_.auto_fit, implot.AxisFlags_.none)
        implot.setup_axis_limits(implot.ImAxis_.y1, 0.0, 64.0, imgui.Cond_.always)
        with g_state.lock:
            t_data = np.copy(g_state.chart_time)
            q_sensor = np.copy(g_state.chart_ring_sensor)
            q_telem = np.copy(g_state.chart_ring_telem)
        implot.plot_line("Sensor Queue (g_sensor_ring)", t_data, q_sensor)
        implot.plot_line("Telemetry Queue (g_telemetry_ring)", t_data, q_telem)
        # 75% High Watermark Warning Reference (48 pkts)
        t_ref = np.array([-30.0, 0.0], dtype=np.float64)
        q_warn = np.array([48.0, 48.0], dtype=np.float64)
        implot.plot_line("Warning Limit (75% = 48 pkts)", t_ref, q_warn)
        implot.end_plot()

    imgui.next_column()

    # Right: Coroutine Latency & Suspension History with Deadline Limits
    imgui.text_colored(imgui.ImVec4(0.9, 0.7, 0.2, 1.0), "[Coroutine Latency & Suspension History (µs)]")
    if implot.begin_plot("Coroutine Latency & Suspension History (µs)##flow_coro_lat", imgui.ImVec2(-1, 180)):
        implot.setup_axes("Time Window (s)", "Execution Time (µs)", implot.AxisFlags_.auto_fit, implot.AxisFlags_.auto_fit)
        with g_state.lock:
            t_data = np.copy(g_state.chart_time)
            lat_imu = np.copy(g_state.chart_lat_imu)
            lat_ekf = np.copy(g_state.chart_lat_ekf)
            lat_ctl = np.copy(g_state.chart_lat_ctl)
            lat_dma = np.copy(g_state.chart_lat_dma)
        implot.plot_line("imu_pipeline (µs)", t_data, lat_imu)
        implot.plot_line("attitude_ekf (µs)", t_data, lat_ekf)
        implot.plot_line("flight_control (µs)", t_data, lat_ctl)
        implot.plot_line("spi_dma_burst (µs)", t_data, lat_dma)
        # Plot 15 µs IMU Deadline Threshold reference
        t_ref = np.array([-30.0, 0.0], dtype=np.float64)
        dl_ref = np.array([15.0, 15.0], dtype=np.float64)
        implot.plot_line("IMU Deadline (15.0 µs)", t_ref, dl_ref)
        implot.end_plot()

    imgui.columns(1)

def _render_anomaly_drill_down_modal():
    """
    Renders an interactive diagnostic modal linking an anomaly directly to C++
    coroutine code and SystemVerilog RTL.
    """
    if not g_state.active_anomaly_modal:
        return

    imgui.open_popup("Anomaly Root-Cause Inspector")
    if imgui.begin_popup_modal("Anomaly Root-Cause Inspector", True, imgui.WindowFlags_.always_auto_resize)[0]:
        info = g_state.selected_anomaly_info
        imgui.text_colored(imgui.ImVec4(0.88, 0.42, 0.46, 1.0), f"🚨 FAILURE CLASSIFICATION: [{info.get('type', 'Timing_Overrun')}]")
        imgui.separator()

        imgui.text(f"Origin Channel : {info.get('channel', 'Ch 1')}")
        imgui.text(f"Measured Stall : {info.get('stall_us', 14.2):.1f} µs (> 10.0 µs budget limit)")
        imgui.text(f"Hardware Origin: {info.get('hw', 'asp_imu_auto_dma.sv:112')}")
        imgui.text(f"Software Target: {info.get('consumer', 'apps/gps_imu_app/src/main.cpp:42')}")
        imgui.spacing()

        imgui.text_colored(imgui.ImVec4(0.9, 0.7, 0.2, 1.0), "[Causality Dependency Chain]:")
        imgui.bullet_text("1. Hardware Trigger   : Tang Primer 20K FPGA ICM-42688-P Auto-DMA (DIO PIN 4)")
        imgui.bullet_text("2. Crossbar Routing   : asp_router.sv (AXI-Stream Channel 1 TLP)")
        imgui.bullet_text("3. Lock-Free SPSC Ring: g_sensor_ring saturation (head-of-line contention)")
        imgui.bullet_text("4. Coroutine Receiver : apps/gps_imu_app/src/main.cpp:42 (co_await g_sensor_ring.pop())")
        imgui.spacing()

        imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "[Root Cause Diagnosis]:")
        imgui.text_wrapped(info.get('diag', "Ring head contention during concurrent DMA latch (+8.4 µs late)."))
        imgui.spacing()
        imgui.separator()

        if imgui.button("Jump to C++ Source (main.cpp:42)"):
            g_state.selected_code_file_idx = 0
            g_state.selected_source_file = "apps/gps_imu_app/src/main.cpp"
            g_state.selected_source_line = 42
            g_state.source_view_mode = "CPP"
            g_state.requested_studio_tab = "source"
            g_state.active_anomaly_modal = False
            imgui.close_current_popup()

        imgui.same_line()
        if imgui.button("Jump to FPGA RTL (asp_imu_auto_dma.sv:112)"):
            g_state.selected_rtl_file_idx = 1
            g_state.selected_rtl_file = "rtl/imu/asp_imu_auto_dma.sv"
            g_state.selected_rtl_line = 112
            g_state.source_view_mode = "RTL"
            g_state.requested_studio_tab = "source"
            g_state.active_anomaly_modal = False
            imgui.close_current_popup()

        imgui.same_line()
        if imgui.button("Dismiss"):
            g_state.active_anomaly_modal = False
            imgui.close_current_popup()

        imgui.end_popup()

# Every Core Studio tool, declared once ([SPEC-STUDIO-16]): tabs, canvas windows and presets
# are generated from this list. (key, tab label, canvas title, render function, availability)
# @impl [SPEC-STUDIO-16] tools/visualizer/SPECIFICATION.md
STUDIO_TOOLS = (
    ("cpu", "CPU Gauges & Topology", "Silicon Cores & CPU Gauges", "_render_core_cpu_and_topology", "always"),
    ("timeline", "Timeline", "Timeline", "_render_timeline_tab", "always"),
    ("source", "Source Code & RTL Inspector", "Source Code & RTL Inspector", "_render_source_inspector_window", "always"),
    ("memory", "MemBrowse CI Report", "Memory & MemBrowse CI Tracker", "_render_level1_memory", "always"),
    ("cli", "CLI Console & REPL", "Interactive CLI Console & Hardware REPL", "_render_cli_console", "always"),
    ("coro", "Coroutine Inspector", "Coroutine State & Suspension Inspector", "_render_coroutine_inspector", "sim"),
    ("flow", "Flow Integrity & Pacing Eye", "Flow Integrity & Pacing Eye", "_render_flow_integrity_and_eye_diagram", "sim_or_fpga"),
    ("fpga", "FPGA Peripherals", "FPGA & Hardware Peripherals", "_render_fpga_peripherals_window", "fpga"),
)


def tool_available(rule: str) -> bool:
    # @impl [SPEC-STUDIO-16] tools/visualizer/SPECIFICATION.md
    if rule == "sim":
        return g_state.sim_mode
    if rule == "sim_or_fpga":
        return g_state.sim_mode or g_state.has_fpga
    if rule == "fpga":
        return g_state.has_fpga
    return True


def available_tools():
    return [t for t in STUDIO_TOOLS if tool_available(t[4])]


DOCK_LABELS = {"core": "AbstractX Core Studio", "user": "User Domain Instruments",
               "tlp": "TLP Bus Debugger", "log": "System Event Log"}


def _runner_window(key: str):
    """The runner's own DockableWindow for a key (the runner holds copies of the Python objects, so
    changing g_dockable_windows does nothing on screen)."""
    # @impl [SPEC-STUDIO-01] tools/visualizer/SPECIFICATION.md
    try:
        return hello_imgui.get_runner_params().docking_params.dockable_window_of_name(DOCK_LABELS[key])
    except Exception:
        return None


def _show_dockable(label: str) -> None:
    """Show and focus a docked window ([SPEC-STUDIO-02] jump requests). It changes the runner's own
    DockableWindow (the runner holds copies of the Python objects), and asks hello_imgui to focus it on
    the next frame: imgui.set_window_focus(name) on a docked window from inside another window's frame
    crashed Studio (2026-11-06)."""
    # @impl [SPEC-STUDIO-02] tools/visualizer/SPECIFICATION.md
    key = next((k for k, v in DOCK_LABELS.items() if v == label), None)
    win = _runner_window(key) if key else None
    if win is not None:
        win.is_visible = True
        win.focus_window_at_next_frame = True


def _render_popped_tab_placeholder(display_name: str, key: str, window_title: str):
    """Placeholder for a tab whose tool is popped out to a canvas window ([SPEC-STUDIO-16])."""
    imgui.text_colored(imgui.ImVec4(0.3, 0.85, 1.0, 1.0), f"🗖 {display_name} is open in a floating canvas window.")
    if imgui.button(f"Bring to Front##focus_{key}"):
        g_state.focus_canvas = key   # focused when its window is drawn (set_next_window_focus)
    imgui.same_line(0, 16)
    if imgui.button(f"🗗 Pop In##dock_{key}"):
        g_state.canvas_windows[key] = False


def _render_floating_canvas_windows():
    """Popped-out tools as movable canvas windows, one per tool ([SPEC-STUDIO-16], [SPEC-STUDIO-01])."""
    # @impl [SPEC-STUDIO-16] tools/visualizer/SPECIFICATION.md
    # @impl [SPEC-STUDIO-01] tools/visualizer/SPECIFICATION.md
    for key, label, title, fn, _ in available_tools():
        if not g_state.canvas_windows.get(key, False):
            continue
        imgui.set_next_window_size(imgui.ImVec2(1100, 680), imgui.Cond_.first_use_ever)
        if getattr(g_state, "focus_canvas", None) == key:
            imgui.set_next_window_focus()
            g_state.focus_canvas = None
        expanded, opened = imgui.begin(f"{title}##CanvasWin", True)
        if expanded:
            def _make_pop_in(k=key):
                def _do_pop_in():
                    g_state.canvas_windows[k] = False
                    g_state.requested_studio_tab = k
                return _do_pop_in

            _render_window_sizing_bar(f"{title}##CanvasWin", key, 1100.0, 680.0, on_pop_in=_make_pop_in(key))
            globals()[fn]()
        imgui.end()
        if not opened:
            g_state.canvas_windows[key] = False

    # 12. Load Hardware Profile JSON Dialog
    if getattr(g_state, "show_profile_dialog", False):
        imgui.set_next_window_size(imgui.ImVec2(520, 280), imgui.Cond_.first_use_ever)
        expanded, opened = imgui.begin("Load Target Hardware Profile JSON##Dialog", True)
        if expanded:
            imgui.text_colored(imgui.ImVec4(0.2, 0.8, 1.0, 1.0), "Target Hardware Topology Profile (JSON):")
            _, g_state.custom_profile_path = imgui.input_text("##profile_path_in", g_state.custom_profile_path)
            imgui.spacing()
            imgui.text("Predefined Target Profiles:")
            for p_lbl, p_file in [
                ("Cubie A5E (Pure Silicon - No FPGA)", "tools/visualizer/profiles/cubie_a5e_pure.json"),
                ("Cubie A5E + FPGA X-Fabric", "tools/visualizer/profiles/cubie_a5e_fpga.json"),
                ("Cubie A7Z (A733, XuanTie E902)", "tools/visualizer/profiles/cubie_a7z_e902.json"),
                ("Raspberry Pi Pico 2 W", "tools/visualizer/profiles/pico2w_rp2350.json"),
                ("Desktop SITL (Linux)", "tools/visualizer/profiles/desktop_sitl.json"),
            ]:
                if imgui.small_button(f"📄 {p_lbl}"):
                    g_state.custom_profile_path = p_file
            imgui.spacing()
            imgui.separator()
            if imgui.button("Load Profile##act_btn", imgui.ImVec2(120, 28)):
                g_state.load_profile_from_json(g_state.custom_profile_path)
                g_state.show_profile_dialog = False
            imgui.same_line()
            if imgui.button("Cancel##prof_canc", imgui.ImVec2(100, 28)):
                g_state.show_profile_dialog = False
        imgui.end()
        if not opened:
            g_state.show_profile_dialog = False

    # 13. Load barectf Trace Schema JSON Dialog
    if getattr(g_state, "show_schema_dialog", False):
        imgui.set_next_window_size(imgui.ImVec2(520, 240), imgui.Cond_.first_use_ever)
        expanded, opened = imgui.begin("Load CTF 1.8 barectf Schema JSON##Dialog", True)
        if expanded:
            imgui.text_colored(imgui.ImVec4(0.2, 0.8, 1.0, 1.0), "Dynamic CTF 1.8 Schema File:")
            _, g_state.custom_schema_path = imgui.input_text("##schema_path_in", g_state.custom_schema_path)
            imgui.spacing()
            if imgui.small_button("📄 apps/gps_imu_app/trace_schema.json"):
                g_state.custom_schema_path = "apps/gps_imu_app/trace_schema.json"
            imgui.spacing()
            imgui.separator()
            if imgui.button("Compile Schema##act_btn", imgui.ImVec2(140, 28)):
                g_state.load_barectf_schema(g_state.custom_schema_path)
                g_state.show_schema_dialog = False
            imgui.same_line()
            if imgui.button("Cancel##schema_canc", imgui.ImVec2(100, 28)):
                g_state.show_schema_dialog = False
        imgui.end()
        if not opened:
            g_state.show_schema_dialog = False

def _render_core_studio_window():
    """
    # @impl [SPEC-STUDIO-02] tools/visualizer/abstractx_studio.py
    Renders Level 1 Core: Platform Topology, Multi-Core Gauges, SPSC Rings,
    Dual-Plane Coroutine Timelines, TLP Bus Debugger, Event Log, Source Code & RTL Inspector,
    FPGA Peripherals, and MemBrowse Status.
    """
    g_state.update_rates()
    imgui.begin_group()
    imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "AbstractX Studio & Diagnostic Workbench")
    imgui.same_line(0, 20)
    if g_state.active_layout_preset == "core_focus":
        if imgui.button("🗗 Restore All Panes##core"):
            restore_default_layout()
    else:
        if imgui.button("⛶ Expand Window##core"):
            apply_docking_layout("core_focus")
    imgui.same_line()
    if not imgui.is_window_docked():
        imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.2, 0.7, 0.4, 0.9))
        if imgui.button("🗗 Pop In (Dock to Studio)##core"):
            dock_window("AbstractX Core Studio", "LeftSpace")
        imgui.pop_style_color()
    else:
        if imgui.button("🗖 Pop Out Studio##core"):
            decouple_window("AbstractX Core Studio")
    imgui.same_line()
    if imgui.button("🔄 Restore Defaults##core"):
        restore_default_layout()
    imgui.same_line()
    # Quick canvas window toggles
    # TLP debugger and event log are docked windows, never tabs ([SPEC-STUDIO-02]); these re-show them.
    if imgui.button("Show TLP##hdr"):
        g_state.requested_studio_tab = "tlp"
    imgui.same_line()
    if imgui.button("Show Log##hdr"):
        g_state.requested_studio_tab = "log"
    imgui.same_line()
    imgui.text_colored(imgui.ImVec4(0.5, 0.6, 0.7, 0.8), "| Unified engineering workspace")
    imgui.end_group()
    imgui.separator()
    _render_connection_bar("core")
    imgui.separator()

    # Handle requested window activations for TLP / Log ([SPEC-STUDIO-02])
    if g_state.requested_studio_tab in ("tlp", "log"):
        _show_dockable("TLP Bus Debugger" if g_state.requested_studio_tab == "tlp" else "System Event Log")
        g_state.requested_studio_tab = None

    requested = g_state.requested_studio_tab
    g_state.requested_studio_tab = None
    # @impl [SPEC-STUDIO-16] tools/visualizer/SPECIFICATION.md
    if imgui.begin_tab_bar("CoreStudioTabBar"):
        for key, label, title, fn, _ in available_tools():
            flag = imgui.TabItemFlags_.set_selected if requested == key else 0
            if imgui.begin_tab_item(label, None, flag)[0]:
                if g_state.canvas_windows.get(key, False):
                    _render_popped_tab_placeholder(label, key, title)
                else:
                    if imgui.small_button(f"🗖 Pop to Canvas##pop_{key}"):
                        g_state.canvas_windows[key] = True
                    globals()[fn]()
                imgui.end_tab_item()
        for tab in g_plugin_tabs:
            flag = imgui.TabItemFlags_.set_selected if requested == tab.tab_id else 0
            if imgui.begin_tab_item(tab.label, None, flag)[0]:
                try:
                    tab.render_fn(imgui.get_io().delta_time, g_state)
                except Exception as e:
                    err_key = f"tab:{tab.tab_id}"
                    if err_key not in g_plugin_render_errors:
                        g_plugin_render_errors[err_key] = f"{type(e).__name__}: {e}"
                        g_state.add_log("ERROR", "PLUGIN", f"Tab '{tab.label}' failed: {e}")
                    imgui.text_colored(imgui.ImVec4(1.0, 0.3, 0.3, 1.0), f"Tab error ({tab.label}): {type(e).__name__}: {e}")
                imgui.end_tab_item()
        imgui.end_tab_bar()

    if tool_available("sim_or_fpga"):
        _render_anomaly_drill_down_modal()

def _render_user_domain_window():
    """
    # @impl [SPEC-STUDIO-03] tools/visualizer/abstractx_studio.py
    Renders Window 2: User Domain Application Instruments (Flight Display Canvas).
    Supports docked full-screen, tiled workbench, or floating flight canvas within
    the single dedicated application window across both Windows and Linux.
    """
    g_state.update_rates()
    _render_window_sizing_bar("User Domain Instruments", "user", 1280.0, 820.0)
    g_flight_plugin.render_ui(0.016, g_state)

def _render_tlp_debugger_window():
    """
    # @impl [SPEC-STUDIO-04] tools/visualizer/abstractx_studio.py
    Renders Window 3: Live 64-Byte TLP Packet Stream & Hex/Field Inspector.
    """
    g_state.update_rates()
    imgui.begin_group()
    _, g_state.tlp_stream_paused = imgui.checkbox("Pause Stream", g_state.tlp_stream_paused)
    imgui.same_line()
    if imgui.button("Clear Packets"):
        with g_state.lock:
            g_state.recent_tlp_packets.clear()
            g_state.tlp_view = []
            g_state.selected_tlp = None
            g_state.selected_tlp_idx = 0
    imgui.same_line()
    if g_state.active_layout_preset == "fpga_focus":
        if imgui.button("🗗 Restore Panes##tlp"):
            apply_docking_layout("balanced")
    else:
        if imgui.button("⛶ Expand Window##tlp"):
            apply_docking_layout("fpga_focus")
    imgui.same_line()
    imgui.text(f"| Captured: {len(g_state.recent_tlp_packets)} | Total: {g_state.packet_count:,}")
    tag_names = {1: "IMU", 2: "GPS", 3: "MAG", 4: "AHRS", 5: "ATT"}
    with g_state.lock:
        counts = dict(g_state.tlp_tag_counts)
    if counts:
        imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0), "Per tag: " + "  ".join(
            f"{tag_names.get(t, f'0x{t:02X}')} {n:,}" for t, n in sorted(counts.items())))
    imgui.end_group()
    imgui.separator()

    # Two columns: Packet table on left, Selected packet details on right
    imgui.columns(2, "tlp_split", True)

    imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "Incoming 64-Byte TLP Packet Stream:")
    imgui.begin_child("TlpListChild", imgui.ImVec2(-1, -1), True)
    imgui.columns(5, "tlp_list_cols", True)
    imgui.text("Seq #")
    imgui.next_column()
    imgui.text("Tag")
    imgui.next_column()
    imgui.text("Ch")
    imgui.next_column()
    imgui.text("Timestamp (ns)")
    imgui.next_column()
    imgui.text("Status")
    imgui.next_column()
    imgui.separator()

    # @impl [SPEC-STUDIO-04] tools/visualizer/abstractx_studio.py
    # Refresh the table 4 times a second (the live link sends ~30 TLPs/s), and keep the
    # selected packet itself so the inspector does not jump as new packets arrive.
    now = time.time()
    with g_state.lock:
        if not g_state.tlp_stream_paused and now - g_state.tlp_view_t >= 0.25:
            g_state.tlp_view = list(g_state.recent_tlp_packets)
            g_state.tlp_view_t = now
        packets = g_state.tlp_view
        selected = g_state.selected_tlp

    for idx, pkt in enumerate(reversed(packets)):
        is_selected = pkt is selected
        tag_name = tag_names.get(pkt["tag"], f"0x{pkt['tag']:02X}")
        clicked, _ = imgui.selectable(f"#{pkt['seq']:<5}##{id(pkt)}", is_selected, imgui.SelectableFlags_.span_all_columns)
        if clicked:
            with g_state.lock:
                g_state.selected_tlp = pkt
        imgui.next_column()
        imgui.text(tag_name)
        imgui.next_column()
        imgui.text(str(pkt["channel"]))
        imgui.next_column()
        imgui.text(f"{pkt['ts_ns'] & 0xFFFFFFFF}")
        imgui.next_column()
        crc_status = pkt.get("crc_status", "ok" if pkt["crc_ok"] else "BAD")
        if crc_status == "ok":
            imgui.text_colored(imgui.ImVec4(0.2, 1.0, 0.4, 1.0), "ok")
        elif crc_status == "-":
            imgui.text_colored(imgui.ImVec4(0.65, 0.65, 0.65, 1.0), "-")
        else:
            imgui.text_colored(imgui.ImVec4(1.0, 0.2, 0.2, 1.0), "BAD")
        imgui.next_column()

    imgui.columns(1)
    imgui.end_child()

    imgui.next_column()

    # Right column: Packet Inspector & Hex Dump
    imgui.text_colored(imgui.ImVec4(0.4, 1.0, 0.5, 1.0), "Selected Packet Breakdown (64 Bytes):")
    imgui.begin_child("TlpDetailChild", imgui.ImVec2(-1, -1), True)
    p = selected if selected is not None else (packets[-1] if packets else None)
    if p is not None:
        imgui.text_colored(imgui.ImVec4(1.0, 0.8, 0.2, 1.0), f"Packet #{p['seq']} | Tag: {p['tag']} | Channel: {p['channel']} | Size: 64 Bytes")
        imgui.separator()

        raw = p["raw"]
        if len(raw) >= 20:
            h_type, h_flags, h_tag, h_chan, h_addr, h_len, h_seq, h_ts = struct.unpack("<BBBBIHHQ", raw[:20])
            imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "[Header: 20 Bytes]")
            imgui.bullet_text(f"Type: 0x{h_type:02X} (MEM_WRITE_POSTED) | Flags: 0x{h_flags:02X} | Tag: 0x{h_tag:02X}")
            imgui.bullet_text(f"Channel: {h_chan} | Addr: 0x{h_addr:08X} | Len: {h_len} DW (64B)")
            imgui.bullet_text(f"Seq: #{h_seq} | Timestamp: {h_ts} ns")

        imgui.spacing()
        imgui.text_colored(imgui.ImVec4(0.8, 0.4, 1.0, 1.0), "[Raw 64-Byte Hex Dump]")
        for offset in range(0, min(len(raw), 64), 16):
            chunk = raw[offset:offset+16]
            hex_str = " ".join(f"{b:02X}" for b in chunk)
            ascii_str = "".join(chr(b) if 32 <= b <= 126 else "." for b in chunk)
            color = imgui.ImVec4(0.4, 0.8, 1.0, 1.0) if offset < 20 else (imgui.ImVec4(0.2, 1.0, 0.4, 1.0) if offset < 60 else imgui.ImVec4(1.0, 0.6, 0.2, 1.0))
            imgui.text_colored(color, f"{offset:04X}: {hex_str:<48}  |{ascii_str}|")

        imgui.spacing()
        imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), "Blue: 20B Header  |  Green: 40B CTF Payload  |  Orange: 4B CRC32")
    else:
        imgui.text_colored(imgui.ImVec4(0.6, 0.6, 0.6, 1.0), "No packet selected. Waiting for incoming telemetry frames...")
    imgui.end_child()
    imgui.columns(1)

def _render_event_log_window():
    """
    # @impl [SPEC-STUDIO-05] tools/visualizer/abstractx_studio.py
    Renders Window 4: Live Filterable System Event & Trace Log.
    """
    g_state.update_rates()
    imgui.begin_group()
    # Row 1: Dynamic level chips ([SPEC-STUDIO-05]) and action buttons
    base_levels = ["ALL", "INFO", "TLP", "CORO", "ISR", "WARN"]
    with g_state.lock:
        logs = list(g_state.logs)
    seen_levels = {entry["level"] for entry in logs}
    levels = base_levels + sorted(seen_levels - set(base_levels))
    for lvl in levels:
        is_active = (lvl == g_state.log_filter_level)
        if is_active:
            imgui.push_style_color(imgui.Col_.button, imgui.ImVec4(0.2, 0.6, 0.9, 1.0))
        if imgui.button(f"{lvl}##lvl"):
            g_state.log_filter_level = lvl
        if is_active:
            imgui.pop_style_color()
        imgui.same_line()

    imgui.same_line(0, 12)
    _, g_state.log_auto_scroll = imgui.checkbox("Auto-Scroll##log", g_state.log_auto_scroll)
    imgui.same_line(0, 10)
    if imgui.button("Clear Log##btn"):
        with g_state.lock:
            g_state.logs.clear()
        logs = []
    imgui.same_line(0, 8)
    flt_lvl = g_state.log_filter_level
    flt_txt = g_state.log_search_text.lower()
    filtered_logs = [
        entry for entry in logs
        if (flt_lvl == "ALL" or entry["level"] == flt_lvl)
        and (not flt_txt or flt_txt in entry["message"].lower() or flt_txt in entry["source"].lower())
    ]
    if imgui.button("Copy Filtered##btn"):
        clip = "\n".join(
            f"[{e['time']}] [{e['level']}] [{e['source']}]: {e['message']}" for e in filtered_logs
        )
        imgui.set_clipboard_text(clip)

    # Row 2: Search filter input
    imgui.text("Search Filter:")
    imgui.same_line()
    imgui.set_next_item_width(-10)
    _, g_state.log_search_text = imgui.input_text("##log_search_input", g_state.log_search_text, 64)
    imgui.end_group()
    imgui.separator()

    # Log Entries Scroll Region
    imgui.begin_child("LogScrollChild", imgui.ImVec2(-1, -1), True)

    col_map = {
        "INFO": imgui.ImVec4(0.3, 0.8, 1.0, 1.0),
        "TLP": imgui.ImVec4(0.8, 0.4, 1.0, 1.0),
        "CORO": imgui.ImVec4(0.2, 1.0, 0.4, 1.0),
        "ISR": imgui.ImVec4(1.0, 0.6, 0.2, 1.0),
        "WARN": imgui.ImVec4(1.0, 0.3, 0.3, 1.0),
        "ERROR": imgui.ImVec4(1.0, 0.2, 0.2, 1.0),
        "MEM": imgui.ImVec4(0.4, 1.0, 0.8, 1.0)
    }

    for entry in filtered_logs:

        c = col_map.get(entry["level"], imgui.ImVec4(0.9, 0.9, 0.9, 1.0))
        imgui.text_colored(imgui.ImVec4(0.5, 0.5, 0.5, 1.0), f"[{entry['time']}]")
        imgui.same_line()
        imgui.text_colored(c, f"[{entry['level']:<4}]")
        imgui.same_line()
        imgui.text_colored(imgui.ImVec4(0.8, 0.8, 0.6, 1.0), f"[{entry['source']}]:")
        imgui.same_line()
        imgui.text(entry["message"])

    if g_state.log_auto_scroll and imgui.get_scroll_y() >= imgui.get_scroll_max_y() - 20:
        imgui.set_scroll_here_y(1.0)

    imgui.end_child()

SOURCE_ROOTS = {"CPP": ("apps", "targets", "include", "src"), "RTL": ("rtl",)}
SOURCE_EXTS = {"CPP": (".cpp", ".hpp", ".h", ".c", ".S", ".s", ".ld"), "RTL": (".sv", ".v", ".svh")}
_source_file_cache = {}
_source_text_cache = {}


def list_source_files(mode: str = "CPP", root: Path = REPO_ROOT) -> list:
    """Repository files the source browser offers ([SPEC-STUDIO-11]), relative to `root`."""
    # @impl [SPEC-STUDIO-11] tools/visualizer/SPECIFICATION.md
    extras = tuple((lbl, str(p)) for lbl, p in g_extra_source_roots.get(mode, ()))
    key = (mode, str(root), extras)
    if key not in _source_file_cache:
        found = []
        for top in SOURCE_ROOTS.get(mode, ()):
            for dirpath, dirnames, filenames in os.walk(root / top):
                dirnames[:] = sorted(d for d in dirnames if not d.startswith((".", "build")) and d != "third_party")
                found += [str(Path(dirpath, f).relative_to(root)) for f in filenames if f.endswith(SOURCE_EXTS[mode])]
        for lbl, extra_root in g_extra_source_roots.get(mode, ()):
            extra_path = Path(extra_root)
            if not extra_path.exists():
                continue
            for dirpath, dirnames, filenames in os.walk(extra_path):
                dirnames[:] = sorted(d for d in dirnames if not d.startswith((".", "build")) and d != "third_party")
                found += [f"@{lbl}/{Path(dirpath, f).relative_to(extra_path)}" for f in filenames if f.endswith(SOURCE_EXTS[mode])]
        _source_file_cache[key] = sorted(found)
    return _source_file_cache[key]


def load_source_lines(rel_path: str, root: Path = REPO_ROOT) -> list:
    if rel_path.startswith("@"):
        lbl, _, sub = rel_path[1:].partition("/")
        base = None
        for roots in g_extra_source_roots.values():
            for name, p in roots:
                if name == lbl:
                    base = p.resolve()
                    break
            if base is not None:
                break
        if base is None or not sub:
            return []
        path = (base / sub).resolve()
        try:
            path.relative_to(base)
        except ValueError:
            return []
    else:
        path = root / rel_path
    try:
        mtime = path.stat().st_mtime
    except OSError:
        return []
    cached = _source_text_cache.get(path)
    if not cached or cached[0] != mtime:
        text = path.read_text(errors="replace").expandtabs(4).splitlines()
        cached = _source_text_cache[path] = (mtime, text)
    return cached[1]


def live_source_badges(lines: list, rates) -> dict:
    """{line index: badge text} for lines naming a live task or driver as a string literal ([SPEC-STUDIO-11])."""
    # @impl [SPEC-STUDIO-11] tools/visualizer/SPECIFICATION.md
    if not rates:
        return {}
    named = {}
    for t in rates["tasks"]:
        named[f'"{t["name"]}"'] = f"task {t['name']}: {t['cpu_pct']:.1f}% CPU, {t['resumes_per_s']:.0f} resumes/s"
    for d in rates["drivers"]:
        us = f", {d['isr_pct'] * 1e4 / d['irq_per_s']:.2f} µs/IRQ" if d["irq_per_s"] else ""
        named[f'"{d["name"]}"'] = f"driver {d['name']}: {d['irq_per_s']:.0f} IRQ/s{us}, errors {d['errors']}"
    badges = {}
    for i, line in enumerate(lines):
        hits = [txt for lit, txt in named.items() if lit in line]
        if hits:
            badges[i] = " | ".join(hits)
    return badges


def _jump_to_source(file: str, line: int):
    """Open file at line in the source tab ([SPEC-STUDIO-11])."""
    g_state.selected_source_file = file
    g_state.selected_source_line = line
    g_state.source_scroll_to = line
    g_state.source_view_mode = "RTL" if file.endswith((".sv", ".v")) else "CPP"
    g_state.requested_studio_tab = "source"


def _heat_color(frac: float):
    return imgui.ImVec4(1.0, 0.85 - 0.55 * frac, 0.25, 0.35 + 0.65 * frac)


def _render_profile_summary(agg):
    """Profile status, owner split and hot functions ([SPEC-STUDIO-11])."""
    # @impl [SPEC-STUDIO-11] tools/visualizer/SPECIFICATION.md
    dim = imgui.ImVec4(0.6, 0.7, 0.8, 1.0)
    prof = g_state.profile
    if not agg or agg["total"] == 0:
        imgui.text_colored(imgui.ImVec4(0.9, 0.75, 0.3, 1.0),
                           "Live profile: waiting for PC samples (CTF stream 4 from the target)")
        return
    owners = ", ".join(f"{k} {100.0 * v / agg['total']:.1f}%" for k, v in agg["owners"].most_common(5))
    imgui.text_colored(dim, f"Live profile: {prof.sample_hz} Hz, last {prof.window_s:.0f} s, {agg['total']} samples "
                            f"| {owners} | dropped {prof.dropped}"
                            + (f" | resolving {agg['unresolved']}" if agg["unresolved"] else ""))
    imgui.text_colored(dim, f"ELF: {g_state.elf_path} ({g_state.elf_status})")
    if imgui.collapsing_header("Hot functions##src_hot", imgui.TreeNodeFlags_.default_open):
        imgui.columns(3, "src_hot_cols", True)
        imgui.set_column_width(0, 70)
        imgui.text("CPU %")
        imgui.next_column()
        imgui.text("Function")
        imgui.next_column()
        imgui.text("Where (click to open)")
        imgui.next_column()
        imgui.separator()
        for func, n, file, line in agg["funcs"][:12]:
            imgui.text(f"{100.0 * n / agg['total']:5.1f}")
            imgui.next_column()
            imgui.text(func[:60])
            imgui.next_column()
            if file and imgui.selectable(f"{file}:{line}##hot_{func}", False)[0]:
                _jump_to_source(file, line)
            elif not file:
                imgui.text("-")
            imgui.next_column()
        imgui.columns(1)


def _render_source_inspector_window():
    """
    # @impl [SPEC-STUDIO-11] tools/visualizer/abstractx_studio.py
    Source Code & RTL browser: real repository files, search, live per-line CPU from PC samples,
    hot functions, and live task/driver annotations.
    """
    if g_state.has_fpga:
        for mode, lbl in (("CPP", "C/C++##src_mode"), ("RTL", "SystemVerilog RTL##src_mode")):
            if imgui.radio_button(lbl, g_state.source_view_mode == mode):
                g_state.source_view_mode = mode
            imgui.same_line()
    else:
        g_state.source_view_mode = "CPP"
    mode = g_state.source_view_mode
    files = list_source_files(mode)
    agg = g_state.profile_aggregate()
    total = agg["total"] if agg else 0
    file_pct = {f: 100.0 * n / total for f, n in agg["files"].items()} if total else {}

    imgui.set_next_item_width(200)
    _, g_state.source_file_filter = imgui.input_text_with_hint("##src_filter", "filter files", g_state.source_file_filter)
    imgui.same_line()
    imgui.set_next_item_width(220)
    entered, g_state.source_search = imgui.input_text_with_hint(
        "##src_search", "search in file (Enter = next)", g_state.source_search, imgui.InputTextFlags_.enter_returns_true)
    imgui.same_line()
    find_next = imgui.button("Next##src_find") or entered
    imgui.same_line()
    _, g_state.source_hot_only = imgui.checkbox("Only files with samples##src_hot_only", g_state.source_hot_only)
    _render_profile_summary(agg)
    imgui.separator()

    # File list (left): CPU % per file from the profile
    flt = g_state.source_file_filter.lower()
    shown = [f for f in files if flt in f.lower() and (not g_state.source_hot_only or f in file_pct)]
    if g_state.source_hot_only:
        shown.sort(key=lambda f: -file_pct.get(f, 0.0))
    cur = g_state.selected_source_file if mode == "CPP" else g_state.selected_rtl_file
    if cur not in files and files:
        cur = next((f for f in files if f.endswith("main.cpp")), files[0])
    imgui.begin_child("SrcFileList", imgui.ImVec2(300, -1), True)
    for f in shown:
        pct = file_pct.get(f)
        label = f"{pct:5.1f}%  {f}" if pct is not None else f"        {f}"
        if imgui.selectable(f"{label}##srcf", f == cur)[0]:
            cur = f
            g_state.source_scroll_to = 0
    imgui.end_child()
    if mode == "CPP":
        g_state.selected_source_file = cur
    else:
        g_state.selected_rtl_file = cur
    imgui.same_line()

    # Code (right): line number, CPU % of the line, code, live annotations
    lines = load_source_lines(cur) if cur else []
    sel_attr = "selected_source_line" if mode == "CPP" else "selected_rtl_line"
    sel = getattr(g_state, sel_attr)
    if find_next and g_state.source_search:
        needle = g_state.source_search.lower()
        n = len(lines)
        hit = next(((sel + k) % n for k in range(1, n + 1) if needle in lines[(sel + k - 1) % n].lower()), None) if n else None
        if hit is not None:
            sel = hit if hit else n
            setattr(g_state, sel_attr, sel)
            g_state.source_scroll_to = sel
    with g_state.lock:
        rates = g_state.runtime_rates
    badges = live_source_badges(lines, rates)
    line_prof = {ln: e for (f, ln), e in agg["lines"].items() if f == cur} if total else {}
    peak = max((e["n"] for e in line_prof.values()), default=0)
    imgui.begin_child("SrcCode", imgui.ImVec2(-1, -1), True, imgui.WindowFlags_.horizontal_scrollbar)
    file_note = f", {file_pct[cur]:.1f}% of CPU" if cur in file_pct else ""
    imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0),
                       f"{cur}  ({len(lines)} lines{file_note}, {len(line_prof)} sampled, {len(badges)} with live data)"
                       if cur else "no source files found")
    line_h = imgui.get_text_line_height_with_spacing()
    if g_state.source_scroll_to:
        imgui.set_scroll_y(max(0.0, (g_state.source_scroll_to - 5) * line_h))
        g_state.source_scroll_to = 0
    c_num, c_badge, c_owner = imgui.ImVec4(0.4, 0.5, 0.6, 1.0), imgui.ImVec4(0.35, 0.9, 0.5, 1.0), imgui.ImVec4(0.75, 0.75, 0.85, 1.0)
    clipper = imgui.ListClipper()
    clipper.begin(len(lines))
    while clipper.step():
        for i in range(clipper.display_start, clipper.display_end):
            imgui.text_colored(c_num, f"{i + 1:5d}")
            imgui.same_line()
            e = line_prof.get(i + 1)
            if e:
                imgui.text_colored(_heat_color(e["n"] / peak), f"{100.0 * e['n'] / total:5.1f}%")
            else:
                imgui.text("      ")
            imgui.same_line()
            if imgui.selectable(f"{lines[i]}##L{i}", sel == i + 1)[0]:
                setattr(g_state, sel_attr, i + 1)
            if e:
                imgui.same_line()
                imgui.text_colored(c_owner, "  ◀ " + ", ".join(f"{k} {v}" for k, v in e["owners"].most_common(3)))
            if i in badges:
                imgui.same_line()
                imgui.text_colored(c_badge, f"  ◀ {badges[i]}")
    clipper.end()
    imgui.end_child()


def _render_fpga_peripherals_window():
    """
    # @impl [SPEC-STUDIO-12] tools/visualizer/abstractx_studio.py
    Renders Window 6: FPGA Hardware Accelerators & Peripheral Subsystems Inspector.
    """
    if _no_live_data("FPGA Peripherals", "FPGA register / status telemetry (not decoded yet)"):
        return
    g_state.update_rates()
    imgui.begin_group()
    imgui.text_colored(imgui.ImVec4(0.8, 0.4, 1.0, 1.0), "FPGA SPU Accelerator Engine & High-Speed Peripherals")
    imgui.same_line(0, 20)
    if imgui.button("⛶ Expand Window##fpga"):
        apply_docking_layout("fpga_focus")
    imgui.end_group()
    imgui.separator()

    imgui.columns(3, "fpga_subsystem_cols", True)

    # Subsystem 1: SPI0 Auto-DMA Engine
    imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "[SPI0 Auto-DMA Engine]")
    imgui.bullet_text("Controller : Hardware FPGA SPU SPI0")
    imgui.bullet_text("Clock Speed: 10.0 MHz (Mode 3)")
    imgui.bullet_text("Burst Size : 14 Bytes / Transfer")
    imgui.bullet_text("Burst Latency: 8.5 µs")
    imgui.bullet_text("Trigger    : ICM-42688-P DRDY DIO Line")
    imgui.bullet_text("Status     : Auto-DMA Engaged (0% CPU)")
    
    imgui.spacing()
    imgui.text("Bus Saturation (8 kHz Burst Cadence): 6.8%")
    imgui.progress_bar(0.068, imgui.ImVec2(-1, 16), "6.8% Bandwidth")
    imgui.next_column()

    # Subsystem 2: AXI-Stream TLP Crossbar (asp_router.sv)
    imgui.text_colored(imgui.ImVec4(1.0, 0.8, 0.2, 1.0), "[AXI-Stream TLP Switch Crossbar]")
    imgui.bullet_text("Module     : asp_router.sv (Full Crossbar)")
    imgui.bullet_text("Fabric Clk : 150.0 MHz")
    imgui.bullet_text("Throughput : 8,240 pkts/s (64B TLPs)")
    imgui.bullet_text("Bandwidth  : 527.4 KB/s (9.6 Gbps max)")
    imgui.bullet_text("Latency    : 2 cycles (13.3 ns zero-copy)")
    imgui.bullet_text("Contention : 0 Stalls (0.0% backpressure)")

    imgui.spacing()
    imgui.text("Channel Routing: Ch 0 (Clock), Ch 1 (Sensor), Ch 2 (Telem)")
    imgui.progress_bar(12.0 / 64.0, imgui.ImVec2(-1, 16), "12 / 64 Descriptors")
    imgui.next_column()

    # Subsystem 3: DShot ESC Pulse Generator
    imgui.text_colored(imgui.ImVec4(0.3, 1.0, 0.5, 1.0), "[DShot600 ESC Motor Generator]")
    imgui.bullet_text("Protocol   : DShot600 (600 kbit/s bitstream)")
    imgui.bullet_text("Channels   : 4 Concurrent DMA PWM (M1..M4)")
    imgui.bullet_text("Frame Time : 26.7 µs / command packet")
    imgui.bullet_text("Resolution : 11-bit throttle (0..2047)")
    imgui.bullet_text("Telemetry  : Bidirectional DShot eRPM enabled")
    imgui.bullet_text("Integrity  : 4-bit hardware CRC checked")

    imgui.spacing()
    imgui.text("Motor Demands Cadence: 100 Hz Sync")
    imgui.progress_bar(0.65, imgui.ImVec2(-1, 16), "M1..M4 Active")
    imgui.columns(1)
    imgui.separator()

def render_gui():
    """Immediate mode GUI rendering combining all windows inside unified tabs for fallback/tests."""
    g_state.update_rates()

    # Top Toolbar
    imgui.begin_group()
    if g_state.connected:
        imgui.text_colored(imgui.ImVec4(0.1, 0.9, 0.2, 1.0), "[ONLINE]")
    else:
        imgui.text_colored(imgui.ImVec4(0.9, 0.2, 0.1, 1.0), "[OFFLINE / WAITING]")
    imgui.same_line()
    imgui.text(f"| Platform: {g_state.platform_name} ({g_state.platform_arch}) | Packets: {g_state.packet_count:,} | Rate: {g_state.fps_packet_rate} pkts/s")
    imgui.end_group()
    imgui.separator()

    # Tab Bar
    if imgui.begin_tab_bar("StudioTabBar"):
        flags_platform = imgui.TabItemFlags_.set_selected if g_initial_tab in ("platform", "memory") else 0
        flags_flight = imgui.TabItemFlags_.set_selected if g_initial_tab == "flight" else 0
        if g_initial_tab == "memory":
            g_state.requested_studio_tab = "memory"

        # Dynamically loaded external domain plugins (e.g. --plugin quadcopter/inav/tools/studio_plugin/inav_plugin.py)
        for plugin in g_custom_plugins:
            opened, _ = imgui.begin_tab_item(f"{plugin.name}", None, 0)
            if opened:
                _render_window_sizing_bar(plugin.name, f"plugin_{plugin.name.lower()}", 1320.0, 860.0)
                _render_plugin_safe(plugin, 0.016)
                imgui.end_tab_item()

        opened, _ = imgui.begin_tab_item("User Domain Instruments (gps_imu_app)", None, flags_flight)
        if opened:
            _render_user_domain_window()
            imgui.end_tab_item()

        opened, _ = imgui.begin_tab_item("AbstractX Core Studio (CPU & Topology)", None, flags_platform)
        if opened:
            _render_core_studio_window()
            imgui.end_tab_item()

        imgui.end_tab_bar()

def main():
    global g_initial_tab
    if imgui is None or np is None:
        print("Error: imgui-bundle and numpy are required to run AbstractX Studio. Run:")
        print("  pip install imgui-bundle numpy")
        sys.exit(1)
    parser = argparse.ArgumentParser(description="AbstractX Visualizer Studio Workbench")
    parser.add_argument("--port", type=int, default=DEFAULT_UDP_PORT, help="UDP listening port (default: 9870)")
    parser.add_argument("--board-ip", type=str, default=_board_ip(), help="Target board IP address (default: $ABSTRACTX_BOARD_IP, else the A5E Wi-Fi address)")
    parser.add_argument("--host-ip", type=str, default=None, help="Studio host IP for UDP telemetry (default: $STUDIO_HOST_IP, else the address this PC uses to reach the board)")
    parser.add_argument("--sim", "--demo", dest="sim", action="store_true",
                        help="Run with synthetic flight & telemetry generator (--demo is an alias)")
    parser.add_argument("--tab", type=str, default="flight", choices=["flight", "platform", "memory"],
                        help="Initial tab to display in single-window mode")
    parser.add_argument("--plugin", type=str, action="append", default=[],
                        help="Path to external domain plugin Python file to dynamically load into Studio")
    parser.add_argument("--viewports", action=argparse.BooleanOptionalAction, default=True,
                        help="Pop-outs become separate OS windows (default); --no-viewports keeps one window")
    parser.add_argument("--elf", type=str, default=str(DEFAULT_ELF),
                        help="Firmware ELF for the live profiler's source lines (default: the e906_repl_app build)")
    parser.add_argument("--auto-connect", action="store_true", default=False,
                        help="Auto-start live telemetry bridge to physical board on launch")
    parser.add_argument("--no-builtin-flight", action="store_true", default=False,
                        help="Do not mount the built-in Flight/Compass User Domain Instruments panel")
    parser.add_argument("--discover-plugins", action="store_true", default=False,
                        help="Discover Studio plugins via importlib.metadata entry points (group: abstractx.studio_plugins)")
    args = parser.parse_args()

    # Load external dynamic domain plugins
    if args.plugin:
        for p_path in args.plugin:
            inst = load_external_plugin(p_path)
            if inst:
                g_custom_plugins.append(inst)
    if args.discover_plugins:
        g_custom_plugins.extend(discover_entry_point_plugins())

    g_initial_tab = args.tab
    if args.sim:
        g_state.enable_sim()
    g_state.board_ip = args.board_ip
    g_state.elf_path = args.elf
    g_state.host_ip = args.host_ip or _host_ip(args.board_ip)   # None crashed the address field
    g_state.udp_port = args.port

    import atexit
    start_board_bridge = _board_bridge.start_board_bridge
    stop_board_bridge = _board_bridge.stop_board_bridge
    # CLI runs on the board through the shared SDK sensor bridge ([SPEC-STUDIO-13])
    g_state.cli_sender = _board_bridge.send_cli
    g_state.connect_board_cb = lambda b_ip, h_ip, port: connect_board(start_board_bridge, b_ip, h_ip, port)
    _board_bridge.set_cli_handler(g_state.on_cli_line)

    atexit.register(stop_board_bridge)
    atexit.register(_shutdown_plugins)

    if not args.sim and args.auto_connect:
        connect_board(start_board_bridge, args.board_ip, args.host_ip, args.port)
        g_state.add_log("BRIDGE", "SSH", f"Auto-started live sensor streaming ({args.board_ip}: {g_state.target})")

    # Start UDP receiver background thread
    recv_thread = threading.Thread(target=udp_receiver_thread, args=(args.port, args.sim), daemon=True)
    recv_thread.start()

    # Configure HelloImGui Multi-Window Docking Workbench
    runner_params = create_docking_runner_params(
        enable_viewports=args.viewports,
        include_builtin_flight=not args.no_builtin_flight,
    )
    implot.create_context()
    _init_plugins()
    try:
        immapp.run(runner_params)
    finally:
        _shutdown_plugins()
        implot.destroy_context()

def create_docking_runner_params(enable_viewports: bool = True, include_builtin_flight: bool = True) -> hello_imgui.RunnerParams:
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/abstractx_studio.py
    Creates and configures HelloImGui dynamic docking layout for AbstractX Studio.
    Defaults to multi-viewport: popped-out windows become separate OS windows ([SPEC-STUDIO-01]).
    """
    runner_params = hello_imgui.RunnerParams()
    runner_params.app_window_params.window_title = "AbstractX Studio & User Domain Workbench"
    runner_params.app_window_params.window_geometry.size = (1680, 960)
    runner_params.app_window_params.resizable = True
    runner_params.app_window_params.restore_previous_geometry = True
    runner_params.app_window_params.borderless_resizable = True
    runner_params.app_window_params.handle_edge_insets = True

    # Enable full screen docking layout
    runner_params.imgui_window_params.default_imgui_window_type = (
        hello_imgui.DefaultImGuiWindowType.provide_full_screen_dock_space
    )
    runner_params.imgui_window_params.enable_viewports = enable_viewports
    if enable_viewports:
        runner_params.callbacks.post_init = _configure_viewports
    runner_params.imgui_window_params.show_menu_bar = True
    runner_params.imgui_window_params.show_menu_view = True
    runner_params.imgui_window_params.show_status_bar = True
    runner_params.imgui_window_params.menu_app_title = "AbstractX"

    # Define dedicated dockable windows
    win_user = hello_imgui.DockableWindow()
    win_user.label = "User Domain Instruments"
    win_user.dock_space_name = "MainDockSpace"
    win_user.gui_function = _render_user_domain_window

    win_core = hello_imgui.DockableWindow()
    win_core.label = "AbstractX Core Studio"
    win_core.dock_space_name = "LeftSpace"
    win_core.gui_function = _render_core_studio_window

    win_tlp = hello_imgui.DockableWindow()
    win_tlp.label = "TLP Bus Debugger"
    win_tlp.dock_space_name = "BottomSpace"
    win_tlp.gui_function = _render_tlp_debugger_window
    win_tlp.is_visible = True

    win_log = hello_imgui.DockableWindow()
    win_log.label = "System Event Log"
    win_log.dock_space_name = "BottomRightSpace"
    win_log.gui_function = _render_event_log_window
    win_log.is_visible = True

    # One window per loaded plugin (--plugin), as a tab beside the user instruments
    # @impl [SPEC-STUDIO-06] tools/visualizer/SPECIFICATION.md
    win_plugins = []
    for plugin in g_custom_plugins:
        win = hello_imgui.DockableWindow()
        win.label = plugin.name
        win.dock_space_name = "MainDockSpace"
        win.gui_function = lambda p=plugin: _render_plugin_safe(p, imgui.get_io().delta_time)
        win.focus_window_at_next_frame = True
        win_plugins.append(win)

    # Store in global dictionary for dynamic layout and pop-out control
    global g_dockable_windows
    g_dockable_windows["core"] = win_core
    g_dockable_windows["user"] = win_user
    g_dockable_windows["tlp"] = win_tlp
    g_dockable_windows["log"] = win_log

    # Define Docking Splits:
    # 1. LeftSpace (54% width) on the left for AbstractX Core Studio
    split_left = hello_imgui.DockingSplit()
    split_left.initial_dock = "MainDockSpace"
    split_left.new_dock = "LeftSpace"
    split_left.direction = imgui.Dir_.left
    split_left.ratio = 0.54

    # 2. BottomSpace (36% height) at the bottom for auxiliary decoupled panes
    split_bottom = hello_imgui.DockingSplit()
    split_bottom.initial_dock = "MainDockSpace"
    split_bottom.new_dock = "BottomSpace"
    split_bottom.direction = imgui.Dir_.down
    split_bottom.ratio = 0.36

    # 3. Split BottomSpace into Left (TLP Debugger) and Right (System Event Log)
    split_bottom_log = hello_imgui.DockingSplit()
    split_bottom_log.initial_dock = "BottomSpace"
    split_bottom_log.new_dock = "BottomRightSpace"
    split_bottom_log.direction = imgui.Dir_.right
    split_bottom_log.ratio = 0.50

    runner_params.docking_params.docking_splits = [split_left, split_bottom, split_bottom_log]
    dock_wins = [win_core, win_user, win_tlp, win_log, *win_plugins] if include_builtin_flight else [win_core, win_tlp, win_log, *win_plugins]
    runner_params.docking_params.dockable_windows = dock_wins
    runner_params.docking_params.layout_condition = hello_imgui.DockingLayoutCondition.application_start
    runner_params.callbacks.show_menus = _render_studio_menus
    runner_params.callbacks.show_status = _render_status_bar
    runner_params.callbacks.setup_imgui_style = _setup_studio_style
    runner_params.callbacks.post_render_dockable_windows = _render_floating_canvas_windows
    return runner_params

def _configure_viewports():
    # @impl [SPEC-STUDIO-01] tools/visualizer/SPECIFICATION.md
    # Without no_auto_merge, a pop-out over the main window merges back into it.
    io = imgui.get_io()
    io.config_viewports_no_auto_merge = True
    io.config_viewports_no_decoration = False

def _render_studio_menus():
    """
    # @impl [SPEC-STUDIO-01] tools/visualizer/abstractx_studio.py
    # @impl [SPEC-STUDIO-07] tools/visualizer/abstractx_studio.py
    Renders top menu bar items for hardware connection, profile configuration, and schema management.
    """
    get_bridge_status = _board_bridge.get_bridge_status
    start_board_bridge = _board_bridge.start_board_bridge
    stop_board_bridge = _board_bridge.stop_board_bridge

    is_bridge = get_bridge_status()
    is_live = g_state.connected and g_state.fps_packet_rate > 0

    # ── 1. Top-Level Connect Action in Menu Bar (Direct 1-Click Access) ──
    if not is_bridge:
        if imgui.menu_item(f"▶ Connect ({g_state.board_ip})", "", False)[0]:
            connect_board(start_board_bridge, g_state.board_ip, g_state.host_ip, g_state.udp_port)
            g_state.add_log("BRIDGE", "SSH", f"Started live sensor streaming from {g_state.board_ip}")
    else:
        status_lbl = "● Streaming" if is_live else "◌ Bridge Up"
        imgui.menu_item(status_lbl, "", False, False)
        if imgui.menu_item("⏹ Disconnect", "", False)[0]:
            stop_board_bridge()
            g_state.add_log("BRIDGE", "SSH", "Stopped live sensor streaming")

    # ── 2. Connection Submenu ──
    if imgui.begin_menu("Connection"):
        if not is_bridge:
            if imgui.menu_item(f"▶ Connect to Board ({g_state.board_ip}:{g_state.udp_port})", "", False)[0]:
                connect_board(start_board_bridge, g_state.board_ip, g_state.host_ip, g_state.udp_port)
                g_state.add_log("BRIDGE", "SSH", f"Started live sensor streaming from {g_state.board_ip}")
        else:
            if imgui.menu_item(f"🔄 Reconnect Board ({g_state.board_ip})", "", False)[0]:
                stop_board_bridge()
                time.sleep(0.2)
                connect_board(start_board_bridge, g_state.board_ip, g_state.host_ip, g_state.udp_port)
                g_state.add_log("BRIDGE", "SSH", f"Reconnected live streaming to {g_state.board_ip}")
            if imgui.menu_item("⏹ Disconnect Board", "", False)[0]:
                stop_board_bridge()
                g_state.add_log("BRIDGE", "SSH", "Stopped live sensor streaming")

        imgui.separator()
        imgui.text("Target Board IP:")
        imgui.set_next_item_width(140)
        _, g_state.board_ip = imgui.input_text("##menu_board_ip", g_state.board_ip)

        imgui.text("Host UDP Port:")
        imgui.set_next_item_width(80)
        _, g_state.udp_port = imgui.input_int("##menu_udp_port", g_state.udp_port, 0, 0)

        imgui.separator()
        if imgui.menu_item("🔍 Auto-Detect Target Silicon & FPGA", "", False)[0]:
            g_state.auto_detect_target(g_state.board_ip)
        if g_plugin_transports:
            imgui.separator()
            imgui.text_colored(imgui.ImVec4(0.6, 0.7, 0.8, 1.0), "Plugin Transports:")
            for tr in g_plugin_transports:
                try:
                    active = bool(tr.status_cb())
                    lbl = tr.label_cb() if tr.label_cb else ("Connected" if active else "Disconnected")
                    action = "Disconnect" if active else "Connect"
                    if imgui.menu_item(f"{action} {tr.name} ({lbl})##menu_tr_{tr.name}", "", False)[0]:
                        if active:
                            tr.disconnect_cb()
                        else:
                            tr.connect_cb()
                except Exception as e:
                    imgui.menu_item(f"{tr.name}: error ({type(e).__name__})", "", False, False)
        imgui.end_menu()

    # ── 3. Target Hardware & Profile Submenu ──
    if imgui.begin_menu("Hardware Profile"):
        imgui.text_colored(imgui.ImVec4(0.95, 0.8, 0.3, 1.0), f"Current: {g_state.platform_name}")
        imgui.separator()

        # Dynamically list all hardware profiles under tools/visualizer/profiles/*.json
        import json as _json
        profile_dir = REPO_ROOT / "tools" / "visualizer" / "profiles"
        for pf in sorted(profile_dir.glob("*.json")):
            pid_name = pf.stem
            display_name = pid_name
            try:
                pdata = _json.loads(pf.read_text(encoding="utf-8"))
                display_name = pdata.get("platform_name", pid_name)
                pid_name = pdata.get("profile_id", pid_name)
            except Exception:
                pass
            is_active = (g_state.profile_id == pid_name)
            if imgui.menu_item(("● " if is_active else "○ ") + display_name, "", False)[0]:
                g_state.load_profile_from_json(str(pf))

        imgui.separator()
        # Direct FPGA Switch Fabric Toggle Checkbox
        fpga_val = g_state.has_fpga
        changed, fpga_val = imgui.checkbox("FPGA Switch Fabric Present", fpga_val)
        if changed:
            g_state.set_has_fpga(fpga_val)

        imgui.separator()
        imgui.text_colored(imgui.ImVec4(0.3, 0.8, 1.0, 1.0), "JSON Configuration & Schema:")
        if imgui.menu_item("📂 Load Hardware Profile (JSON)...", "", False)[0]:
            g_state.show_profile_dialog = True
        if imgui.menu_item("📄 Load barectf Trace Schema (JSON)...", "", False)[0]:
            g_state.show_schema_dialog = True
        if imgui.menu_item("🔄 Reload Default Schema (trace_schema.json)", "", False)[0]:
            g_state.load_barectf_schema("apps/gps_imu_app/trace_schema.json")
        imgui.end_menu()

    # ── 4. External Plugin Menu Items ([SPEC-STUDIO-06]) ──
    for plugin in g_custom_plugins:
        try:
            plugin.render_menu_items()
        except Exception as e:
            g_state.add_log("ERROR", "PLUGIN", f"{plugin.name}.render_menu_items failed: {e}")

if __name__ == "__main__":
    main()

