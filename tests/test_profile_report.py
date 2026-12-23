# Copyright (C) 2026 Tim Michals
# SPDX-License-Identifier: GPL-3.0-or-later
"""The text report names the hot function, a slow interrupt and a stall.
@verifies [SPEC-STUDIO-20] tools/visualizer/SPECIFICATION.md"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import profile_report as pr  # noqa: E402

HZ = 200_000_000


def capture():
    cap = pr.Capture()
    # 80 idle, 15 in the divide, 5 elsewhere
    pcs = [(0x10, pr.lp.OWNER_IDLE)] * 80 + [(0x20, pr.lp.OWNER_NONE)] * 15 + [(0x30, pr.lp.OWNER_NONE)] * 5
    for i in range(0, 100, 20):
        cap.add(pr.ev.encode_profile(pcs[i:i + 20]))
    # one interrupt every 1000 us, 28 us long; one is 5 ms late while idle spans go on
    t, spans = HZ, []
    for i in range(20):
        for k in range(6 if i == 10 else 1):
            spans.append({"start": t + HZ // 20_000, "duration": HZ // 1200, "id": 0, "kind": pr.IDLE})
            t += HZ // 1000
        spans.append({"start": t, "duration": 28 * HZ // 1_000_000, "id": 28, "kind": pr.INTERRUPT})
    cap.add(pr.ev.encode_timeline(spans, HZ, t + 1000))
    cap.add(b"not a trace packet")
    return cap


def test_report_names_the_cause():
    names = {0x10: ("idle_wfi", "a.S:1"), 0x20: ("__udivdi3", "??:0"), 0x30: ("ax::Q<int, 4u>::pop(int&)", "q.hpp:3")}
    sym = pr.lp.Symbolizer("x.elf", str(ROOT), runner=lambda batch: [names[pc] for pc in batch])
    cap = capture()
    text = pr.report(cap, sym)
    assert "20.0 % busy" in text, text
    assert "15.0 %  __udivdi3" in text and "5.0 %  ax::Q::pop" in text, text
    idle, row = sorted(pr.span_table(cap), key=lambda r: r[0])
    assert idle[0] == "idle" and pr.holes(cap) == [] and "nothing was recorded" not in text, text
    assert row[0] == "interrupt 28" and row[1] == 20, row
    assert abs(row[2] - 28) < 0.1 and abs(row[4] - 1000) < 0.1 and abs(row[5] - 6000) < 0.1, row


def test_lost_packets_are_not_a_stall():
    cap = capture()
    late = max(s["start"] for s in cap.spans) + HZ // 10   # 100 ms without any span
    cap.add(pr.ev.encode_timeline([{"start": late, "duration": 100, "id": 28, "kind": pr.INTERRUPT}], HZ, late - 50))
    row = next(r for r in pr.span_table(cap) if r[0] == "interrupt 28")
    assert row[1] == 21 and abs(row[5] - 6000) < 0.1, row
    assert len(pr.holes(cap)) == 1 and "1 times nothing was recorded, the longest 100" in pr.report(cap, None)
    assert cap.spans[-1]["start"] == late, "a span newer than its packet moved"


def test_spans_from_before_the_connection_are_dropped():
    cap = pr.Capture()
    old = {"start": HZ, "duration": 100, "id": 28, "kind": pr.INTERRUPT}
    new = dict(old, start=HZ * 9)
    cap.add(pr.ev.encode_timeline([old, new], HZ, HZ * 9 + 1000))
    assert [s["start"] for s in cap.spans] == [HZ * 9], cap.spans


def test_no_data_says_so():
    text = pr.report(pr.Capture(), None)
    assert "no profiler samples" in text and "no timeline spans" in text, text


if __name__ == "__main__":
    test_report_names_the_cause()
    test_lost_packets_are_not_a_stall()
    test_spans_from_before_the_connection_are_dropped()
    test_no_data_says_so()
    print("profile report: PASS")
