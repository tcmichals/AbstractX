#!/usr/bin/env python3
# @verifies [SPEC-TGT-01] [SPEC-TGT-02] [SPEC-TGT-03] [SPEC-TGT-04] targets/SPECIFICATION.md
# Copyright (C) 2026 Tim Michals
# SPDX-License-Identifier: GPL-3.0-or-later
"""
targets/SPECIFICATION.md against the code: the function table is complete, every target defines the
required functions, and init() and step() call the target in the written order.
Reads sources only: that a target links is checked by its build.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SPEC = (ROOT / "targets/SPECIFICATION.md").read_text()
FN = r"(?:platform_\w+|get_\w+_driver|get_\w+_port|get_target_io_processor)"

# Every target a program links for (the ESP32-P4 is a stub) and where its functions are.
TARGETS = {
    "linux": ["targets/linux"],
    "zynq7000": ["targets/zynq7000", "targets/linux"],
    "allwinner_e906": ["targets/allwinner_e906"],
    "allwinner_e902": ["targets/allwinner_e902", "targets/allwinner_e906"],
    "pico2w_rp2350": ["targets/pico2w_rp2350"],
}


def code(path: Path) -> str:
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(errors="ignore"), flags=re.S)


def table() -> dict[str, str]:
    """Function -> 'required' or 'optional', from the [SPEC-TGT-02] table."""
    body = SPEC.split("### `[SPEC-TGT-02]`")[1].split("\n### ")[0]
    out = {}
    for row in re.findall(r"^\s*\|(.+)\|\s*$", body, re.M):
        cells = [c.strip() for c in row.split("|")]
        if cells[1] in ("required", "optional"):
            out.update(dict.fromkeys(re.findall(rf"`({FN})\(\)`", cells[0]), cells[1]))
    return out


def definitions(text: str) -> set[str]:
    return set(re.findall(rf"\b({FN})\([^;{{}}]*\)\s*(?:noexcept\s*)?\{{", text))


def test_table_names_every_declared_function():
    declared = set(re.findall(rf"\b({FN})\([^;{{}}]*\)\s*noexcept\s*;", code(ROOT / "include/abstractx/hal/platform.hpp")))
    assert len(declared) > 15, declared
    assert declared == set(table()), declared ^ set(table())


def test_optional_functions_have_a_weak_default():
    src = "\n".join(code(p) for p in sorted((ROOT / "src").glob("*.cpp")))
    weak = set(re.findall(rf"__attribute__\(\(weak\)\)[^;{{}}]*?\b({FN})\(", src))
    optional = {f for f, kind in table().items() if kind == "optional"}
    assert weak == optional, weak ^ optional


def test_every_target_defines_the_required_functions():
    required = {f for f, kind in table().items() if kind == "required"}
    for name, dirs in TARGETS.items():
        have = set()
        for d in dirs:
            for p in (ROOT / d).rglob("*"):
                if p.suffix in {".cpp", ".hpp"}:
                    have |= definitions(code(p))
        assert required <= have, (name, required - have)


def test_every_target_has_a_specification():
    cmake = (ROOT / "targets/CMakeLists.txt").read_text()
    for d in set(re.findall(r"add_subdirectory\((\w+)", cmake)):
        spec = "hw/zynq7000/qmtech_zynq7020" if d == "zynq7000" else f"targets/{d}"
        assert (ROOT / spec / "SPECIFICATION.md").is_file(), d


def in_order(body: str, names: list[str]) -> None:
    at = -1
    for n in names:
        pos = body.find(n, at + 1)
        assert pos > at, f"{n} is missing or out of order"
        at = pos


def function(text: str, head: str) -> str:
    start = text.index(head)
    return text[start:text.index("\n}", start)]


def test_init_and_step_call_the_target_in_the_written_order():
    src = code(ROOT / "src/runtime.cpp")
    in_order(function(src, "bool init(const Config"),
             ["platform_init()", "platform_trace_writer(", "platform_trace_transport()", "platform_event_buffers(",
              "platform_profile_start(", "platform_bind_io_rings(", "get_target_io_processor()"])
    in_order(function(src, "uint64_t step()"),
             ["service_due_us()", "Dispatcher::process()", "get_target_io_processor().step(0)",
              "platform_poll_network()", "g_tracer.flush(", "g_tasks.erase(", "service_due_us()"])


if __name__ == "__main__":
    for fn in [v for k, v in sorted(globals().items()) if k.startswith("test_")]:
        fn()
    print("[PASS] target contract")
    sys.exit(0)
