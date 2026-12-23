# Copyright (C) 2026 Tim Michals
# SPDX-License-Identifier: GPL-3.0-or-later
"""Raw coprocessor samples reach Studio's panels in the contract's layout.
@verifies [SPEC-STUDIO-19] tools/visualizer/SPECIFICATION.md"""
import ast
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/visualizer"))
import raw_sensor_frames as rsf  # noqa: E402

contract = rsf.contract


def tlp(tag, payload, addr=0, length=4, type_=0x10, channel=2):
    return rsf.HEADER.pack(type_, 0, tag, channel, addr, length, 7, 123) + payload.ljust(40, b"\0") + b"\1\2\3\4"


def test_imu_and_compass_samples_from_the_a7z():
    # Payload bytes captured from the Cubie A7Z on 2026-12-23, lying still
    out = rsf.to_studio(tlp(1, bytes.fromhex("fce4002aff57081cffe8fff10002")))
    head = rsf.HEADER.unpack(out[:20])
    assert len(out) == 64 and head[4] == contract.IMU_ADDR and head[1] & 1 and head[6:] == (7, 123)
    imu = contract.decode_imu_payload(out[20:60])
    assert abs(sum(v * v for v in imu["accel_g"]) ** 0.5 - 1.0) < 0.05

    out = rsf.to_studio(tlp(3, bytes.fromhex("00a6fe2d0208"), length=0))
    mag = contract.decode_mag_payload(out[20:60])
    assert mag["xyz"] == (0x00A6, 0xFE2D - 0x10000, 0x0208) and 25 < mag["field_ut"] < 70


def test_other_packets_are_unchanged():
    burst = bytes(range(1, 15))
    for f in (tlp(2, burst), tlp(1, burst, addr=0x40001000), tlp(1, burst, type_=0x0A), tlp(1, burst, channel=1),
              tlp(1, bytes(range(1, 31)), length=8), tlp(3, bytes(range(1, 15)))):
        assert rsf.to_studio(f) == f


def test_bridge_imports_every_module_it_uses():
    # The bridge's main() used `signal` without importing it and died at start.
    tree = ast.parse((ROOT / "tools/e906_rpmsg_bridge.py").read_text())
    imported = {a.name for n in ast.walk(tree) if isinstance(n, ast.Import) for a in n.names}
    used = {n.value.id for n in ast.walk(tree) if isinstance(n, ast.Attribute) and isinstance(n.value, ast.Name)}
    assert not {m for m in used if m in sys.stdlib_module_names} - imported
