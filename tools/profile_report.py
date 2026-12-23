#!/usr/bin/env python3
# Copyright (C) 2026 Tim Michals
# SPDX-License-Identifier: GPL-3.0-or-later
# @impl [SPEC-STUDIO-20] tools/visualizer/SPECIFICATION.md
"""Where does the time go, and what stalls? A text report from AbstractX's profiler and timeline.

Start the board's bridge towards this PC, then (Studio must be closed, it uses the same port):
  python3 tools/profile_report.py --elf FIRMWARE.elf [--seconds 12] [--port 9870]
"""
import argparse
import collections
import re
import socket
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/visualizer"))
import event_streams as ev  # noqa: E402
import live_profile as lp  # noqa: E402

RESUME, INTERRUPT, IDLE = 1, 2, 3


class Capture:
    def __init__(self):
        self.profile = lp.ProfileWindow(window_s=float("inf"), maxlen=1_000_000)
        self.spans, self.cycle_hz, self.span_drops = [], 0, 0

    def add(self, packet):
        samples = ev.decode_profile(packet)
        if samples:
            self.profile.add(samples)
        spans = ev.decode_timeline(packet)
        if spans:
            # Sent within 50 ms; anything older waited on the target since before this PC listened.
            oldest = spans["cycles_now"] - spans["cycle_hz"]
            self.spans += [s for s in spans["spans"] if s["start"] >= oldest]
            self.cycle_hz, self.span_drops = spans["cycle_hz"], spans["dropped"]


def short(name):
    """A C++ name without its template and parameter lists."""
    prev = None
    while prev != name:
        prev, name = name, re.sub(r"<[^<>]*>|\([^()]*\)", "", name)
    return name.strip() or prev


HOLE_US = 1000.0


def holes(cap):
    """(start, end) in cycles where nothing at all was recorded: lost packets, or interrupts off."""
    out, end = [], None
    for s in sorted(cap.spans, key=lambda s: s["start"]):
        if end is not None and s["start"] - end > HOLE_US * cap.cycle_hz / 1e6:
            out.append((end, s["start"]))
        end = max(end or 0, s["start"] + s["duration"])
    return out


def span_table(cap):
    """Per kind and interrupt line: count, median and worst duration, median and worst start-to-start (us).
    A hole in the recording is not a gap between two starts."""
    missing = holes(cap)
    rows = collections.defaultdict(list)
    for s in cap.spans:
        rows[(s["kind"], s["id"] if s["kind"] == INTERRUPT else 0)].append((s["start"], s["duration"]))
    out = []
    for (kind, line), v in sorted(rows.items()):
        v.sort()
        us = 1e6 / cap.cycle_hz
        dur = sorted(d * us for _, d in v)
        gap = sorted((b[0] - a[0]) * us for a, b in zip(v, v[1:])
                     if not any(a[0] < h[1] and b[0] > h[0] for h in missing)) or [0.0]
        name = {RESUME: "coroutines", IDLE: "idle"}.get(kind, f"interrupt {line}")
        out.append((name, len(v), dur[len(dur) // 2], dur[-1], gap[len(gap) // 2], gap[-1]))
    return out


def report(cap, symbolizer, top=15):
    lines = []
    cap.profile.aggregate(symbolizer)
    if symbolizer:
        symbolizer.wait_idle(30)
        if symbolizer.error:
            lines.append(f"no function names: {symbolizer.error}")
    a = cap.profile.aggregate(symbolizer)
    if a["total"]:
        idle = 100.0 * a["owners"].get("idle", 0) / a["total"]
        lines.append(f"{a['total']} samples at {cap.profile.sample_hz} Hz, {cap.profile.dropped} dropped: "
                     f"{100 - idle:.1f} % busy")
        funcs = collections.Counter()
        for name, n, *_ in a["funcs"]:
            funcs[short(name)] += n
        lines += [f"  {100.0 * n / a['total']:5.1f} %  {name}" for name, n in funcs.most_common(top)]
    else:
        lines.append("no profiler samples")
    if cap.spans:
        lines.append(f"{len(cap.spans)} timeline spans, {cap.span_drops} dropped (us)")
        lines.append(f"  {'':14s} {'count':>7s} {'median':>8s} {'worst':>8s} {'every':>8s} {'longest gap':>12s}")
        lines += [f"  {n:14s} {c:7d} {m:8.1f} {w:8.1f} {e:8.1f} {g:12.1f}" for n, c, m, w, e, g in span_table(cap)]
        missing = [(b - a) * 1e6 / cap.cycle_hz for a, b in holes(cap)]
        if missing:
            lines.append(f"{len(missing)} times nothing was recorded, the longest {max(missing) / 1000:.1f} ms: "
                         "lost packets, or interrupts off")
        lines.append("An interrupt cannot be sampled: its time shows in the timeline, not in the list above it.")
    else:
        lines.append("no timeline spans")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--elf", required=True, help="the firmware that is running, with its symbols")
    ap.add_argument("--seconds", type=float, default=12.0)
    ap.add_argument("--port", type=int, default=9870)
    a = ap.parse_args()
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
    s.bind(("0.0.0.0", a.port))
    s.settimeout(0.5)
    cap, end = Capture(), time.monotonic() + a.seconds
    while time.monotonic() < end:
        try:
            cap.add(s.recv(4096))
        except TimeoutError:
            pass
    print(report(cap, lp.Symbolizer(a.elf, str(ROOT))))
    return 0 if cap.profile.packets or cap.spans else 1


if __name__ == "__main__":
    sys.exit(main())
