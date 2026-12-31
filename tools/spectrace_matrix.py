#!/usr/bin/env python3
# Copyright (C) 2026 Tim Michals
# SPDX-License-Identifier: GPL-3.0-or-later
"""
SpecTrace matrix and change review.

Ties three things together for every requirement:
  * what / why    : the requirement text in a *SPECIFICATION.md file
  * implemented by: `@impl [SPEC-*]` tags in code (with optional `@status`)
  * verified by   : skills named in the requirement's `**Verified by**:` line,
                    each a procedure in .agents/skills/<name>/SKILL.md

Modes
  --matrix            requirement -> code -> skills, with a verdict per row
  --changes           map a git diff to the requirements that govern each
                      changed hunk; flag hunks no requirement covers
  --changes --prompt  bundle the retrieved requirement text with the diff for
                      a reviewer (human or AI)

Exit codes: --require-complete fails unless every requirement is VERIFIED;
--strict fails on untraced code hunks.
"""

# @impl [SPEC-AUDIT-06] [SPEC-AUDIT-07] [SPEC-AUDIT-08] [SPEC-AUDIT-10] docs/SPECTRACE.md
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from spectrace_drift import CODE_EXTS, IGNORED_TAGS, SPEC_PATTERN, discover_all_specs  # noqa: E402

from trac_lib import ledger  # noqa: E402

TAG_RE = re.compile(r"\[(SPEC-[A-Z0-9\-]+)\]")
# Only a bullet that starts with **Verified by**: (not a mention inside prose).
VERIFIED_RE = re.compile(r"^\s*[*-]\s+\*\*Verified by\*\*\s*:\s*(.*)")
REFINES_RE = re.compile(r"^\s*[*-]\s+\*\*(?:Refines|Parent)\*\*\s*:\s*(.*)")
METHOD_RE = re.compile(r"^\s*[*-]\s+\*\*Method\*\*\s*:\s*(.*)")
STATUS_RE = re.compile(r"@status\s+([A-Za-z]+)")
HEADING_RE = re.compile(r"^#{1,3}\s")
HUNK_RE = re.compile(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")
SKILL_TOKEN_RE = re.compile(r"`([a-z0-9][a-z0-9\-]*)`")
EXCLUDED_PARTS = {"third_party", ".git", "build", "node_modules"}

VERDICTS = ("VERIFIED", "STALE", "FAILING", "IMPLEMENTED", "PARTIAL", "SPEC-ONLY", "BROKEN")

SKILL_MAP = {
    "host-tests": {"ctest:debug", "ctest:host", "ctest:plain"},
    "check-host-tests": {"ctest:debug", "ctest:host", "ctest:plain"},
    "sanitizer-gate": {"ctest:asan", "ctest:asan-ubsan"},
    "check-asan-ubsan": {"ctest:asan", "ctest:asan-ubsan"},
    "thread-sanitizer": {"ctest:tsan"},
    "check-tsan": {"ctest:tsan"},
    "cocotb-regression": {"cocotb:all"},
    "check-rtl-sim": {"cocotb:all"},
    "rtl-lint": {"rtl:lint"},
    "check-rtl-lint": {"rtl:lint"},
    "rtl-synth-check": {"rtl:synth-check"},
    "check-rtl-synth": {"rtl:synth-check"},
    "e906-build-layout": {"elf:e906", "elf:e906/release", "e906:layout"},
    "check-e906-layout": {"elf:e906", "elf:e906/release", "e906:layout"},
    "e906-disassembly-check": {"disasm:e906"},
    "check-e906-disasm": {"disasm:e906"},
    "memory-footprint": {"elf:e906", "elf:pico2w", "elf:esp32p4"},
    "measure-memory": {"elf:e906", "elf:pico2w", "elf:esp32p4"},
    "spectrace-matrix": {"spectrace:matrix"},
}


@dataclass
class Requirement:
    tag: str
    title: str
    spec: str
    line: int
    end_line: int
    body: list[str] = field(default_factory=list)
    skills: list[str] = field(default_factory=list)
    impls: list[tuple[str, int, str]] = field(default_factory=list)  # (file, line, status)
    tests: list[tuple[str, int]] = field(default_factory=list)       # (file, line)
    refines: list[str] = field(default_factory=list)                 # parent requirement tags
    children: list[str] = field(default_factory=list)                # child requirement tags
    method: str = "Test"                                             # Test, Analysis, Inspection, Demonstration
    evidence: dict = field(default_factory=dict)
    targets: list[str] = field(default_factory=list)                 # Implementation Target paths
    not_implemented: list[str] = field(default_factory=list)         # names on "Not implemented yet"

    def verdict(self, known_skills: set[str]) -> str:
        if any(s not in known_skills for s in self.skills):
            return "BROKEN"
        if not self.impls:
            return "SPEC-ONLY"
        if self.not_implemented or any(st.lower() == "partial" for _, _, st in self.impls):
            return "PARTIAL"
        if not self.skills:
            return "IMPLEMENTED"
        if not self.tests:
            return "IMPLEMENTED"  # [SPEC-AUDIT-07]: no @verifies test, never VERIFIED
        if self.evidence:
            if self.evidence.get("failing"):
                return "FAILING"
            if self.evidence.get("stale"):
                return "STALE"
            if self.evidence.get("verified"):
                return "VERIFIED"
        return "STALE"  # no evidence that counts is never VERIFIED ([SPEC-AUDIT-13])


@dataclass
class Anchor:
    line: int
    tags: list[str]
    status: str
    kind: str = "impl"  # "impl" (implements) or "verifies" (a test of the requirement)


def git(root: Path, *args: str) -> str:
    return subprocess.run(["git", *args], cwd=root, capture_output=True, text=True, check=True).stdout


def is_code(path: str) -> bool:
    p = Path(path)
    if p.name.endswith(".diagram.yaml"):  # @impl [SPEC-AUDIT-16] docs/SPECTRACE.md (drawing source = docs)
        return False
    return p.suffix in CODE_EXTS and not (set(p.parts) & EXCLUDED_PARTS)


def is_build_file(path: str) -> bool:
    """Build files can carry @impl tags for the matrix; change review stays on code files."""
    # @impl [SPEC-AUDIT-07] docs/SPECTRACE.md
    p = Path(path)
    named = p.name in {"CMakeLists.txt", "Makefile", "GNUmakefile"} or p.suffix in {".cmake", ".mk", ".xml"}
    return named and not (set(p.parts) & EXCLUDED_PARTS)


TARGET_LINE_RE = re.compile(r"^\s*\*\s*\*\*Implementation Target\*\*:\s*(.*)$")
NOT_IMPL_RE = re.compile(r"^\s*\*\s*\*\*Not implemented yet\*\*:\s*(.*)$")
BACKTICK_RE = re.compile(r"`([^`]+)`")
# Lines that forbid a call name it without promising it; language operators are not functions.
PROHIBITION_RE = re.compile(r"\b(MUST NOT|SHALL NOT|never|no|not|forbidden|prohibited|banned|instead of)\b", re.I)
NOT_FUNCTIONS = {"sizeof", "alignas", "alignof", "static_assert", "decltype", "offsetof", "noexcept"}
CALL_RE = re.compile(r"`(?:[A-Za-z_][\w]*(?:\.|::))*([A-Za-z_]\w{2,})\(")
RUNS_ON = ("host", "rtl-sim", "board", "fpga-build")
TARGET_CODE_PREFIXES = ("targets/", "apps/e906_repl_app/src/", "rtl/", "hw/")


def _is_test_path(rel: str) -> bool:
    parts = Path(rel).parts
    return "tests" in parts or Path(rel).name.startswith("test_") or "cocotb" in parts


def check_drift(root: Path, reqs: dict) -> dict:
    """Requirement -> functions it names that exist in no code file of the repo ([SPEC-AUDIT-12])."""
    # @impl [SPEC-AUDIT-12] docs/SPECTRACE.md
    code = [f for f in tracked_files(root) if is_code(f) and not _is_test_path(f)]
    corpus = "\n".join((root / f).read_text(encoding="utf-8", errors="ignore")
                       for f in code if (root / f).is_file())
    drift = {}
    for tag, r in reqs.items():
        if not r.impls and not any((root / t).exists() for t in r.targets):
            continue  # SPEC-ONLY: nothing to compare against yet
        prose = "\n".join(b for b in r.body if not (NOT_IMPL_RE.match(b) or TARGET_LINE_RE.match(b)
                                                       or VERIFIED_RE.match(b) or PROHIBITION_RE.search(b)))
        # a binding prefix (MP_QSTR_x, abstractx_x) still counts as the function existing
        missing = sorted({n for n in CALL_RE.findall(prose)
                          if n not in r.not_implemented and n not in NOT_FUNCTIONS
                          and not re.search(rf"(?<![A-Za-z0-9]){re.escape(n)}\b", corpus)})
        missing += missing_paths(root, r)
        if missing:
            drift[tag] = missing
    return drift


_PATH_TOKEN_RE = re.compile(r"`([^`\s]+)`")


def missing_paths(root: Path, r) -> list[str]:
    """Paths on a requirement's Implementation Target / Verified by lines that do not exist, from
    the repo root or the spec's folder ([SPEC-AUDIT-12], review G-16). '(was ...)' is history."""
    # @impl [SPEC-AUDIT-12] docs/SPECTRACE.md
    base = (root / r.spec).parent
    out = []
    for line in r.body:
        if not (TARGET_LINE_RE.match(line) or VERIFIED_RE.match(line)):
            continue
        for tok in _PATH_TOKEN_RE.findall(re.sub(r"\(was [^)]*\)", "", line)):
            path = tok.split("::")[0].split("#")[0]
            if ("/" not in path or not re.search(r"\.\w+$|/$", path)
                    or any(c in path for c in "*<>{}$")):
                continue  # not a concrete repository path (a glob, a placeholder, a skill name)
            if path in r.not_implemented:
                continue  # planned: listed on the 'Not implemented yet' line (2026-11-13)
            if not (root / path).exists() and not (base / path).exists() and f"path {path}" not in out:
                out.append(f"path {path}")
    return out


def unknown_tags(root: Path, reqs: dict) -> dict[str, list[str]]:
    """@impl / @verifies tags naming a requirement no specification defines -> 'file:line' ([SPEC-AUDIT-12])."""
    # @impl [SPEC-AUDIT-12] docs/SPECTRACE.md
    out: dict[str, list[str]] = {}
    for rel, anchors in sorted(scan_anchors(root, tracked_files(root)).items()):
        for a in anchors:
            for tag in a.tags:
                if tag not in reqs:
                    out.setdefault(tag, []).append(f"{rel}:{a.line}")
    return out


# Directories in which every source file names its requirement; add one when it is clean.
TAGGED_DIRS = ("targets/",)
COMMENT_RE = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


def has_code(path: Path) -> bool:
    """False for a C/C++ file that holds only comments and preprocessor lines."""
    if path.name == "idf_component.yml":  # ESP-IDF package manifest: name and version only
        return False
    if path.suffix not in {".c", ".cc", ".cpp", ".h", ".hpp"}:
        return True
    text = COMMENT_RE.sub("", path.read_text(encoding="utf-8", errors="ignore"))
    if any(re.match(r"\s*#\s*define\s+\w+\S*\s+\S", ln) for ln in text.splitlines()):
        return True
    return any(ln.strip() and not ln.lstrip().startswith("#") for ln in text.splitlines())


def check_untagged(root: Path) -> list[str]:
    """Source files under TAGGED_DIRS that name no requirement (@impl or @verifies)."""
    # @impl [SPEC-AUDIT-21] docs/SPECTRACE.md
    files = [f for f in tracked_files(root) if f.startswith(TAGGED_DIRS) and is_code(f) and (root / f).is_file()]
    tagged = scan_anchors(root, files)
    return sorted(f for f in files if f not in tagged and has_code(root / f))


LINK_RE = re.compile(r"\]\(<?([^)\s>]+)")


def _heading_anchors(text: str) -> set[str]:
    """GitHub-style heading slugs plus explicit HTML <a id=...> / <a name=...> anchors."""
    body = re.sub(r"```.*?```", "", text, flags=re.S)
    anchors: set[str] = set()
    for m in re.finditer(r"""<a\s+[^>]*\b(?:id|name)=["']([^"']+)["']""", body, flags=re.I):
        anchors.add(m.group(1).strip().lower())
    seen: dict[str, int] = {}
    for line in body.splitlines():
        hm = re.match(r"^#{1,6}\s+(.*?)\s*#*$", line)
        if not hm:
            continue
        title = hm.group(1)
        title = re.sub(r"!\[[^\]]*\]\([^)]*\)", "", title)
        title = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", title)
        title = re.sub(r"<[^>]+>", "", title)
        title = title.replace("`", "").strip().lower()
        slug = re.sub(r"[^\w\s-]", "", title, flags=re.U)
        slug = slug.replace(" ", "-")
        if not slug:
            continue
        if slug in seen:
            seen[slug] += 1
            anchors.add(f"{slug}-{seen[slug]}")
        else:
            seen[slug] = 0
            anchors.add(slug)
    return anchors


def check_links(root: Path) -> tuple[list[str], list[str]]:
    """Broken relative links and #anchors in Markdown/HTML, and docs unreachable from README.md."""
    # @impl [SPEC-AUDIT-22] docs/SPECTRACE.md
    modules = [ln.split()[-1] for ln in git(root, "ls-files", "-s").splitlines() if ln.startswith("160000 ")]
    docs = [f for f in tracked_files(root) if f.endswith(".md") and (root / f).is_file()
            and not f.startswith((".agents/", ".claude/", ".github/", "third_party/"))]
    links: dict[str, set[str]] = {}
    anchor_cache: dict[str, set[str]] = {}
    broken = []

    def anchors_of(path_rel: str) -> set[str]:
        if path_rel not in anchor_cache:
            p = root / path_rel
            anchor_cache[path_rel] = _heading_anchors(p.read_text(encoding="utf-8", errors="ignore")) if p.is_file() else set()
        return anchor_cache[path_rel]

    for rel in docs:
        text = (root / rel).read_text(encoding="utf-8", errors="ignore")
        text = re.sub(r"`[^`\n]*`", "x", re.sub(r"```.*?```", "", text, flags=re.S))
        past = os.path.basename(rel) == "engineering_log.md"  # a log may name what is gone
        all_links = LINK_RE.findall(text) + re.findall(r"""href=["'](#[^"']+)["']""", text, flags=re.I)
        for link in all_links:
            if re.match(r"(https?:|mailto:)", link):
                continue
            path_part, _, frag = link.partition("#")
            frag = frag.strip().lower()
            if not path_part:
                if not past and frag and frag not in anchors_of(rel):
                    broken.append(f"{rel}: {link}")
                continue
            target = os.path.normpath(os.path.join(os.path.dirname(rel), path_part))
            if target.startswith(tuple(modules)):  # a submodule may not be checked out
                continue
            target_path = root / target
            if not past and (link.startswith("file:") or not target_path.exists()):
                broken.append(f"{rel}: {link}")
            elif not past and frag and target.endswith(".md") and target_path.is_file():
                if frag not in anchors_of(target):
                    broken.append(f"{rel}: {link}")
            links.setdefault(rel, set()).add(target)
    seen, todo = {"README.md"}, ["README.md"]
    while todo:
        for nxt in links.get(todo.pop(), set()) & set(docs) - seen:
            seen.add(nxt)
            todo.append(nxt)
    return sorted(broken), sorted(set(docs) - seen - {"CLAUDE.md"})


def duplicate_requirements(root: Path) -> dict[str, list[str]]:
    """Requirement IDs that more than one heading defines."""
    # @impl [SPEC-AUDIT-21] docs/SPECTRACE.md
    where: dict[str, list[str]] = {}
    for spec in discover_all_specs(root):
        if not spec.exists():
            continue
        rel = str(spec.relative_to(root))
        for n, raw in enumerate(spec.read_text(encoding="utf-8", errors="ignore").splitlines(), 1):
            m = SPEC_PATTERN.match(raw.strip())
            if m and m.group(1) not in IGNORED_TAGS:
                where.setdefault(m.group(1), []).append(f"{rel}:{n}")
    return {tag: w for tag, w in where.items() if len(w) > 1}


def _cocotb_registered(text: str) -> set[str]:
    """cocotb modules ctest runs: arguments of add_cocotb_test() calls, when the macro registers
    an add_test ([SPEC-AUDIT-12], review G-11). A name in a comment or a custom target is not run."""
    # @impl [SPEC-AUDIT-12] docs/SPECTRACE.md
    code = "\n".join(ln.split("#", 1)[0] for ln in text.splitlines())
    m = re.search(r"macro\(\s*add_cocotb_test\b.*?endmacro", code, re.S)
    if not m or "add_test(" not in m.group(0):
        return set()
    return set(re.findall(r"^\s*add_cocotb_test\(\s*\S+\s+\S+\s+(\w+)", code, re.M))


def check_tests(root: Path) -> list[str]:
    """Test files that ctest never runs ([SPEC-AUDIT-12])."""
    # @impl [SPEC-AUDIT-12] docs/SPECTRACE.md
    problems = []
    listed = git(root, "ls-files", "tests", "sim") if (root / ".git").exists() else ""
    tracked = set(listed.splitlines()) if listed else None  # None: not a git checkout, check all
    for cmake, patterns in ((root / "tests" / "CMakeLists.txt", ("tests/**/test_*.py", "tests/test_*.cpp")),
                            (root / "sim" / "CMakeLists.txt", ("sim/cocotb/test_*_cocotb.py",))):
        text = cmake.read_text(encoding="utf-8") if cmake.exists() else ""
        excluded = set(re.findall(r"#\s*not-in-ctest:\s*(\S+)", text))
        cocotb_run = _cocotb_registered(text) if cmake.parent.name == "sim" else set()
        for pattern in patterns:
            for f in sorted(root.glob(pattern)):
                rel = str(f.relative_to(root))
                if rel in excluded or (tracked is not None and rel not in tracked):
                    continue  # untracked work in progress is not part of the repository
                if "cocotb" in f.parts:
                    if f.stem not in cocotb_run:
                        problems.append(f"{rel}: not run by ctest (an add_cocotb_test(...) call in "
                                        f"{cmake.relative_to(root)} whose macro registers add_test, "
                                        f"or '# not-in-ctest: {rel} <reason>')")
                    continue
                key = f.name
                if not re.search(rf"\b{re.escape(key)}\b", text):
                    problems.append(f"{rel}: not run by ctest (register it in {cmake.relative_to(root)} "
                                    f"or add '# not-in-ctest: {rel} <reason>')")
    return problems


# Names an @impl tag stands for: the enclosing function when the tag is inside a body,
# else the names defined on the next lines ([SPEC-AUDIT-15]).
_C_DEF_RE = re.compile(r"^[A-Za-z_][^;]*?\b(\w+)\s*\([^;]*$")
# An indented definition (a class member): the same shape after leading whitespace (2026-11-04).
_C_DEF_IND_RE = re.compile(r"^(\s*)[A-Za-z_][^;=]*?\b(\w+)\s*\([^;]*$")
_PY_DEF_RE = re.compile(r"^\s*(?:async\s+)?(?:def|class)\s+(\w+)")
_NAME_SKIP = {"if", "for", "while", "switch", "return", "sizeof", "static_cast", "reinterpret_cast",
              "const_cast", "__attribute__", "section", "main", "defined", "extern"}


def _impl_names(lines: list[str], idx: int, python: bool) -> set[str]:
    line = lines[idx]
    names: set[str] = set()
    if line[:1].isspace():
        indent = len(line) - len(line.lstrip())
        if not python:
            # @impl [SPEC-AUDIT-15] docs/SPECTRACE.md (an indented tag above a member names that member)
            for nxt in lines[idx + 1:idx + 5]:
                st = nxt.strip()
                if not st or st.startswith(("//", "*", "/*")):
                    continue
                m = _C_DEF_IND_RE.match(nxt)
                if m and len(m.group(1)) == indent and m.group(2) not in _NAME_SKIP:
                    names.add(m.group(2))
                    return names
                break
        for j in range(idx - 1, -1, -1):
            cand = lines[j]
            if python:
                m = _PY_DEF_RE.match(cand)
                if m and len(cand) - len(cand.lstrip()) < indent:
                    names.add(m.group(1))
                    break
            else:
                m = _C_DEF_IND_RE.match(cand)
                if m and len(m.group(1)) < indent and m.group(2) not in _NAME_SKIP:
                    names.add(m.group(2))
                    break
    else:
        for nxt in lines[idx + 1:idx + 5]:
            st = nxt.strip()
            if st.startswith(("//", "*", "/*", "#")) and not st.startswith(("#define", "#include")):
                continue
            if python:
                m = _PY_DEF_RE.match(nxt) or re.match(r"^([A-Z_][A-Z0-9_]+)\s*=", nxt)
                if m:
                    names.add(m.group(1))
                continue
            if not nxt.rstrip().endswith(";"):
                names.update(re.findall(r"(\w+)\s*\(", nxt))
            names.update(re.findall(r"\b(s_\w+|g_\w+|k[A-Z]\w+)\b", nxt))
            names.update(re.findall(r"^\s*(?:class|struct)\s+(\w+)", nxt))
    return {n for n in names if n not in _NAME_SKIP and len(n) > 2}


def check_verifies(root: Path) -> list[str]:
    """Tests that claim @verifies [SPEC-X] but name nothing tagged @impl [SPEC-X] ([SPEC-AUDIT-15])."""
    # @impl [SPEC-AUDIT-15] docs/SPECTRACE.md
    files = [f for f in tracked_files(root) if is_code(f) and (root / f).is_file()]
    anchors = scan_anchors(root, files)
    impl_names: dict[str, set[str]] = {}
    texts: dict[str, str] = {}
    for rel, found in anchors.items():
        text = (root / rel).read_text(encoding="utf-8", errors="ignore")
        texts[rel] = text
        if _is_test_path(rel):
            continue
        lines = text.splitlines()
        for a in found:
            if a.kind != "impl":
                continue
            names = _impl_names(lines, a.line - 1, rel.endswith(".py"))
            for tag in a.tags:
                impl_names.setdefault(tag, set()).update(names)
    problems = []
    for rel, found in anchors.items():
        if not _is_test_path(rel) and not any(a.kind == "verifies" for a in found):
            continue
        text = texts[rel]
        for a in found:
            if a.kind != "verifies":
                continue
            for tag in a.tags:
                names = impl_names.get(tag)
                if not names:
                    continue  # no @impl site defines a name: nothing to compare
                if not any(re.search(rf"(?<![A-Za-z0-9_]){re.escape(n)}(?![A-Za-z0-9_])", text) for n in names):
                    shown = ", ".join(sorted(names)[:6]) + (" ..." if len(names) > 6 else "")
                    problems.append(f"{rel}:{a.line}: claims {tag} but names none of its @impl sites ({shown})")
    return problems


def skill_runs_on(root: Path) -> dict[str, str]:
    return {name: front_matter(p).get("runs_on", "") for name, p in load_skills(root).items()}


def check_placement(root: Path, reqs: dict) -> dict:
    """Requirements on target code whose skills all run on the host ([SPEC-AUDIT-13])."""
    # @impl [SPEC-AUDIT-13] docs/SPECTRACE.md
    runs_on = skill_runs_on(root)
    out = {}
    for tag, r in reqs.items():
        target_files = [f for f, _, _ in r.impls if f.startswith(TARGET_CODE_PREFIXES)]
        if target_files and r.skills and all(runs_on.get(s) == "host" for s in r.skills):
            out[tag] = sorted(set(target_files))[:3]
    return out


def load_skills(root: Path) -> dict[str, Path]:
    # @impl [SPEC-AUDIT-11] docs/SPECTRACE.md
    base = root / ".agents" / "skills"
    skills = {p.stem: p for p in sorted(base.glob("*.md"))}
    skills.update({p.parent.name: p for p in sorted(base.glob("*/SKILL.md"))})
    return skills


def front_matter(path: Path) -> dict[str, str]:
    """Skill front matter. Agent tools parse it as YAML, so a YAML error is reported."""
    text = path.read_text(encoding="utf-8", errors="ignore")
    if not text.startswith("---"):
        return {}
    block = text.split("---", 2)[1]
    try:
        import yaml
    except ImportError:
        yaml = None
    if yaml is not None:
        try:
            data = yaml.safe_load(block)
        except yaml.YAMLError as err:
            return {"yaml-error": str(err).splitlines()[0]}
        return {str(k): str(v) for k, v in data.items()} if isinstance(data, dict) else {}
    fields: dict[str, str] = {}
    for line in block.splitlines():
        key, sep, val = line.partition(":")
        if sep and not line.startswith((" ", "\t")):
            fields[key.strip()] = val.strip().strip('"')
    return fields


def check_skills(root: Path) -> list[str]:
    """Problems that stop an agent tool from seeing the shared skills and rules."""
    # @impl [SPEC-AUDIT-11] docs/SPECTRACE.md
    base = root / ".agents" / "skills"
    problems = [f"{p.relative_to(root)}: loose skill file, move it to {p.stem}/SKILL.md"
                for p in sorted(base.glob("*.md"))]
    if base.is_dir():
        for entry in sorted(base.iterdir()):
            if entry.is_symlink() and not entry.exists():
                problems.append(f"{entry.relative_to(root)}: broken symlink")
    for p in sorted(base.glob("*/SKILL.md")):
        fm, rel = front_matter(p), p.relative_to(root)
        if "yaml-error" in fm:
            problems.append(f"{rel}: front matter is not valid YAML ({fm['yaml-error']})")
            continue
        if not fm.get("description"):
            problems.append(f"{rel}: no 'description' in front matter")
        # @impl [SPEC-AUDIT-13] docs/SPECTRACE.md
        if fm.get("runs_on") not in RUNS_ON:
            problems.append(f"{rel}: runs_on '{fm.get('runs_on')}' is not one of {', '.join(RUNS_ON)}")
        if fm.get("name") != p.parent.name:
            problems.append(f"{rel}: name '{fm.get('name')}' differs from folder '{p.parent.name}'")
    link = root / ".claude" / "skills"
    if not (link.is_symlink() and link.resolve() == base.resolve()):
        problems.append(".claude/skills: must be a symlink to ../.agents/skills (Claude Code)")
    claude_md = root / "CLAUDE.md"
    imports = claude_md.read_text(encoding="utf-8").split() if claude_md.exists() else []
    for rule in sorted((root / ".agents" / "rules").glob("*.md")):
        if f"@{rule.relative_to(root)}" not in imports:
            problems.append(f"{rule.relative_to(root)}: not imported by CLAUDE.md")
    # @impl [SPEC-AUDIT-06] docs/SPECTRACE.md (a Verified by line naming a missing skill is BROKEN)
    known = set(load_skills(root))
    for tag, r in sorted(parse_requirements(root).items()):
        unknown = [sk for sk in r.skills if sk not in known]
        if unknown:
            problems.append(f"{tag} ({r.spec}:{r.line}): Verified by names unknown skill(s) "
                            f"{', '.join(unknown)} (BROKEN)")
    return problems


def parse_requirements(root: Path) -> dict[str, Requirement]:
    reqs: dict[str, Requirement] = {}
    for spec in discover_all_specs(root):
        if not spec.exists():
            continue
        rel = str(spec.relative_to(root))
        lines = spec.read_text(encoding="utf-8", errors="ignore").splitlines()
        current: Requirement | None = None
        for idx, raw in enumerate(lines, 1):
            m = SPEC_PATTERN.match(raw.strip())
            if m or (current and HEADING_RE.match(raw)):
                if current:
                    current.end_line = idx - 1
                    current = None
            if m and m.group(1) not in IGNORED_TAGS:
                current = Requirement(m.group(1), m.group(2).strip(), rel, idx, len(lines))
                reqs[current.tag] = current
            if current:
                current.body.append(raw)
                v = VERIFIED_RE.match(raw)
                if v:
                    # The bullet continues on indented lines (wrapped text); a skill or a note's
                    # closing ")" can be on any of them (2026-11-05: only line 1 was read, so a
                    # note opened on line 1 leaked a test name in as a "skill" and a skill after
                    # the wrap was lost).
                    text = v.group(1)
                    for nxt in lines[idx:]:
                        if not nxt.strip() or not nxt[:1].isspace() or re.match(r"^\s*[*-]\s", nxt):
                            break
                        text += " " + nxt.strip()
                    # Parenthesised notes are evidence detail, not skill names.
                    names = SKILL_TOKEN_RE.findall(re.sub(r"\([^)]*\)", "", text))
                    current.skills += [s for s in names if s not in current.skills]
                ref = REFINES_RE.match(raw)
                if ref:
                    parents = [p for p in TAG_RE.findall(ref.group(1)) if p not in IGNORED_TAGS]
                    current.refines += [p for p in parents if p not in current.refines]
                # @impl [SPEC-AUDIT-12] docs/SPECTRACE.md
                tgt = TARGET_LINE_RE.match(raw)
                if tgt:
                    current.targets += BACKTICK_RE.findall(tgt.group(1))
                ni = NOT_IMPL_RE.match(raw)
                if ni:
                    current.not_implemented += [n.rstrip("()") for n in BACKTICK_RE.findall(ni.group(1))]
                meth = METHOD_RE.match(raw)
                if meth:
                    m_val = meth.group(1).strip().strip("`* ")
                    if m_val:
                        current.method = m_val

    # Link child requirements to parents
    for tag, r in reqs.items():
        for p in r.refines:
            if p in reqs and tag not in reqs[p].children:
                reqs[p].children.append(tag)
    return reqs


def scan_anchors(root: Path, files: list[str]) -> dict[str, list[Anchor]]:
    """@impl / @verifies tag lines per file, with the @status that follows within 3 lines.

    `@verifies [SPEC-*]` marks a test: it governs changes for review but does
    not count as an implementation in the matrix.
    """
    anchors: dict[str, list[Anchor]] = {}
    for rel in files:
        path = root / rel
        if not (is_code(rel) or is_build_file(rel)) or not path.is_file():
            continue
        found = anchors_in_lines(path.read_text(encoding="utf-8", errors="ignore").splitlines())
        if found:
            anchors[rel] = found
    return anchors


def anchors_in_lines(lines: list[str]) -> list[Anchor]:
    """The @impl / @verifies anchors of one file's lines (scan_anchors per file)."""
    found = []
    for i, raw in enumerate(lines):
        if "@impl" in raw:
            kind = "impl"
        elif "@verifies" in raw:
            kind = "verifies"
        else:
            continue
        tags = [t for t in TAG_RE.findall(raw) if t not in IGNORED_TAGS]
        if not tags:
            continue
        status = "Complete"
        for nxt in lines[i + 1:i + 4]:
            s = STATUS_RE.search(nxt)
            if s:
                status = s.group(1)
                break
        found.append(Anchor(i + 1, tags, status, kind))
    return found


def spec_sections(lines: list[str]) -> list[tuple[str, int, int]]:
    """(tag, first line, last line) of each requirement section, as parse_requirements cuts them."""
    out: list[tuple[str, int, int]] = []
    current: list | None = None
    for idx, raw in enumerate(lines, 1):
        m = SPEC_PATTERN.match(raw.strip())
        if m or (current and HEADING_RE.match(raw)):
            if current:
                current[2] = idx - 1
                out.append(tuple(current))
                current = None
        if m and m.group(1) not in IGNORED_TAGS:
            current = [m.group(1), idx, len(lines)]
    if current:
        out.append(tuple(current))
    return out


def tracked_files(root: Path) -> list[str]:
    files = git(root, "ls-files").splitlines()
    files += git(root, "ls-files", "--others", "--exclude-standard").splitlines()
    return files


def evaluate_evidence(root: Path, reqs: dict[str, Requirement], records: list[dict]) -> None:
    if not records:
        return
    runs_on = skill_runs_on(root)

    latest_by_check: dict[str, dict] = {}
    for r in records:
        latest_by_check[r["check"]] = r

    latest_by_tag: dict[str, dict] = {}
    for r in records:
        for tag in r.get("requirements", []):
            latest_by_tag[tag] = r

    dirty_files = set()
    try:
        status_out = git(root, "status", "--porcelain", "--untracked-files=no")
        for line in status_out.splitlines():
            if len(line) > 3:
                dirty_files.add(line[3:].strip())
    except Exception:
        pass

    changed_cache: dict[str, set[str]] = {}

    def get_changed_since(commit: str) -> set[str]:
        if not commit or commit == "unknown":
            return set()
        if commit in changed_cache:
            return changed_cache[commit]
        try:
            out = git(root, "diff", "--name-only", commit, "HEAD")
            res = set(out.splitlines())
        except Exception:
            res = set()
        changed_cache[commit] = res
        return res

    for tag, r in reqs.items():
        if not r.skills or not r.impls:
            continue
        governed_files = {r.spec} | {f for f, _, _ in r.impls}
        failing = False
        stale = False
        skills_tested = 0

        for sk in r.skills:
            candidate = None
            if tag in latest_by_tag:
                candidate = latest_by_tag[tag]
            else:
                checks = SKILL_MAP.get(sk, {sk})
                matching = [latest_by_check[c] for c in checks if c in latest_by_check]
                if matching:
                    candidate = max(matching, key=lambda x: x.get("time", ""))

            # @impl [SPEC-AUDIT-13] docs/SPECTRACE.md
            if candidate is not None and runs_on.get(sk) == "board" and candidate.get("source") != "board":
                candidate = None  # board behaviour is not shown by a host run
            if candidate is None:
                stale = True
            else:
                skills_tested += 1
                if candidate.get("result") == "fail":
                    failing = True
                elif candidate.get("result") == "pass":
                    cmt = candidate.get("commit", "")
                    # @impl [SPEC-AUDIT-07] docs/SPECTRACE.md (a real commit, a clean tree)
                    if not re.fullmatch(r"[0-9a-f]{7,40}", str(cmt)) or candidate.get("dirty"):
                        stale = True
                        continue
                    changed = get_changed_since(cmt)
                    if any(gf in changed or gf in dirty_files for gf in governed_files):
                        stale = True
                else:
                    stale = True

        if failing:
            r.evidence = {"failing": True}
        elif stale:
            r.evidence = {"stale": True}
        else:
            r.evidence = {"verified": True}


def build_matrix(root: Path) -> tuple[dict[str, Requirement], dict[str, Path], dict[str, list[Anchor]]]:
    reqs = parse_requirements(root)
    skills = load_skills(root)
    anchors = scan_anchors(root, tracked_files(root))
    for rel, items in anchors.items():
        for a in items:
            if a.kind == "impl":
                for tag in a.tags:
                    if tag in reqs:
                        reqs[tag].impls.append((rel, a.line, a.status))
            elif a.kind == "verifies":
                for tag in a.tags:
                    if tag in reqs:
                        reqs[tag].tests.append((rel, a.line))
    try:
        records = ledger.read_all(root)
    except Exception:
        records = []
    evaluate_evidence(root, reqs, records)
    return reqs, skills, anchors


def print_matrix(reqs: dict[str, Requirement], skills: dict[str, Path], write: Path | None) -> int:
    known = set(skills)
    counts = {v: 0 for v in VERDICTS}
    rows = []
    for tag in sorted(reqs):
        r = reqs[tag]
        v = r.verdict(known)
        counts[v] += 1
        impl = ", ".join(sorted({f for f, _, _ in r.impls})) or "-"
        sk = ", ".join(r.skills) or "-"
        rows.append((v, r, impl, sk))
    total = len(reqs)
    verified = counts["VERIFIED"]
    print("=" * 78)
    print("SpecTrace matrix: requirement -> implemented by -> verified by")
    print("=" * 78)
    print(f"Requirements : {total}   skills: {len(skills)}")
    for v in VERDICTS:
        print(f"  {v:<12}: {counts[v]}")
    pct = 100.0 * verified / total if total else 0.0
    print(f"Complete (implemented AND verified): {verified}/{total} = {pct:.1f}%")
    for v, r, _, sk in rows:
        if v == "BROKEN":
            missing = [s for s in r.skills if s not in known]
            print(f"  BROKEN {r.tag}: unknown skill(s) {missing} ({r.spec}:{r.line})")
    if write:
        out = ["# SpecTrace Traceability Matrix", "",
               "Generated by `python3 tools/spectrace_matrix.py --matrix --write` — do not edit by hand.", "",
               f"**Complete (implemented and verified): {verified}/{total} ({pct:.1f}%)** · "
               + " · ".join(f"{v}: {counts[v]}" for v in VERDICTS), "",
               "| Requirement | Title | Method | Spec | Implemented by | Verified by (skills) | Verdict |",
               "| :--- | :--- | :--- | :--- | :--- | :--- | :--- |"]
        for v, r, impl, sk in rows:
            title = r.title.replace("|", "\\|")
            if r.refines:
                title += f" *(refines {', '.join(f'`{p}`' for p in r.refines)})*"
            out.append(f"| `{r.tag}` | {title} | {r.method} | `{r.spec}:{r.line}` | {impl} | {sk} | {v} |")
        write.parent.mkdir(parents=True, exist_ok=True)
        write.write_text("\n".join(out) + "\n", encoding="utf-8")
        print(f"Wrote {write}")
    return 0 if verified == total else 1


def generate_mermaid_graph(reqs: dict[str, Requirement], skills: dict[str, Path], root_tag: str | None = None) -> str:
    known = set(skills)
    lines = ["```mermaid", "graph TD"]
    lines.append("    %% SpecTrace Mermaid Traceability DAG")
    lines.append("    classDef verified fill:#14532d,stroke:#22c55e,color:#ffffff,stroke-width:2px;")
    lines.append("    classDef implemented fill:#1e3a8a,stroke:#3b82f6,color:#ffffff,stroke-width:2px;")
    lines.append("    classDef stale fill:#713f12,stroke:#eab308,color:#ffffff,stroke-width:2px;")
    lines.append("    classDef failing fill:#7f1d1d,stroke:#ef4444,color:#ffffff,stroke-width:2px;")
    lines.append("    classDef speconly fill:#334155,stroke:#64748b,color:#ffffff,stroke-dasharray: 5 5;")
    lines.append("    classDef code fill:#0f172a,stroke:#94a3b8,color:#e2e8f0;")
    lines.append("    classDef test fill:#312e81,stroke:#a5b4fc,color:#ffffff;")

    def safe_id(tag: str) -> str:
        return tag.replace("-", "_").replace(".", "_")

    def class_for_verdict(v: str) -> str:
        return {
            "VERIFIED": "verified",
            "STALE": "stale",
            "FAILING": "failing",
            "IMPLEMENTED": "implemented",
            "PARTIAL": "stale",
            "SPEC-ONLY": "speconly",
            "BROKEN": "failing",
        }.get(v, "speconly")

    target_tag = root_tag.strip() if root_tag else None
    if target_tag:
        if target_tag not in reqs:
            return f"%% Requirement {target_tag} not found"
        selected_tags = {target_tag}
        r = reqs[target_tag]
        selected_tags.update(r.refines)
        selected_tags.update(r.children)
    else:
        selected_tags = set(reqs.keys())

    # Requirement nodes
    for tag in sorted(selected_tags):
        if tag not in reqs:
            continue
        r = reqs[tag]
        v = r.verdict(known)
        cls = class_for_verdict(v)
        title = r.title.replace('"', "'").replace("[", "(").replace("]", ")")
        node_id = safe_id(tag)
        lines.append(f'    {node_id}["[{tag}]<br/>{title}<br/><i>Method: {r.method} | {v}</i>"]:::{cls}')

    # Derivation edges (parent --> child)
    for tag in sorted(selected_tags):
        if tag not in reqs:
            continue
        r = reqs[tag]
        for parent in r.refines:
            if parent in selected_tags:
                lines.append(f'    {safe_id(parent)} --> {safe_id(tag)}')

    # Code and test edges
    if target_tag or len(selected_tags) <= 12:
        for tag in sorted(selected_tags):
            if tag not in reqs:
                continue
            r = reqs[tag]
            node_id = safe_id(tag)
            for f, line, _ in r.impls:
                f_name = Path(f).name
                stem = safe_id(Path(f).stem)
                impl_id = f"impl_{safe_id(tag)}_{stem}_{line}"
                lines.append(f'    {impl_id}["@impl {f_name}:{line}"]:::code')
                lines.append(f'    {node_id} --> {impl_id}')
            for f, line in r.tests:
                f_name = Path(f).name
                stem = safe_id(Path(f).stem)
                test_id = f"test_{safe_id(tag)}_{stem}_{line}"
                lines.append(f'    {test_id}["@verifies {f_name}:{line}"]:::test')
                lines.append(f'    {test_id} -.-> {node_id}')

    lines.append("```")
    return "\n".join(lines)


def export_reqif(reqs: dict[str, Requirement], skills: dict[str, Path], output_path: Path) -> None:
    """Exports requirements, derivation hierarchy, and implementation anchors as OMG ReqIF XML."""
    now_iso = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    known_skills = set(skills)

    reqif = ET.Element("REQ-IF", {
        "xmlns": "http://www.omg.org/spec/ReqIF/20110401/reqif.xsd",
        "xmlns:xsi": "http://www.w3.org/2001/XMLSchema-instance",
        "xsi:schemaLocation": "http://www.omg.org/spec/ReqIF/20110401/reqif.xsd reqif.xsd",
    })

    # Header
    header_top = ET.SubElement(reqif, "THE-HEADER")
    header = ET.SubElement(header_top, "REQ-IF-HEADER", {"IDENTIFIER": "REQIF-HEADER-ABSTRACTX"})
    ET.SubElement(header, "COMMENT").text = "Generated by AbstractX SpecTrace"
    ET.SubElement(header, "CREATION-TIME").text = now_iso
    ET.SubElement(header, "REQ-IF-TOOL-ID").text = "AbstractX SpecTrace"
    ET.SubElement(header, "REQ-IF-VERSION").text = "1.0"
    ET.SubElement(header, "SOURCE-TOOL-ID").text = "AbstractX"
    ET.SubElement(header, "TITLE").text = "AbstractX Requirements Specification"

    # Core Content
    core_top = ET.SubElement(reqif, "CORE-CONTENT")
    content = ET.SubElement(core_top, "REQ-IF-CONTENT")

    # Datatypes
    datatypes = ET.SubElement(content, "DATATYPES")
    ET.SubElement(datatypes, "DATATYPE-DEFINITION-STRING", {
        "IDENTIFIER": "DT-String",
        "LONG-NAME": "String",
        "MAX-LENGTH": "32768",
    })

    # Spec Types
    spec_types = ET.SubElement(content, "SPEC-TYPES")
    sot = ET.SubElement(spec_types, "SPEC-OBJECT-TYPE", {
        "IDENTIFIER": "SOT-Requirement",
        "LONG-NAME": "Requirement",
    })
    sot_attrs = ET.SubElement(sot, "SPEC-ATTRIBUTES")
    for attr_id, attr_name in [
        ("AD-ReqId", "ReqIF.ForeignID"),
        ("AD-Name", "ReqIF.Name"),
        ("AD-Text", "ReqIF.Text"),
        ("AD-Method", "VerificationMethod"),
        ("AD-SpecFile", "SpecFile"),
        ("AD-Verdict", "Verdict"),
        ("AD-Impls", "Implementations"),
    ]:
        ad = ET.SubElement(sot_attrs, "ATTRIBUTE-DEFINITION-STRING", {
            "IDENTIFIER": attr_id,
            "LONG-NAME": attr_name,
        })
        type_ref = ET.SubElement(ad, "TYPE")
        ET.SubElement(type_ref, "DATATYPE-DEFINITION-STRING-REF").text = "DT-String"

    # Spec Relation Type (Refines)
    ET.SubElement(spec_types, "SPEC-RELATION-TYPE", {
        "IDENTIFIER": "SRT-Refines",
        "LONG-NAME": "Refines",
    })

    # Specification Type (Document)
    spec_type = ET.SubElement(spec_types, "SPECIFICATION-TYPE", {
        "IDENTIFIER": "ST-Document",
        "LONG-NAME": "Document",
    })
    st_attrs = ET.SubElement(spec_type, "SPEC-ATTRIBUTES")
    ad_st = ET.SubElement(st_attrs, "ATTRIBUTE-DEFINITION-STRING", {
        "IDENTIFIER": "AD-DocTitle",
        "LONG-NAME": "ReqIF.Name",
    })
    type_ref = ET.SubElement(ad_st, "TYPE")
    ET.SubElement(type_ref, "DATATYPE-DEFINITION-STRING-REF").text = "DT-String"

    # Spec Objects
    spec_objects = ET.SubElement(content, "SPEC-OBJECTS")
    for tag in sorted(reqs.keys()):
        r = reqs[tag]
        v = r.verdict(known_skills)
        so = ET.SubElement(spec_objects, "SPEC-OBJECT", {
            "IDENTIFIER": f"SO-{tag}",
            "LONG-NAME": tag,
        })
        type_ref = ET.SubElement(so, "TYPE")
        ET.SubElement(type_ref, "SPEC-OBJECT-TYPE-REF").text = "SOT-Requirement"
        vals = ET.SubElement(so, "VALUES")

        def add_str_val(attr_def_id: str, val_text: str):
            av = ET.SubElement(vals, "ATTRIBUTE-VALUE-STRING", {"THE-VALUE": val_text})
            defn = ET.SubElement(av, "DEFINITION")
            ET.SubElement(defn, "ATTRIBUTE-DEFINITION-STRING-REF").text = attr_def_id

        add_str_val("AD-ReqId", tag)
        add_str_val("AD-Name", r.title)
        add_str_val("AD-Text", "\n".join(r.body).strip())
        add_str_val("AD-Method", r.method)
        add_str_val("AD-SpecFile", r.spec)
        add_str_val("AD-Verdict", v)
        impl_summary = "; ".join(f"{f}:{line}" for f, line, _ in r.impls)
        add_str_val("AD-Impls", impl_summary)

    # Spec Relations (Derivation hierarchy: child refines parent)
    spec_relations = ET.SubElement(content, "SPEC-RELATIONS")
    rel_idx = 0
    for tag in sorted(reqs.keys()):
        r = reqs[tag]
        for parent_tag in r.refines:
            if parent_tag in reqs:
                rel_idx += 1
                sr = ET.SubElement(spec_relations, "SPEC-RELATION", {
                    "IDENTIFIER": f"REL-{rel_idx}",
                    "LONG-NAME": f"{tag}-refines-{parent_tag}",
                })
                type_node = ET.SubElement(sr, "TYPE")
                ET.SubElement(type_node, "SPEC-RELATION-TYPE-REF").text = "SRT-Refines"
                source_node = ET.SubElement(sr, "SOURCE")
                ET.SubElement(source_node, "SPEC-OBJECT-REF").text = f"SO-{tag}"
                target_node = ET.SubElement(sr, "TARGET")
                ET.SubElement(target_node, "SPEC-OBJECT-REF").text = f"SO-{parent_tag}"

    # Specifications (Document structure)
    specifications = ET.SubElement(content, "SPECIFICATIONS")
    specs_by_file: dict[str, list[Requirement]] = {}
    for r in reqs.values():
        specs_by_file.setdefault(r.spec, []).append(r)

    for doc_idx, (spec_file, file_reqs) in enumerate(sorted(specs_by_file.items()), 1):
        spec_node = ET.SubElement(specifications, "SPECIFICATION", {
            "IDENTIFIER": f"SPEC-DOC-{doc_idx}",
            "LONG-NAME": Path(spec_file).name,
        })
        type_node = ET.SubElement(spec_node, "TYPE")
        ET.SubElement(type_node, "SPECIFICATION-TYPE-REF").text = "ST-Document"
        vals = ET.SubElement(spec_node, "VALUES")
        av = ET.SubElement(vals, "ATTRIBUTE-VALUE-STRING", {"THE-VALUE": spec_file})
        defn = ET.SubElement(av, "DEFINITION")
        ET.SubElement(defn, "ATTRIBUTE-DEFINITION-STRING-REF").text = "AD-DocTitle"

        children = ET.SubElement(spec_node, "CHILDREN")
        for r_idx, r in enumerate(file_reqs, 1):
            sh = ET.SubElement(children, "SPEC-HIERARCHY", {
                "IDENTIFIER": f"SH-{doc_idx}-{r_idx}",
                "LONG-NAME": r.tag,
            })
            obj_ref = ET.SubElement(sh, "OBJECT")
            ET.SubElement(obj_ref, "SPEC-OBJECT-REF").text = f"SO-{r.tag}"

    ET.indent(reqif, space="  ", level=0)
    xml_str = ET.tostring(reqif, encoding="utf-8", xml_declaration=True).decode("utf-8")
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_text(xml_str + "\n", encoding="utf-8")


@dataclass
class Hunk:
    path: str
    start: int
    count: int
    text: list[str]


def diff_hunks(root: Path, base: str, staged: bool = False) -> list[Hunk]:
    if staged:
        args = ["diff", "-U0", "--no-color", "--cached"]
    else:
        args = ["diff", "-U0", "--no-color", base] if base else ["diff", "-U0", "--no-color", "HEAD"]
    out = git(root, *args)
    hunks: list[Hunk] = []
    path = None
    for line in out.splitlines():
        if line.startswith("+++ "):
            path = None if line.endswith("/dev/null") else line[6:]
        elif line.startswith("@@") and path:
            m = HUNK_RE.match(line)
            if m:
                hunks.append(Hunk(path, int(m.group(3)), int(m.group(4) or 1), [line]))
        elif hunks and path and hunks[-1].path == path and line[:1] in "+- ":
            hunks[-1].text.append(line)
    untracked = [] if staged else git(root, "ls-files", "--others", "--exclude-standard").splitlines()
    for rel in untracked:
        p = root / rel
        if p.is_file():
            body = p.read_text(encoding="utf-8", errors="ignore").splitlines()
            hunks.append(Hunk(rel, 1, len(body), [f"@@ new file {rel} @@"] + ["+" + b for b in body[:40]]))
    return hunks


def governing(anchors: list[Anchor], start: int, count: int) -> Anchor | None:
    """The tag that governs a hunk: the last @impl at or above its end."""
    end = max(start + max(count, 1) - 1, 1)
    best = None
    for a in anchors:
        if a.line <= end:
            best = a
    return best or (anchors[0] if anchors else None)


def review_changes(root: Path, base: str, prompt: bool, strict: bool, staged: bool = False) -> int:
    reqs, skills, anchors = build_matrix(root)
    hunks = diff_hunks(root, base, staged)
    touched: dict[str, list[Hunk]] = {}
    untraced: list[Hunk] = []
    spec_changed: dict[str, list[Hunk]] = {}

    # --staged: hunk line numbers are the staged file's, so sections and anchors come from the staged
    # file too; the working tree may have unstaged edits that shift every line (2026-11-06).
    staged_text: dict[str, list[str]] = {}

    def staged_lines(path: str) -> list[str]:
        if path not in staged_text:
            staged_text[path] = git(root, "show", f":{path}").splitlines()
        return staged_text[path]

    spec_files = {r.spec for r in reqs.values()}   # every file that holds requirements (e.g. docs/SPECTRACE.md)
    for h in hunks:
        if h.path.endswith("SPECIFICATION.md") or h.path in spec_files:
            last = h.start + max(h.count, 1) - 1
            if staged:
                for tag, first, end in spec_sections(staged_lines(h.path)):
                    if first <= last and h.start <= end and tag in reqs:
                        spec_changed.setdefault(tag, []).append(h)
            else:
                for r in reqs.values():
                    if r.spec == h.path and r.line <= last and h.start <= r.end_line:
                        spec_changed.setdefault(r.tag, []).append(h)
            continue
        if not is_code(h.path):
            continue
        file_anchors = anchors_in_lines(staged_lines(h.path)) if staged else anchors.get(h.path, [])
        a = governing(file_anchors, h.start, h.count)
        if a is None:
            untraced.append(h)
        else:
            for tag in a.tags:
                touched.setdefault(tag, []).append(h)

    print("=" * 78)
    print(f"SpecTrace change review (base: {'staged changes' if staged else (base or 'HEAD')})")
    print("=" * 78)
    print(f"Changed code hunks governed by a requirement : {sum(len(v) for v in touched.values())}")
    print(f"Untraced code hunks (no requirement)          : {len(untraced)}")
    print(f"Requirements whose text changed               : {len(spec_changed)}")
    for tag in sorted(touched):
        r = reqs.get(tag)
        where = ", ".join(sorted({f"{h.path}:{h.start}" for h in touched[tag]}))
        if r is None:
            print(f"  [?] {tag}: tag in code but no such requirement  <- {where}")
            continue
        print(f"  [{r.verdict(set(skills))}] {tag} {r.title}  <- {where}")
        print(f"        re-run: {', '.join(r.skills) or 'NO VERIFYING SKILL'}")
    for tag in sorted(spec_changed):
        r = reqs[tag]
        code = ", ".join(sorted({f'{f}:{ln}' for f, ln, _ in r.impls})) or "no code yet"
        print(f"  [SPEC CHANGED] {tag} {r.title}: re-check {code}; re-run {', '.join(r.skills) or '-'}")
    for h in untraced:
        print(f"  [UNTRACED] {h.path}:{h.start} (+{h.count}) - add a requirement or an @impl tag")

    if prompt:
        print("\n" + "#" * 78)
        print("# Review bundle: retrieved requirements + the changes they govern")
        print("#" * 78)
        print("For each requirement below, check that the changed code still satisfies the "
              "requirement text, and say which `Verified by` skills must be re-run. "
              "Report untraced changes as needing a requirement.\n")
        for tag in sorted(set(touched) | set(spec_changed)):
            r = reqs.get(tag)
            if r is None:
                continue
            print(f"## {tag} — {r.title}  ({r.spec}:{r.line})\n")
            print("\n".join(r.body).strip() + "\n")
            for h in touched.get(tag, []) + spec_changed.get(tag, []):
                print(f"```diff\n# {h.path}\n" + "\n".join(h.text[:80]) + "\n```\n")
        if untraced:
            print("## Untraced changes\n")
            for h in untraced:
                print(f"```diff\n# {h.path}\n" + "\n".join(h.text[:80]) + "\n```\n")
    return 1 if (strict and untraced) else 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[1])
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--matrix", action="store_true", help="requirement -> code -> skills matrix")
    parser.add_argument("--write", type=Path, help="write the matrix as Markdown to this path")
    parser.add_argument("--require-complete", action="store_true",
                        help="exit 1 unless every requirement is implemented and verified")
    parser.add_argument("--changes", action="store_true", help="map a git diff to requirements")
    parser.add_argument("--base", default="", help="git ref to diff against (default: HEAD, i.e. uncommitted)")
    parser.add_argument("--prompt", action="store_true", help="with --changes: print a review bundle")
    parser.add_argument("--strict", action="store_true", help="with --changes: exit 1 on untraced hunks")
    parser.add_argument("--staged", action="store_true", help="with --changes: review only staged changes (pre-commit)")
    parser.add_argument("--graph", nargs="?", const="", default=None,
                        help="generate a Mermaid traceability DAG for a requirement tag (or all if omitted)")
    parser.add_argument("--check-drift", action="store_true",
                        help="requirements naming functions their implementation files lack")
    parser.add_argument("--check-tests", action="store_true", help="test files ctest never runs")
    parser.add_argument("--check-untagged", action="store_true",
                        help="target source files that name no requirement, and requirement IDs defined twice")
    parser.add_argument("--check-links", action="store_true",
                        help="broken links in Markdown, and documents not reachable from README.md")
    parser.add_argument("--check-verifies", action="store_true",
                        help="tests whose @verifies tag names none of the requirement's @impl sites")
    parser.add_argument("--check-placement", action="store_true",
                        help="report target-code requirements checked only on the host")
    parser.add_argument("--check-skills", action="store_true",
                        help="check the shared skill layout seen by every agent tool")
    parser.add_argument("--export-reqif", type=Path,
                        help="export specifications and hierarchy as OMG ReqIF XML to this file")
    args = parser.parse_args()
    root = args.root.resolve()

    ran_check = False
    rc = 0
    matrix_cache = None

    def get_reqs():
        nonlocal matrix_cache
        if matrix_cache is None:
            matrix_cache = build_matrix(root)
        return matrix_cache[0]

    if args.check_links:
        ran_check = True
        broken, lost = check_links(root)
        for p in broken:
            print(f"[LINK] {p}: no such file")
        for p in lost:
            print(f"[LOST] {p}: nothing links to it; list it in docs/README.md")
        print(f"Broken links: {len(broken)}   Documents nothing leads to: {len(lost)}")
        rc |= int(bool(broken or lost))
    if args.check_untagged:
        ran_check = True
        untagged, dup = check_untagged(root), duplicate_requirements(root)
        for p in untagged:
            print(f"[UNTAGGED] {p}: names no requirement; add '@impl [SPEC-...] <spec file>'")
        for tag, where in sorted(dup.items()):
            print(f"[DUPLICATE] {tag} is defined at {', '.join(where)}: give each requirement its own number")
        print(f"Source files without a requirement ({', '.join(TAGGED_DIRS)}): {len(untagged)}   "
              f"IDs defined twice: {len(dup)}")
        rc |= int(bool(untagged or dup))
    if args.check_drift or args.check_tests or args.check_placement:
        ran_check = True
        reqs = get_reqs()
        if args.check_drift:
            drift = check_drift(root, reqs)
            for tag, names in sorted(drift.items()):
                fns = [n for n in names if not n.startswith("path ")]
                paths = [n[5:] for n in names if n.startswith("path ")]
                if fns:
                    print(f"[DRIFT] {tag} ({reqs[tag].spec}:{reqs[tag].line}) names {', '.join(fns)}: "
                          f"in no code file of the repo; implement it or list it under 'Not implemented yet'")
                if paths:
                    print(f"[DRIFT] {tag} ({reqs[tag].spec}:{reqs[tag].line}) points at {', '.join(paths)}: "
                          f"no such file; fix the path")
            print(f"Drift: {len(drift)} requirements")
            rc |= int(bool(drift))
            unknown = unknown_tags(root, reqs)
            for tag, where in sorted(unknown.items()):
                print(f"[DRIFT] tag {tag} at {', '.join(where)}: no specification defines it")
            print(f"Tags naming no requirement: {len(unknown)}")
            rc |= int(bool(unknown))
        if args.check_tests:
            orphans = check_tests(root)
            for p in orphans:
                print(f"[ORPHAN] {p}")
            print(f"Orphan tests: {len(orphans)}")
            rc |= int(bool(orphans))
        if args.check_placement:
            placed = check_placement(root, reqs)
            for tag, files in sorted(placed.items()):
                print(f"[PLACEMENT] {tag}: target code {', '.join(files)} checked only by host skills "
                      f"({', '.join(reqs[tag].skills)})")
            print(f"Host-only checks of target code: {len(placed)} (report only)")
    if args.check_verifies:
        ran_check = True
        # @impl [SPEC-AUDIT-15] docs/SPECTRACE.md (shrink-only baseline of known unbacked claims)
        problems = check_verifies(root)
        base_file = root / "tools" / "verifies_baseline.txt"
        base = set()
        if base_file.exists():
            base = {ln.strip() for ln in base_file.read_text().splitlines() if ln.strip() and not ln.startswith("#")}
        now = {re.sub(r":\d+: claims (\S+) but.*", r": \1", x): x for x in problems}
        new = [now[k] for k in sorted(set(now) - base)]
        fixed = sorted(base - set(now))
        for p in new:
            print(f"[VERIFIES] NEW {p}")
        for k in fixed:
            print(f"[VERIFIES] fixed, delete from {base_file.name}: {k}")
        print(f"Unbacked @verifies claims: {len(problems)} ({len(base)} known in {base_file.name}, "
              f"{len(new)} new, {len(fixed)} fixed)")
        rc |= int(bool(new or fixed))
    if args.check_skills:
        ran_check = True
        problems = check_skills(root)
        for p in problems:
            print(f"[SKILLS] {p}")
        print(f"Skills: {len(load_skills(root))}   problems: {len(problems)}")
        rc |= int(bool(problems))
    if ran_check:
        return int(rc)
    if args.changes:
        return review_changes(root, args.base, args.prompt, args.strict, args.staged)
    reqs, skills, _ = build_matrix(root)
    if args.export_reqif:
        export_reqif(reqs, skills, args.export_reqif.resolve())
        print(f"Exported ReqIF XML to {args.export_reqif}")
        return 0
    if args.graph is not None:
        graph = generate_mermaid_graph(reqs, skills, args.graph or None)
        if args.write:
            args.write.parent.mkdir(parents=True, exist_ok=True)
            args.write.write_text(graph + "\n", encoding="utf-8")
            print(f"Wrote {args.write}")
        else:
            print(graph)
        return 0
    rc = print_matrix(reqs, skills, args.write)
    return rc if args.require_complete else 0


if __name__ == "__main__":
    sys.exit(main())
