"""Which board host tools talk to: its address, and what answers there.

    python3 tools/board_target.py [ip]     print board, co-processor and loaded firmware

@impl [SPEC-AUDIT-13] docs/SPECTRACE.md (one board address, right board)
"""
from __future__ import annotations

import os
import subprocess
import sys
from dataclasses import dataclass

ENV = "ABSTRACTX_BOARD_IP"
# GUI fallback only; tests never use it. The A5E is on Wi-Fi (DHCP) since 2026-10-31;
# Ethernet 192.168.3.3 is now the Cubie A7A.
DEFAULT_BOARD_IP = "192.168.1.13"
EXPECTED_MODEL = "Cubie A5E"


def board_ip(default: str | None = DEFAULT_BOARD_IP) -> str | None:
    """ABSTRACTX_BOARD_IP, else `default` (pass None in tests: no board unless asked)."""
    return os.environ.get(ENV) or default


def board_model(ip: str, timeout_s: float = 10.0) -> str:
    """Device-tree model of the board at `ip`, or "" if it cannot be read."""
    try:
        out = subprocess.run(
            ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", f"root@{ip}",
             "tr -d '\\0' < /proc/device-tree/model"],
            capture_output=True, text=True, timeout=timeout_s)
    except (OSError, subprocess.TimeoutExpired):
        return ""
    return out.stdout.strip() if out.returncode == 0 else ""


@dataclass(frozen=True)
class Target:
    """What answered at an address. `core` is "" for a board this repo does not know."""
    model: str = ""       # /proc/device-tree/model, "" = no answer
    core: str = ""        # co-processor: "e906" (T527) or "e902" (A733)
    state: str = ""       # remoteproc state: running, offline, ...
    firmware: str = ""    # firmware file name set in remoteproc
    fpga: bool = False

    def __str__(self) -> str:
        if not self.model:
            return "no board answers"
        core = f"XuanTie {self.core.upper()}" if self.core else "unknown co-processor"
        return f"{self.model}, {core}, {self.firmware or 'no firmware'} ({self.state or 'no remoteproc'})"


# Model text -> co-processor. The A5E is a T527, the A7A and A7Z are A733.
CORES = {"Cubie A5E": "e906", "Cubie A7A": "e902", "Cubie A7Z": "e902"}

_DETECT_CMD = (
    "tr -d '\\0' < /proc/device-tree/model; echo; "
    "r=/sys/class/remoteproc/remoteproc0; cat $r/state 2>/dev/null || echo; "
    "cat $r/firmware 2>/dev/null || echo; "
    "if [ -e /dev/asp_fpga ] || [ -e /sys/class/fpga_manager/fpga0 ]; then echo fpga; else echo none; fi")


def detect(ip: str, timeout_s: float = 6.0) -> Target:
    """Ask the board at `ip` what it is. An empty Target if nothing answers; never a guess."""
    # @impl [SPEC-STUDIO-18] tools/visualizer/SPECIFICATION.md
    try:
        out = subprocess.run(
            ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=3", f"root@{ip}", _DETECT_CMD],
            capture_output=True, text=True, timeout=timeout_s)
    except (OSError, subprocess.TimeoutExpired):
        return Target()
    lines = [x.strip() for x in out.stdout.split("\n")]
    if out.returncode != 0 or len(lines) < 4 or not lines[0]:
        return Target()
    core = next((c for name, c in CORES.items() if name in lines[0]), "")
    return Target(lines[0], core, lines[1], lines[2], lines[3] == "fpga")


def require_a5e(ip: str) -> None:
    """Stop before changing board state unless `ip` is the Cubie A5E."""
    model = board_model(ip)
    if EXPECTED_MODEL not in model:
        raise SystemExit(f"{ip} is not the {EXPECTED_MODEL} (model: {model or 'unreadable'}); "
                         f"set {ENV} to the A5E's address")


def host_ip(board: str | None = None) -> str:
    """STUDIO_HOST_IP, else the local address this PC uses to reach the board (telemetry target)."""
    env = os.environ.get("STUDIO_HOST_IP")
    if env:
        return env
    import socket
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((board or board_ip() or DEFAULT_BOARD_IP, 9))  # no packet is sent
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


if __name__ == "__main__":
    _ip = sys.argv[1] if len(sys.argv) > 1 else board_ip()
    _t = detect(_ip)
    print(f"{_ip}: {_t}")
    sys.exit(0 if _t.core else 1)
