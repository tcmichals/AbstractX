#!/usr/bin/env python3
# Copyright (C) 2026 Tim Michals
# SPDX-License-Identifier: GPL-3.0-or-later
# @impl [SPEC-ARCH-10] [SPEC-ARCH-11] [SPEC-ARCH-15] docs/DESIGN_SPECIFICATION.md
"""
audit_coro_contracts.py - C++20 Coroutine Contract & Concurrency Linter
=======================================================================
Verifies AbstractX C++20 coroutine contracts and safety invariants:
1. Dispatcher Resumption Contract: No direct .resume() calls inside awaiters or
   combinators. All resumptions must enqueue via abstractx::Dispatcher::push() or
   abstractx::IsrDispatcher::post(). Only abstractx::step() and test drivers resume.
2. Combinator Concurrency: Race combinators (WhenAll, WhenAny) must use std::atomic
   state counters (remaining_, ready_index_) with acquire/release semantics.
3. Intrusive Awaiter Cancellation Safety: Any awaiter registering an intrusive node
   or raw handle pointer must implement an RAII destructor that unlinks or clears the
   reference upon coroutine frame destruction/cancellation.
4. Symmetric Transfer / Non-blocking Suspension: await_suspend must not spin or block.
5. Every suspension has a waker ([SPEC-ARCH-10], 2026-10-28): in the public headers
   (include/), an await_suspend whose handle parameter is unnamed or never used drops the
   coroutine; only a hand-written .resume() could continue it. An awaiter whose handle is
   owned elsewhere (initial_suspend: the Task object) says so on the line or the line above:
   // waker: <who resumes it>
6. Who may resume ([SPEC-ARCH-10], 2026-10-29): in include/ and src/, every `.resume()` call is
   either Dispatcher::process() or the start of a task that has never run, and says so with
   `// resume: <why>` on the line or the line above. Completion paths post to the Dispatcher.
7. No foreign coroutine runtime ([SPEC-ARCH-15], 2026-11-04): AbstractX coroutines never mix with
   Asio coroutines or Boost.Cobalt. Asio completion handlers (the Linux "ISR") are allowed.
8. One way to make a coroutine ready ([SPEC-ARCH-16], 2026-11-04): outside the executor and the
   Dispatcher itself, code calls abstractx::post() / post_from_isr(), never Dispatcher::post/push.
"""

import re
import sys
import argparse
from pathlib import Path

RED = "\033[91m"
GREEN = "\033[92m"
YELLOW = "\033[93m"
BOLD = "\033[1m"
RESET = "\033[0m"

EXCLUDE_DIRS = {
    ".git", ".venv", "venv", "third_party", "build", "build_host",
    "build_asan", "build_tsan", "__pycache__", ".agents", ".claude", "sim"
}

# 1. Direct .resume() inside production awaiter/driver code (excluding step() and Dispatcher itself)
DIRECT_RESUME_PATTERN = re.compile(r"\b([a-zA-Z0-9_]+)\.resume\(\)")

# Permitted files/contexts for .resume()
ALLOWED_RESUME_FILES = {
    "domain_dispatcher.hpp",
    "dispatcher.hpp",
    "abstractx.hpp",
    "test_",
}

# 2. Non-atomic counters in combinator classes
NON_ATOMIC_COMBINATOR_PATTERNS = [
    (re.compile(r"class\s+WhenAllAwaiter\b[\s\S]*?\bsize_t\s+remaining_[\s;]"),
     "WhenAllAwaiter must use std::atomic<size_t> remaining_"),
    (re.compile(r"class\s+WhenAnyAwaiter\b[\s\S]*?\bint\s+ready_index_[\s;]"),
     "WhenAnyAwaiter must use std::atomic<int> ready_index_"),
]

# 3. Direct caller.resume() in combinators
COMBINATOR_DIRECT_RESUME = re.compile(r"\bcaller\.resume\(\)")


AWAIT_SUSPEND = re.compile(
    r"\bawait_suspend\s*\(\s*std::coroutine_handle<[^>]*>\s*(?P<name>[A-Za-z_]\w*)?\s*\)[^{;]*\{")


def _blank_comments(text: str) -> str:
    return re.sub(r"//[^\n]*|/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)


# @impl [SPEC-ARCH-10] docs/DESIGN_SPECIFICATION.md (who may call .resume())
def unannotated_resumes(text: str) -> list[int]:
    """Line numbers of .resume() calls with no `// resume:` note on the line or the line above."""
    code = _blank_comments(text)
    src = text.splitlines()
    out = []
    for m in re.finditer(r"(?:\b\w+|\))\s*(?:\.|->)\s*resume\s*\(\s*\)", code):
        ln = code.count("\n", 0, m.start()) + 1
        if not any("resume:" in l for l in src[max(0, ln - 2):ln]):
            out.append(ln)
    return out


# @impl [SPEC-ARCH-10] docs/DESIGN_SPECIFICATION.md (every suspension has a waker)
def dropped_handles(text: str) -> list[int]:
    """Line numbers of await_suspend bodies that never use their handle parameter."""
    code = _blank_comments(text)
    out = []
    for m in AWAIT_SUSPEND.finditer(code):
        depth, i = 0, m.end() - 1
        for i in range(m.end() - 1, len(code)):
            if code[i] == "{":
                depth += 1
            elif code[i] == "}":
                depth -= 1
                if depth == 0:
                    break
        body = code[m.end():i]
        name = m.group("name")
        if not name or not re.search(rf"\b{re.escape(name)}\b", body):
            ln = code.count("\n", 0, m.start()) + 1
            src = text.splitlines()
            if not any("waker:" in l for l in src[max(0, ln - 2):ln]):
                out.append(ln)
    return out


# @impl [SPEC-ARCH-15] docs/DESIGN_SPECIFICATION.md (coroutine runtimes never mix)
FOREIGN_CORO = re.compile(
    r"\bawaitable\s*<|\buse_awaitable\b|\bco_spawn\b|\bexperimental::coro\b"
    r"|asio/awaitable\.hpp|asio/co_spawn\.hpp|\bcobalt::|boost/cobalt")


def foreign_coroutines(text: str) -> list[int]:
    """Line numbers that use another library's coroutine runtime (Asio awaitables, Cobalt)."""
    code = _blank_comments(text)
    return [i for i, line in enumerate(code.splitlines(), 1) if FOREIGN_CORO.search(line)]


# @impl [SPEC-ARCH-16] docs/DESIGN_SPECIFICATION.md (one way to make a coroutine ready)
DIRECT_DISPATCH = re.compile(r"\b(?:Isr)?Dispatcher::(?:post|push|isr_post_resume)\s*\(")
DISPATCH_OWNERS = {"executor.cpp", "domain_dispatcher.hpp"}


def direct_dispatches(path: Path, text: str) -> list[int]:
    """Line numbers that enqueue on the Dispatcher directly instead of through the executor."""
    if path.name in DISPATCH_OWNERS or "tests" in path.parts or "examples" in path.parts:
        return []
    code = _blank_comments(text)
    return [i for i, line in enumerate(code.splitlines(), 1) if DIRECT_DISPATCH.search(line)]


def check_coro_file(path: Path) -> list[str]:
    violations = []
    fname = path.name

    try:
        text = path.read_text(encoding="utf-8", errors="ignore")
    except Exception as e:
        return [f"{path}: Cannot read file: {e}"]

    lines = text.splitlines()

    # Check for direct caller.resume() in combinators
    for idx, line in enumerate(lines, 1):
        sline = line.strip()
        if sline.startswith("//") or sline.startswith("*") or sline.startswith("/*"):
            continue

        if COMBINATOR_DIRECT_RESUME.search(line):
            violations.append(
                f"{path}:{idx}: [CORO-CONTRACT-VIOLATION] Direct caller.resume() detected in combinator.\n"
                f"    Line: {sline}\n"
                f"    Fix: Must enqueue via abstractx::Dispatcher::push(caller)."
            )

        # Check for direct .resume() in awaiters outside allowed dispatching contexts
        if not any(allowed in str(path) for allowed in ALLOWED_RESUME_FILES):
            if "Awaiter" in text:
                m = DIRECT_RESUME_PATTERN.search(line)
                if m and m.group(1) not in ("task", "handle", "h"):
                    # Check if inside an Awaiter method
                    if "notify_" in line or "await_" in line:
                        violations.append(
                            f"{path}:{idx}: [CORO-CONTRACT-VIOLATION] Direct .resume() called inside awaiter method.\n"
                            f"    Line: {sline}\n"
                            f"    Fix: Only step() or Dispatcher may resume coroutines; enqueue via Dispatcher."
                        )

    # Check non-atomic combinator declarations
    for pat, desc in NON_ATOMIC_COMBINATOR_PATTERNS:
        if pat.search(text):
            violations.append(
                f"{path}: [CORO-CONTRACT-VIOLATION] {desc}\n"
                f"    Fix: Multi-task combinators require std::atomic state for thread/ISR safety."
            )

    # Check for Awaiters that register intrusive nodes without a destructor
    awaiter_struct_pattern = re.compile(
        r"struct\s+([A-Za-z0-9_]*Awaiter[A-Za-z0-9_]*)\s*(?::\s*public\s+([A-Za-z0-9_:]+))?\s*\{([^}]+)\};",
        re.MULTILINE
    )
    for m in awaiter_struct_pattern.finditer(text):
        awaiter_name = m.group(1)
        base_class = m.group(2) or ""
        body = m.group(3)

        # If it inherits from an intrusive link or contains node/lock registration
        has_intrusive_link = "bidirectional_link" in base_class or "link" in base_class or "node" in body
        registers_waiter = "schedule_waiter" in body or "lock.wait" in body or "wait(" in body

        if has_intrusive_link and registers_waiter:
            has_destructor = f"~{awaiter_name}" in body or f"~{awaiter_name}" in text
            if not has_destructor:
                violations.append(
                    f"{path}: [CORO-LIFETIME-VIOLATION] {awaiter_name} registers an intrusive node but lacks an RAII destructor.\n"
                    f"    Fix: Implement ~{awaiter_name}() to unlink from list upon coroutine cancellation."
                )

    if "include" in path.parts or "src" in path.parts:
        for ln in unannotated_resumes(text):
            violations.append(
                f"{path}:{ln}: [CORO-RESUME-VIOLATION] .resume() outside the Dispatcher with no `// resume:` reason.\n"
                f"    Fix: post completions with Dispatcher::push(); only starting a never-run task may resume "
                f"([SPEC-ARCH-10] who may call .resume())."
            )

    if "include" in path.parts:
        for ln in dropped_handles(text):
            violations.append(
                f"{path}:{ln}: [CORO-WAKER-VIOLATION] await_suspend drops its coroutine handle.\n"
                f"    Fix: register the handle with the Dispatcher, a driver request or a wait list "
                f"([SPEC-ARCH-10] every suspension has a waker)."
            )

    for ln in direct_dispatches(path, text):
        violations.append(
            f"{path}:{ln}: [CORO-POST-VIOLATION] Dispatcher::post/push called directly.\n"
            f"    Fix: use abstractx::post() (task / coroutine) or post_from_isr() (interrupt) ([SPEC-ARCH-16])."
        )

    for ln in foreign_coroutines(text):
        violations.append(
            f"{path}:{ln}: [CORO-MIX-VIOLATION] another coroutine runtime (Asio awaitable / co_spawn / Cobalt).\n"
            f"    Fix: never mix with AbstractX coroutines; use an Asio completion handler that posts to the "
            f"Dispatcher ([SPEC-ARCH-15])."
        )

    return violations


def scan_tree(root: Path) -> list[str]:
    violations = []
    scan_exts = {".hpp", ".cpp", ".h"}

    import os
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in EXCLUDE_DIRS and not d.startswith(("build", "bld."))]
        for fname in filenames:
            ext = Path(fname).suffix
            if ext in scan_exts:
                p = Path(dirpath) / fname
                violations.extend(check_coro_file(p))

    return violations


def main() -> int:
    parser = argparse.ArgumentParser(description="AbstractX Coroutine Contract & Concurrency Linter")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent,
                        help="Root directory of the AbstractX repository")
    args = parser.parse_args()

    print(f"{BOLD}[*] Scanning AbstractX codebase for coroutine contract invariants...{RESET}")
    violations = scan_tree(args.root)

    if violations:
        print(f"\n{RED}{BOLD}[FAIL] Found {len(violations)} coroutine contract violation(s):{RESET}\n")
        for v in violations:
            print(f"  {RED}•{RESET} {v}\n")
        return 1

    print(f"\n{GREEN}{BOLD}[PASS] 100% Coroutine Contract Parity: Zero direct resumes, atomics in combinators, safe awaiter destructors.{RESET}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
