#!/usr/bin/env python3
# Copyright (C) 2026 Tim Michals
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sensor TLPs as a coprocessor sends them, turned into the packets Studio's panels decode.

A coprocessor sends the bytes it read and no more: the I/O engine's IMU burst (tag 1, 14 bytes) and
inav's compass sample (tag 3, X, Y, Z big-endian). Both have target address 0. Studio's panels want
the layouts of sensor_contract.py, which repeat the values decoded. The conversion runs on the PC,
so the coprocessor does no extra work per sample.
"""
# @impl [SPEC-STUDIO-19] tools/visualizer/SPECIFICATION.md

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "applib/python/drivers"))
import sensor_contract as contract  # noqa: E402

HEADER = struct.Struct("<BBBBIHHQ")
DMA_STREAM, TELEMETRY = 0x10, 2
MAG_ADDR = 0x40003000


def to_studio(frame: bytes) -> bytes:
    """The frame in Studio's layout; any frame that is not a raw sensor sample comes back unchanged."""
    type_, flags, tag, channel, addr, length, seq, ts = HEADER.unpack(frame[:20])
    if type_ != DMA_STREAM or channel != TELEMETRY or addr != 0:
        return frame
    raw = frame[20:60]
    if tag == contract.IMU_TAG and length == 4 and not any(raw[14:]):
        payload = contract.encode_imu_payload(raw[:14])
        addr, flags = contract.IMU_ADDR, flags | 1   # bit 0: started by the data-ready edge
    elif tag == contract.MAG_TAG and not any(raw[6:]):
        x, y, z = struct.unpack(">hhh", raw[:6])
        payload = contract.encode_mag_payload(struct.pack(">hhh", x, z, y), "HMC5883L")
        addr = MAG_ADDR
    else:
        return frame
    header = HEADER.pack(type_, flags, tag, channel, addr, (len(payload) + 3) // 4, seq, ts)
    return header + payload.ljust(40, b"\0") + frame[60:]
