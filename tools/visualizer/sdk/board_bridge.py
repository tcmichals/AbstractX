"""
AbstractX Studio SDK: Shared SSH/RPMsg live board bridge service.
Moved out of flight_plugin.py so core Studio and any domain plugin share one transport.
"""

import collections
import pathlib as _pl
import shlex
import socket
import subprocess
import sys
import threading
from pathlib import Path

from .tlp import (
    ASP_DMA_CMD_DISABLE,
    ASP_DMA_CMD_ENABLE,
    ASP_DMA_CMD_SETUP,
    build_auto_dma_cfg_tlp,
)

# Ensure both import paths (`sdk.board_bridge` and `tools.visualizer.sdk.board_bridge`)
# share the exact same module object and singleton process state.
_mod = sys.modules.get(__name__)
if _mod is not None:
    sys.modules.setdefault("sdk.board_bridge", _mod)
    sys.modules.setdefault("tools.visualizer.sdk.board_bridge", _mod)

_TOOLS_DIR = str(_pl.Path(__file__).resolve().parents[3] / "tools")
if _TOOLS_DIR not in sys.path:
    sys.path.insert(0, _TOOLS_DIR)
from board_target import board_ip as _board_ip, host_ip as _host_ip  # noqa: E402  # @impl [SPEC-AUDIT-13] docs/SPECTRACE.md

g_bridge_proc = None
g_trace_bridge_proc = None
# Last bridge output lines. The pipe must be read: once its 64 KB fill, the bridge blocks
# on print() and the live stream stops (looked like a disconnect after a few minutes).
g_bridge_log = collections.deque(maxlen=200)
# Studio's handler for '!CLI:...' lines from the sensor bridge ([SPEC-STUDIO-13]).
g_cli_handler = None
g_bridge_runtime_mode = "python"  # "python" (MicroPython raw_sensor_streamer) or "cpp" (C++20 e906_coprocessor + RPMsg)


def set_cli_handler(handler) -> None:
    """Register Studio's callback for '!CLI:...' lines emitted by the bridge."""
    global g_cli_handler
    g_cli_handler = handler


def _drain_bridge_output(proc) -> None:
    for line in proc.stdout:
        line = line.rstrip()
        if line.startswith("!CLI:") and g_cli_handler is not None:
            g_cli_handler(line)
        else:
            g_bridge_log.append(line)


def send_cli(cid: str, code_hex: str) -> bool:
    """Send one CLI command to the board's MicroPython through the sensor bridge's stdin."""
    # @impl [SPEC-STUDIO-13] tools/visualizer/SPECIFICATION.md
    proc = g_bridge_proc
    if proc is None or proc.poll() is not None or proc.stdin is None:
        return False
    try:
        proc.stdin.write(f"CLI {cid} {code_hex}\n")
        proc.stdin.flush()
        return True
    except (BrokenPipeError, OSError, ValueError):
        return False


def set_bridge_runtime_mode(mode: str) -> None:
    global g_bridge_runtime_mode
    g_bridge_runtime_mode = mode


def send_auto_dma_control(
    enable: bool,
    setup_first: bool = False,
    board_ip: str = _board_ip(),
    ctrl_port: int = 9872,
    trigger_pin: int = 264,
) -> bool:
    """
    Sends Auto-DMA (PI8 DRDY -> DMA -> SPI1 -> TLP ring) configuration to BOTH:
      1. C++20 E906 firmware / RPMsg bridge via 64-byte ASP_TLP_TYPE_DMA_CFG (0x11) UDP datagrams on :9872
      2. MicroPython E906 raw_sensor_streamer via CLI EXEC ('setup_drdy()' / 'set_auto_dma(True/False)')
    """
    ok_udp = False
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        targets = {(board_ip, ctrl_port), ("127.0.0.1", ctrl_port)}
        if setup_first:
            setup_tlp = build_auto_dma_cfg_tlp(ASP_DMA_CMD_SETUP, trigger_pin=trigger_pin)
            for tgt in targets:
                try:
                    sock.sendto(setup_tlp, tgt)
                except OSError:
                    pass
        cmd_code = ASP_DMA_CMD_ENABLE if enable else ASP_DMA_CMD_DISABLE
        cmd_tlp = build_auto_dma_cfg_tlp(cmd_code, trigger_pin=trigger_pin)
        for tgt in targets:
            try:
                sock.sendto(cmd_tlp, tgt)
                ok_udp = True
            except OSError:
                pass
        sock.close()
    except OSError:
        pass

    py_expr = (
        f"setup_drdy({trigger_pin}, True)"
        if (setup_first and enable)
        else f"set_auto_dma({ 'True' if enable else 'False' })"
    )
    ok_cli = send_cli("dma", py_expr.encode().hex())
    return ok_udp or ok_cli


def get_bridge_status() -> bool:
    """Returns True if the background SSH telemetry bridge process is actively running."""
    global g_bridge_proc
    return g_bridge_proc is not None and g_bridge_proc.poll() is None


def start_board_bridge(
    board_ip: str = _board_ip(),
    host_ip: str | None = None,
    port: int = 9870,
    runtime_mode: str | None = None,
):
    """
    # @impl [SPEC-USER-PLUGIN-01] tools/visualizer/sdk/board_bridge.py
    Spawns background telemetry bridge on Radxa Cubie A5E / A7Z via SSH, supporting:
      - runtime_mode="python": MicroPython raw_sensor_streamer.py + board_studio_bridge.py
      - runtime_mode="cpp"   : Native C++20 firmware + e906_rpmsg_studio_bridge / e906_rpmsg_bridge.py studio
    """
    global g_bridge_proc, g_bridge_runtime_mode, g_trace_bridge_proc
    if runtime_mode is not None:
        g_bridge_runtime_mode = runtime_mode
    if get_bridge_status():
        return
    # Copy the repo's board scripts first: the board must run what is checked in, not stale
    # copies in /root (2026-10-21: a missing sensor_contract.py stopped the bridge at start).
    repo = Path(__file__).resolve().parents[3]
    board_files = [
        repo / "apps/e906_repl_app/run_e906_script.py",
        repo / "apps/e906_repl_app/raw_sensor_streamer.py",
        repo / "apps/e906_repl_app/flight_sensors.py",
        repo / "apps/e906_repl_app/sensor_contract.py",
        repo / "tools/board_studio_bridge.py",
        repo / "tools/e906_rpmsg_bridge.py",
        repo / "apps/gps_imu_app/platforms/linux/e906_rpmsg_studio_bridge.cpp",
    ]
    copy = subprocess.run(
        [
            "scp", "-O", "-q", "-o", "BatchMode=yes", "-o", "ConnectTimeout=3",
            *map(str, board_files), f"root@{board_ip}:/root/",
        ],
        capture_output=True, text=True, timeout=20,
    )
    g_bridge_log.append(
        f"[STUDIO] copied {len(board_files)} board files: "
        f"{'ok' if copy.returncode == 0 else copy.stderr.strip()}"
    )
    resolved_host = host_ip or _host_ip(board_ip)
    q_host = shlex.quote(str(resolved_host))
    q_port = shlex.quote(str(int(port)))
    if g_bridge_runtime_mode == "cpp":
        # Native C++20 mode: prefer compiled /root/e906_rpmsg_studio_bridge if present on board,
        # otherwise fall back to e906_rpmsg_bridge.py studio (bridges abstractx-tlp 1024 + abstractx-trace 1025 + UDP :9872).
        remote_cmd = (
            f"EXIT_ON_STDIN_EOF=1 STUDIO_HOST_IP={q_host} STUDIO_PORT={q_port} "
            f"sh -c 'if [ -x /root/e906_rpmsg_studio_bridge ]; then "
            f"exec /root/e906_rpmsg_studio_bridge --udp-host {q_host} --udp-port {q_port} --listen-port 9872 --exit-on-stdin-eof; "
            f"else exec python3 -u /root/e906_rpmsg_bridge.py studio --udp-host {q_host} --udp-port {q_port} --listen-port 9872 --exit-on-stdin-eof; fi'"
        )
        cmd = ["ssh", "-o", "StrictHostKeyChecking=no", f"root@{board_ip}", remote_cmd]
        try:
            g_bridge_proc = subprocess.Popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            threading.Thread(target=_drain_bridge_output, args=(g_bridge_proc,), daemon=True).start()
        except Exception as e:
            print(f"Error starting C++ board bridge: {e}", file=sys.stderr)
        return

    cmd = [
        "ssh", "-o", "StrictHostKeyChecking=no", f"root@{board_ip}",
        f"EXIT_ON_STDIN_EOF=1 STUDIO_HOST_IP={q_host} STUDIO_PORT={q_port} STREAM_DURATION=0 python3 -u /root/board_studio_bridge.py",
    ]
    try:
        g_bridge_proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,  # closes with Studio, so the board bridge exits too
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        threading.Thread(target=_drain_bridge_output, args=(g_bridge_proc,), daemon=True).start()
    except Exception as e:
        print(f"Error starting board bridge: {e}", file=sys.stderr)
    # Runtime status and trace: forward the 'abstractx-trace' endpoint unchanged; the bridge
    # exits when this ssh session closes. @impl [SPEC-E906-REPL-18] apps/e906_repl_app/SPECIFICATION.md
    try:
        g_trace_bridge_proc = subprocess.Popen(
            [
                "ssh", "-o", "StrictHostKeyChecking=no", f"root@{board_ip}",
                f"python3 -u /root/e906_rpmsg_bridge.py trace --udp-host {q_host} --udp-port {q_port} --exit-on-stdin-eof",
            ],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1,
        )
        threading.Thread(target=_drain_bridge_output, args=(g_trace_bridge_proc,), daemon=True).start()
    except Exception as e:
        print(f"Error starting trace bridge: {e}", file=sys.stderr)


def stop_board_bridge() -> None:
    """Terminates the live telemetry bridge subprocess."""
    global g_bridge_proc, g_trace_bridge_proc
    if g_trace_bridge_proc is not None:
        try:
            g_trace_bridge_proc.terminate()
            g_trace_bridge_proc.wait(timeout=1.5)
        except Exception:
            g_trace_bridge_proc.kill()
        g_trace_bridge_proc = None
    if g_bridge_proc is not None:
        try:
            g_bridge_proc.terminate()
            g_bridge_proc.wait(timeout=1.5)
        except Exception:
            try:
                g_bridge_proc.kill()
            except Exception:
                pass
        g_bridge_proc = None
