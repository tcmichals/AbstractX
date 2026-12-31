# SpecTrace: Autonomous Closed-Loop Architecture & Invariant Engineering

**SpecTrace** is the engineering-assurance framework governing development in AbstractX. It is inspired by high-assurance aerospace traceability practices, including DO-178C and NASA NPR 7150.2, and combines them with AI-assisted review and executable verification.

### `[SPEC-AUDIT-04]` Assurance Target and Certification Boundary
* AbstractX's target is an internal, evidence-backed engineering assurance
    profile: requirements are explicit and traceable, changes receive scoped
    review, and module verification results are reproducible.
* References to DO-178C Level A or NASA NPR 7150.2 describe the rigor that
    informs this process; they MUST NOT be represented as proof of compliance,
    approval, or certification. A successful SpecTrace audit is a project quality
    gate, not certification evidence by itself.
* AbstractX currently applies its own freestanding C++20 rules and may map
    selected MISRA C++ or CERT C++ guidance into future checks. ETL is an embedded
    C++ library used by the project, not a coding standard, and its use MUST NOT be
    presented as MISRA/CERT conformance. Any conformance claim requires naming the
    exact standard edition and adopted rules, using a suitable analyzer, and
    maintaining a documented deviation/waiver process.
* Any future certification objective MUST be established by the responsible
    system safety/certification authority and separately address applicable
    planning, independence, coverage, configuration management, tool qualification,
    and objective evidence requirements.
* **Verified by**: `host-tests` (`tests/test_adversarial_invariants.py`)

---

## 1. The Core Problem: Why Traditional Rigor (NASA/DO-178C) Stalls

Traditional safety-critical engineering frameworks like **DO-178C**, **NASA Class A Flight Software**, and **ISO 26262 ASIL-D** mandate end-to-end traceability: every line of source code must trace to a low-level requirement, which traces to a high-level architecture requirement.

However, in practice, human-driven traceability suffers from a critical failure mode:
1. **The Static Spec Trap**: Specifications are authored in massive Word docs, IBM DOORS, or Polarion matrices. They are disconnected from the compiler.
2. **The Friction of Change (CCB Bottleneck)**: When developers uncover a silicon erratum, an interrupt race condition, or an architectural flaw during hardware testing, filing a change through a human Configuration Control Board (CCB) takes weeks.
3. **Specification Drift**: Under delivery pressure, engineers patch the code directly. The specification rots, becoming historical fiction rather than the Single Source of Truth (SSOT).

### Conversely: Why Naive AI Coding ("Vibe Coding") Fails

On the opposite extreme, naive AI code generation:
1. Fixates on local fixes in chat without global architectural memory.
2. Hallucinates dynamic heap allocations (`new`, `malloc`, `std::vector`) or blocking calls in freestanding hardirq contexts.
3. Repeats the exact same subtle architectural mistakes across sessions because context windows are ephemeral.

---

## 2. What SpecTrace Does: The Autonomous Closed Loop

**SpecTrace solves what NASA and DO-178C were missing:**
> It uses AI agents not just to write code, but to **audit requirements**, **classify defects**, **detect architectural flaws in the specification itself**, and **autonomously close the feedback loop** by updating the specifications and agent rules before committing code.

```mermaid
flowchart TD
    subgraph 1. SSOT Specification ["1. Spec As Anchor (SSOT)"]
        SPEC["SPECIFICATION.md<br>[SPEC-SUB-001]"]
        RULES["AGENTS.md & Rules<br>(Architectural Invariants)"]
    end

    subgraph 2. Actor ["2. AI Code Generation"]
        SPEC -->|Directs Generation| CODE["Freestanding C++20 / RTL<br>// @impl [SPEC-SUB-001]"]
    end

    subgraph 3. Critic & Diagnostics ["3. Adversarial Gatekeeper & Test"]
        CODE --> AUDIT["tools/audit_specs.py<br>100% Bidirectional Parity"]
        CODE --> ADV["tools/run_adversarial_audit.py<br>Stages 0–5 Invariant Checks"]
        CODE --> TEST["CTest / Cocotb RTL / SITL Loop"]
    end

    subgraph 4. Fault Classification ["4. AI Fault Classification"]
        AUDIT -->|Defect / Drift| DIAG{Is it an Implementation Bug<br>or a Spec Flaw?}
        ADV -->|Defect / Drift| DIAG
        TEST -->|Defect / Drift| DIAG
    end

    subgraph 5. Closed-Loop Evolution ["5. Autonomous Closed-Loop Feedback"]
        DIAG -->|Implementation Bug| FIX["Fix code + tag<br>// @impl [SPEC-*]"]
        DIAG -->|Specification Flaw| LOG["tools/log_mistake.py<br>Episodic Memory (engineering_log.md)"]
        LOG -->|Synthesize New Invariant| SPEC
        LOG -->|Update System Guardrails| RULES
    end

    FIX --> AUDIT
    SPEC --> CODE
```

---

## 3. The 4 Operational Stages of SpecTrace

### Stage 1: Specification-First Anchoring (`[SPEC-*]`)
No C++ or RTL is written without a preceding Markdown specification.
* Every architectural constraint, register mapping, bus transaction, and coroutine lifecycle is defined in `SPECIFICATION.md` with a unique requirement tag (`[SPEC-<SUBSYSTEM>-<ID>]`).
* Invariants are phrased as formal system contracts (e.g., *"Drivers MUST NOT allocate heap; transactions return `coro::Task<bool>`"*).

### Stage 2: Grand Traceability (`// @impl [SPEC-*]`)
Every single implementation function, hardware abstraction, and state machine carries a comment tag linking it directly to the specification requirement:
```cpp
// @impl [SPEC-ROUTER-001] targets/allwinner_e906/src/rpmsg.cpp
coro::Task<bool> AspRouter::dispatch_tlp_async(const Tlp64& packet) {
    // Zero-heap, asynchronous dispatch into lock-free SPSC ring
    ...
}
```
Validation is completely automated:
```bash
python3 tools/audit_specs.py
```
* Fails if any spec tag exists without implementing code.
* Fails if any code tag references a non-existent spec requirement.

### Stage 2b: Requirements, Skills and Evidence

SpecTrace keeps two kinds of documents apart:

| Kind | Answers | Where | Example |
| :--- | :--- | :--- | :--- |
| **Requirement** | *What* must be true and *why* | `*SPECIFICATION.md`, one `### [SPEC-*]` section each | `[SPEC-E906-MEM-01]` the E906 loads only into the SRAM windows remoteproc accepts |
| **Skill** | *How* something is checked, measured or recorded | `.agents/skills/<name>/SKILL.md` (tool-neutral: Claude Code, Antigravity / Gemini, humans; see `[SPEC-AUDIT-11]`) | `e906-build-layout`, `sanitizer-gate`, `memory-footprint`, `quality-trends` |
| **Evidence** | *That* it was checked, and the result | test output, `tools/visualizer/*.json`, `docs/verification/evidence/` | ctest summary, nextpnr utilisation, board log |

How a requirement is verified is itself a skill. Each requirement names its
skills; each skill says what it verifies, the command, the pass criteria and
where its evidence goes. SpecTrace connects them: requirement → code
(`@impl`) → skills (`Verified by`) → evidence.

### `[SPEC-AUDIT-06]` Every Requirement Names How It Is Verified
* **Requirement**: each `[SPEC-*]` section has a line
  `* **Verified by**: `skill-a`, `skill-b`` naming skills that exist in
  `.agents/skills/`. A requirement with code but no verifying skill is
  *implemented, not verified*.
* **Requirement**: each `[SPEC-*]` section may declare a formal verification method
  `* **Method**: `Test` | `Analysis` | `Inspection` | `Demonstration`` adhering
  to aerospace/automotive standards (DO-178C / ISO 26262). Defaults to `Test`
  if omitted.
* **Requirement**: each `[SPEC-*]` section may declare parent derivation via
  `* **Refines**: `[SPEC-PARENT-TAG]`` (or `* **Parent**:`), creating an explicit
  hierarchical derivation tree from system invariants down to subsystem contracts.
* **Requirement**: a skill file states what it verifies, how to run it, the pass
  criteria and where its evidence is stored. Adding a new kind of check means
  adding a skill, not a one-off command in a commit message.
* **Requirement (BROKEN fails the skills check, 2026-11-13)**: `python3 tools/spectrace_matrix.py --check-skills`
  also exits 1 when a requirement's `Verified by` line names a skill that does not exist (the matrix's `BROKEN`),
  printing the requirement, its file and line, and the unknown names. Rationale: a project's gate ran
  `--check-skills`, `--check-drift` and `--check-verifies` and passed while `--matrix` showed two `BROKEN`
  requirements; `BROKEN` was reported only by `--matrix`, which never fails without `--require-complete`.
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`)
* **Implementation Target**: `.agents/skills/`, `tools/spectrace_matrix.py`

### `[SPEC-AUDIT-07]` Traceability Matrix and the Meaning of 100%
* **Requirement**: `python3 tools/spectrace_matrix.py --matrix` gives every
  requirement one verdict:
  `VERIFIED` (code tagged, no `@status Partial`, at least one existing skill),
  `IMPLEMENTED` (code but no verifying skill), `PARTIAL` (an `@impl` tag marked
  `@status Partial`), `SPEC-ONLY` (no code yet), `BROKEN` (names a skill that does
  not exist).
* **Requirement**: "100%" means every requirement is `VERIFIED`. Tag presence alone
  (`audit_specs.py`) is never reported as completion.
* **Requirement (build files, 2026-11-07)**: an `@impl` tag in `CMakeLists.txt`, `*.cmake`, a
  Makefile, `*.mk` or `*.xml` counts as an implementation in the matrix. Change review (`--changes`) still
  covers code files only, so a build-file hunk is not reported as untraced. Before this, such tags were
  invisible: requirements implemented by a build file showed `SPEC-ONLY`.
* **Requirement (VERIFIED means tested at a real commit, 2026-11-04)**: a requirement is `VERIFIED` only
  when it has at least one `@verifies` test (without one, a passing skill run gives at most
  `IMPLEMENTED`), and its evidence records name a full or abbreviated commit hash (7 to 40 hex digits)
  and were taken on a clean tree (`dirty: false`). A record with commit `HEAD`, `unknown` or
  `dirty: true` never verifies anything (it is `STALE`). Rationale (review 2026-11-04 G-2, G-3): a
  record with commit `HEAD` never went stale (`git diff HEAD HEAD` is empty), so three requirements
  stayed `VERIFIED` after 27 commits to their code; three others were `VERIFIED` with no test at all.
* **Requirement (spec before code, 2026-11-04)**: `audit_specs.py` exits 1 for a requirement with no
  `@impl` tag, except one whose section has a `* **Not implemented yet**: <what>` line (the marker
  `spectrace_matrix.py` already reads). Such a requirement is reported `PLANNED`, never `TAGGED`,
  and listed with its reason. Rationale: the operating loop says change the spec before the code,
  but a design committed ahead of its code (`[SPEC-ARCH-16]`) made `audit_specs.py` and the
  pre-commit hook fail; a requirement that silently lacks code must still fail.
  `--require-complete` exits non-zero until then; `--write
  docs/verification/TRACEABILITY_MATRIX.md` publishes the table.
* **Requirement**: `python3 tools/spectrace_matrix.py --graph [SPEC-TAG]` (or
  `python3 tools/spectrace.py --graph [SPEC-TAG]`) generates an interactive
  Mermaid traceability DAG connecting parent requirements (`Refines`), child
  requirements, `@impl` source code locations, `@verifies` test harnesses, and
  evidence ledger verdicts.
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`)
* **Implementation Target**: `tools/spectrace_matrix.py`

### `[SPEC-AUDIT-08]` Change Review Retrieves the Governing Requirements
* **Requirement**: `--changes [--base REF]` maps every changed code hunk to the
  requirement that governs it: the nearest `@impl` tag at or above the hunk, up
  to the next tag. Hunks with no governing tag are reported **UNTRACED**: new
  behaviour needs a requirement before it is accepted.
* **Requirement**: Governed source files include C/C++ (`.hpp`, `.cpp`, `.h`, `.c`),
  Assembly (`.S`), SystemVerilog (`.sv`), Python (`.py`), Linker Scripts (`.ld`),
  Device Tree sources and overlays (`.dts`, `.dtsi`, `.dtso`), and System /
  Schema YAML configurations (`.yaml`, `.yml`). Hardware peripheral contracts,
  memory node allocations, and pinmux configurations declared in device trees and
  system configs MUST carry `@impl [SPEC-*]` anchors and are subject to pre-commit
  change review gating.
* **Requirement**: tests carry `@verifies [SPEC-*]` instead of `@impl`: a changed
  test maps to the requirements it verifies, but a test never counts as an
  implementation in the matrix.
* **Requirement**: a changed requirement section is reported with the code that
  implements it and the skills to re-run.
* **Requirement**: `--prompt` retrieves the full text of every touched
  requirement and bundles it with the diff, so a reviewer (human or AI) checks
  the change against the requirement rather than against memory; this is the
  retrieval step of SpecTrace. `--strict` fails on untraced hunks for CI.
* **Requirement**: `--staged` reviews only the staged changes. The opt-in
  pre-commit hook `tools/git-hooks/pre-commit` runs `--changes --staged --strict`
  and refuses a commit containing untraced code (enable once per clone with
  `git config core.hooksPath tools/git-hooks`).
* **Requirement (2026-11-06)**: with `--staged`, a hunk is mapped with the staged file (`git show :<path>`):
  requirement sections and `@impl` anchors are cut from the same text the hunk's line numbers come
  from. Mapping with the working tree put a staged `[SPEC-MAG-01]` edit under `[SPEC-HAL-05]` while
  unstaged edits higher up shifted the file (2026-11-05).
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`)
* **Implementation Target**: `tools/spectrace_matrix.py`

### `[SPEC-AUDIT-09]` Trac Tools and the Evidence Ledger
* **Requirement**: `python3 tools/trac.py <family>` runs the checks of one family
  (`test`, `size`, `perf`) and, with `--record`, appends one evidence record per
  check to `docs/verification/evidence/<YYYY-MM>/<host>.jsonl` (append-only,
  one file per month and machine so several PCs never conflict on merge).
* **Record**: `time`, `commit`, `dirty`, `host`, `family`, `check`,
  `requirements`, `result` (`pass` / `fail` / `skip`), `metrics`, `delta` (change
  of each metric since the previous record of the same check), `duration_s`,
  `tool`. Same fields as cubie-a5e's `test_sweep_history.json` run records, plus
  requirement links.
* **sizeTrac**: ELF sections per target against `tools/membrowse-targets.json`
  budgets (fail when over budget or when growth exceeds
  `max_allowed_growth_bytes`); FPGA utilisation from the nextpnr log.
* **perfTrac**: routed Fmax per clock from the nextpnr log (fail below the
  constrained frequency).
* **Exit codes**: 0 pass, 1 any check failed, 2 nothing could run.
* **Verified by**: `host-tests` (`tests/test_trac.py`)
* **Implementation Target**: `tools/trac.py`, `tools/trac_lib/`

### `[SPEC-AUDIT-10]` ReqIF Requirements Interchange Format Export
* **Requirement**: `python3 tools/spectrace.py --export-reqif <output.reqif>` (or
  `python3 tools/spectrace_matrix.py --export-reqif <output.reqif>`) exports
  repository specifications, requirement derivation hierarchies (`Refines:` parent links),
  verification methods (`Method:`), and implementation file anchors into an OMG ReqIF
  (XML) standard document.
* **Requirement**: Output conforms to OMG ReqIF 1.0/1.2 standard XML schema with
  `SPEC-OBJECTS`, `SPEC-OBJECT-TYPES`, `SPEC-RELATIONS` (refines hierarchy), and
  `SPECIFICATIONS` hierarchy nodes, enabling bidirectional interchange with
  automotive and aerospace ALM tooling (DOORS, Polarion, Capra, StrictDoc).
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`)
* **Implementation Target**: `tools/spectrace_matrix.py`, `tools/spectrace.py`

### `[SPEC-AUDIT-11]` One Skill Set for Every Agent Tool
* **Requirement**: each skill lives once, at `.agents/skills/<name>/SKILL.md`, in the
  open Agent Skills format: YAML front matter with `name` (equal to the folder name)
  and `description` (what it does and when to use it; agents pick skills by this
  line). Check skills also keep `verifies:`. Optional helper files (`run`, scripts)
  sit in the same folder.
* **Requirement**: every supported agent tool reads that one copy, never a fork of it:
  Antigravity / Gemini read `.agents/skills/` directly; Claude Code reads
  `.claude/skills`, a symlink to `../.agents/skills`; Copilot is pointed there by
  `.github/copilot-instructions.md`. The workflow rules in `.agents/rules/` reach
  Claude Code through `@` imports in `CLAUDE.md`.
* **Requirement**: `python3 tools/spectrace_matrix.py --check-skills` exits 1 when a
  skill is a loose `.md` file, lacks `name`/`description`, has a `name` that differs
  from its folder, when `.claude/skills` does not resolve to `.agents/skills`, or when
  a rule file in `.agents/rules/` is not imported by `CLAUDE.md`.
* **Rationale**: on 2026-10-20 the skills were flat `.agents/skills/<name>.md` files
  with no `description`. Claude Code only discovers `<name>/SKILL.md` under
  `.claude/skills/`, so Claude agents never saw the skills the requirements name
  in `Verified by`, and never saw the `.agents/rules/` detail either.
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`)
* **Implementation Target**: `tools/spectrace_matrix.py`, `.agents/skills/`, `.claude/skills`, `CLAUDE.md`

### `[SPEC-AUDIT-12]` Honest Completion: Tag Presence, Spec Drift and Orphan Tests
* **Requirement**: an `@impl` tag in a build file (`*.cmake`, `CMakeLists.txt`; generated and
  `third_party` trees excluded) counts as implementation for the Stage 0 "unimplemented
  requirement" check, so a build-system requirement such as `[SPEC-BUILD-01]` is not reported
  as missing (2026-10-31). Build files are not otherwise audited.
* **Requirement**: `tools/audit_specs.py` reports tag coverage as *traceability only*. It never
  prints "verified" or "100% implemented"; completion is the `--matrix` verdict.
* **Requirement (all specifications, P0-07, 2026-11-06)**: run without a file argument,
  `audit_specs.py` scans every specification `discover_all_specs` finds (not only
  `docs/DESIGN_SPECIFICATION.md`: it reported 58 requirements and "98.3%" while the repository had 244),
  lists each untagged requirement with its file, exits 1 when one is neither tagged nor declared
  "Not implemented yet", and prints the matrix figure next to it: "Complete (implemented AND verified):
  N/total" with the verdict counts, so the two numbers are always read together.
* **Requirement**: `python3 tools/spectrace_matrix.py --check-drift` exits 1 when an implemented
  requirement names a function (`` `name(` `` in its text) that occurs in no code file of the
  repository (tests excluded; a binding prefix such as `MP_QSTR_name` or `abstractx_name`
  counts). Lines that forbid a call (MUST NOT, never, no, instead of) and language operators
  (`sizeof`, `alignas`) are not promises and are skipped. Names listed on the requirement's
  `* **Not implemented yet**:` line are exempt, and such a requirement's verdict is `PARTIAL`,
  never `VERIFIED`. The adversarial audit's Stage 0 treats it as open, not as a missing
  `@impl` tag; a requirement without that line and without an `@impl` tag still fails.
* **Requirement** (2026-11-04, review G-16): `--check-drift` also exits 1 when a path on an
  implemented requirement's `Implementation Target` or `Verified by` line exists neither from the
  repository root nor from the spec's folder. Globs, placeholders and `(was ...)` history are
  skipped. Before this, requirements pointed at files that had moved and nothing noticed.
  A path listed on the requirement's `* **Not implemented yet**:` line is planned, not drift (2026-11-13), the
  same exemption function names already have.
* **Requirement (tags name real requirements, 2026-11-13)**: `--check-drift` also exits 1 for an `@impl` or
  `@verifies` tag naming a requirement that no specification in the repository defines, printing the tag and
  each `file:line`. Before this, a repository whose requirements sat in files the tools do not read reported
  "0 requirements" and passed, and tags copied from another repository went unnoticed. Test fixtures write
  such tags so the scan cannot see them (as `tests/test_spectrace_matrix.py` does).
* **Requirement**: a requirement that names skills but has no evidence that counts is `STALE`,
  never `VERIFIED` (`SPEC-E906-CACHE-02` showed `VERIFIED` with no `e906-disassembly-check` run).
* **Requirement**: `python3 tools/spectrace_matrix.py --check-tests` exits 1 when a test file is
  not run by ctest: `tests/**/test_*.py` and `tests/test_*.cpp` must appear in
  `tests/CMakeLists.txt`, `sim/cocotb/test_*_cocotb.py` in `sim/CMakeLists.txt`, unless the
  CMakeLists has a line `# not-in-ctest: <path> <reason>`. Only files git tracks count
  (2026-11-04): an untracked work-in-progress test is not part of the repository, CI never sees
  it, and it made the local gate and pre-push hook fail for every push.
* **Requirement** (2026-11-04, review G-11): a cocotb suite counts as run only when it is an
  argument of an `add_cocotb_test(...)` call (not a comment, not an `add_custom_target`) and
  the `add_cocotb_test` macro registers an `add_test`. Each suite is a ctest named
  `rtl_<target>` with label `rtl`, its own build directory under the CMake build tree (suites
  never share `sim_build`, so `ctest -j` is safe), on by default (`ABSTRACTX_RTL_TESTS=ON`).
  When `verilator` or `cocotb-config` is missing, or a suite's RTL comes from a submodule that
  is not checked out, the test still exists and exits 77 with the reason (a visible skip, never
  a pass, [SPEC-AUDIT-17]). `tools/gate.sh` runs the RTL suites in the plain build only: the
  sanitizer flags do not reach Verilator, so running them three times proves nothing more.
* **Rationale**: on 2026-10-20 `audit_specs.py` printed "100% verified" while 38 of 159
  requirements were verified; the spec promised `tlp_poll_into`, `tlp_send_nav`,
  `serial_tlp_*` that never existed; and six test files never ran, one of them already failing.
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`)
* **Implementation Target**: `tools/spectrace_matrix.py`, `tools/audit_specs.py`

### `[SPEC-AUDIT-13]` Checks Run Where the Failure Can Happen
* **Requirement**: every skill declares `runs_on:` in its front matter: `host` (PC, no
  hardware), `rtl-sim` (simulator), `board` (on or against real hardware) or `fpga-build`
  (synthesis / place and route). `--check-skills` fails when it is missing or unknown.
* **Requirement**: a requirement whose implementation files include target firmware or RTL
  (`targets/<mcu>/`, `apps/e906_repl_app/src/`, `rtl/`, `hw/`) and whose skills all run on
  `host` is reported by `--check-placement` as *host-only check of target code*; the
  change review prints the same warning for every touched requirement.
* **Requirement**: a host test never touches hardware unless asked: tests that reach a board
  run only when `ABSTRACTX_BOARD_IP` is set, and skip otherwise.
* **Requirement (one board address, right board, 2026-10-31)**: host tools and tests take the
  board address only from `ABSTRACTX_BOARD_IP` (no hard-coded IP default in tests; GUI tools
  may fall back to `tools/board_target.py` `DEFAULT_BOARD_IP`). Anything that changes board state
  (loads firmware, writes `/lib/firmware`, drives remoteproc) first checks that
  `/proc/device-tree/model` contains `Cubie A5E` and stops otherwise.
* **Rationale (2026-10-31)**: the A5E moved from Ethernet `192.168.3.3` to Wi-Fi and the Ethernet
  cable moved to the Cubie A7A; three tests and the Studio tools still defaulted to
  `192.168.3.3`, so they would have loaded E906 firmware onto the A7A.
* **Requirement (board lock, one session drives the board, 2026-11-11)**: a runner that changes board
  state (`tools/run_e906_bench_suite.py`, `tools/run_e906_board_suite.py`) takes the board lock before it
  touches the board (`tools/board_lock.py`): `mkdir /run/abstractx-board.lock` over ssh (atomic, also on
  busybox; `/run` is tmpfs, so a reboot clears it), then one JSON line in `owner` with host, user, pid,
  tool, start time and a random token. If the directory exists the runner prints the holder and exits 2
  without changing anything. `--force-lock` breaks a lock only when its start time is older than
  `--lock-stale-min` (default 180 min, judged with this PC's clock) or its owner file is unreadable, and
  only if the owner line is still the one it judged. The lock is released on every exit (normal, error,
  Ctrl-C, SIGTERM / SIGHUP), and only if its token is ours. The evidence (bench `manifest.json`, the
  board suite's JSON) records the holder and acquire time as `board_lock` (no token). `--dry-run` takes
  no lock.
* **Rationale (2026-11-11)**: a VS Code Copilot session ran the board suite (rebooted the A5E, changed
  `/boot/config.txt`) while a Claude session ran the Part 4 bench on the same board; neither runner knew.
* **Requirement**: evidence records carry `source` (`host`, `sim`, `board`); a `board` skill's
  evidence without `source: board` does not count.
* **Rationale**: 84 requirements named `host-tests`, including E906 silicon behaviour; a board
  checkout passed on PC-made TLPs; and `tests/test_board_checkout.py` SSHed to a board that
  another session was flashing because it happened to be reachable.
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`; `tests/test_board_lock.py`: the lock
  script run by a local `sh` in place of ssh: held refused, stale broken, young never broken, release
  only by token, release on error and Ctrl-C; the two runner tests check lock first and in the evidence)
* **Implementation Target**: `tools/spectrace_matrix.py`, `.agents/skills/`, `tests/test_board_checkout.py`, `tests/CMakeLists.txt`, `tools/board_lock.py`

### `[SPEC-AUDIT-14]` Deterministic Interrupt and Polling Checks
* **Requirement**: `tools/run_adversarial_audit.py` checks AGENTS §3/§4 (ISR/DMA, no polling) by
  rule, not only in the AI-review prompt. On MCU code (`include/`, `apps/`, and
  `targets/{allwinner_e906,pico2w_rp2350,esp32p4}`; `.c`, `.cpp`, `.h`, `.hpp`):
  * `MMIO-SPIN` (Stage 2): a `while` loop whose condition reads a hardware register
    (`HW_*`, `*_REG`, `*_LSR`, `*_STA`, `*_STAT`, `*_CNTR`, `*_SR`, `*_ISR`, `*_STATUS`) and whose
    body consumes nothing: it is empty, or holds only barriers, timeout counters or VM hooks.
    A loop that drains a FIFO (reads a register into data, or pops) is not a spin.
  * `DRIVER-POLL` (Stage 2): a call `obj.poll()` in MCU code; drivers wake coroutines via
    ISR → SPSC ring → doorbell, and the event loop only drains the dispatcher. A call that runs
    only after an interrupt flag was taken is marked `irq-gated` on its line or the line above.
  * `E906-PLIC` (Stage 3): a PLIC identifier in E906 code (`targets/allwinner_e906/`,
    `apps/e906_repl_app/src/`), outside comments. The E906 has a T-Head CLIC at `0xE0800000`.
  * `E906-NO-CLIC-ENABLE` (Stage 3): E906 code defines interrupt handlers but never enables a
    CLIC line (`clic::enable`, `irq::attach`); `mie` is ignored in CLIC mode ([SPEC-E906-IRQ-01]).
    The rule is about the whole target, so before reporting it searches every E906 source on disk
    for an enable, not only the files under review (2026-10-22: a diff touching only
    `platform.cpp` was reported although `timer.cpp` and `rpmsg.cpp` enable their lines).
* **Requirement**: a loop marked `pre-scheduler` on its line or the two lines above is
  tolerated (AGENTS §4 bring-up).
* **Requirement**: known violations that cannot be fixed in the same change are listed in
  `tools/audit_baseline.txt` as `<file> <rule> <snippet>  # <engineering_log entry>`. A listed
  violation is reported as *known*, not hidden; any unlisted violation fails; a listed entry
  that no longer matches also fails, so the list only shrinks.
* **Rationale**: on 2026-10-21 the E906 REPL was found polling UART3, TWI1 and RPMsg and its
  dispatcher targeting a PLIC the core does not have. Stage 2 only matched `usleep(`/`sleep(N)`,
  and the test's source list skipped `.c` files, so `modabstractx.c` was never audited.
* **Verified by**: `host-tests` (`tests/test_adversarial_invariants.py`)
* **Implementation Target**: `tools/run_adversarial_audit.py`, `tools/audit_baseline.txt`

### Stage 3: Adversarial Invariant Auditing
An independent Critic persona evaluates code and specifications across 6 strict stages:
* **Stage 0: Specification SSOT Anti-Drift** (Validates markdown structure, Mermaid diagrams, formal requirement tags).
* **Stage 1: Freestanding C++20 & Hardirq Safety** (Ensures zero heap, no forbidden STL headers, zero ISR resumes).
* **Stage 2: Non-Blocking HAL Coroutines** (Ensures no synchronous delays, yields via `co_await`).
* **Stage 3: Subsystem Contracts** (Primary-Paced Channel pattern, zero modulus prescalers).
* **Stage 4: Hardware Interconnect & 64B TLP Wire Framing** (Static assertion of 64-byte alignment, posted write flushes).
* **Stage 5: Adversarial Gatekeeper** (Deduplication, severity ranking, pass/fail decision).

```bash
python3 tools/run_adversarial_audit.py --all
```

### `[SPEC-AUDIT-15]` Review Layers: Warnings, Static Analysis, Boundaries, Test Claims
* **Requirement**: CI runs every check whose skill is `runs_on: host` or `rtl-sim` and that needs
  no hardware: host tests, ASan/UBSan, **TSan** (`thread-sanitizer`), **RTL lint** (`rtl-lint`),
  `ipc-transport-audit`, `static-analysis` and `boundary-race-review --check`. A step that has never
  been green is marked advisory (`continue-on-error`) with a comment naming the cleanup it waits on.
  The advisory mark is removed once it passes, and it is never added to a step that already passes.
* **Requirement (warnings)**: all first-party C++ (everything after `third_party` in the root
  `CMakeLists.txt`) compiles with `-Wall -Wextra -Wshadow -Wconversion -Wsign-conversion`.
  `ABSTRACTX_WERROR=ON` turns them into errors. It is OFF until the first cleanup is recorded in
  `engineering_log.md`, then ON in CI. The ARM and RISC-V toolchain files carry `-Wall -Wextra`.
* **Requirement (static analysis)**: `tools/run_static_analysis.py` runs `clang-tidy` (checks in
  `.clang-tidy`: `bugprone-*`, `concurrency-*`, `clang-analyzer-*`,
  `cppcoreguidelines-pro-type-member-init`) on the host compile database, limited to first-party
  files. With `--fanalyzer` it also builds the E906 target with GCC `-fanalyzer`. Known findings
  are listed in `tools/static_analysis_baseline.txt`, and the list only shrinks (same rule as
  `[SPEC-AUDIT-14]`).
* **Requirement (test claims)**: `python3 tools/spectrace_matrix.py --check-verifies` exits 1 when a
  file tagged `@verifies [SPEC-X]` names none of the functions or globals that carry an
  `@impl [SPEC-X]` tag. A tag inside a function body counts as that function; a tag at file level
  counts as the names defined on the next lines. Requirements whose `@impl` sites define no names
  are skipped. Known unbacked claims are listed in `tools/verifies_baseline.txt` (`<test file>:
  <requirement>`); `tests/test_spectrace_matrix.py::test_repo_is_honest` fails on a claim not in the
  list and on a list entry that no longer occurs, so the list only shrinks (2026-11-04, review G-5:
  68 unbacked claims were enforced by nothing).
* **Requirement (boundaries)**: `tools/boundary_review.py` lists the state shared across execution
  contexts in MCU and transport code: globals written in `*_isr` functions, `volatile` globals, and
  names handed to `IsrDispatcher::post` or `Dispatcher::post`. For each item it requires an
  ownership note on the declaration: `// shared: <owner>, <sync>` (for example
  `// shared: msgbox ISR writes, main reads; std::atomic`). `--check` fails for any listed item
  without one. The agent fills in the note after answering the `boundary-race-review` checklist.
* **Requirement (live assertions, 2026-10-28)**: test code (`sim/`, `tests/`, `examples/`) is built
  with `-UNDEBUG`, so `assert()` checks in Release as well; `sim/test_asserts_live.cpp` fails to compile
  when `NDEBUG` reaches the sim directory and fails at run time when `assert(false)` returns. A test
  that cannot fail is not evidence. Rationale: eleven sim tests (~276 asserts) had their checks
  compiled out in the default host build and still showed as passed.
* **Requirement (wake handshakes, 2026-10-28)**: the inventory above only sees file-scope names, so
  `boundary_review.py` also scans waiter slots, including class members (`std::atomic<void*>` or
  `std::atomic<std::coroutine_handle<>>` named `*waiter*`, `*coroutine*`, `*handle*`). A
  release/relaxed store of a waiter followed by a data check, or of data followed by a waiter
  load / exchange / `wake*()` call, with no `std::atomic_thread_fence(std::memory_order_seq_cst)` in
  between, is reported as `HANDSHAKE` and fails `--check`, unless the line or the one above carries
  `// handshake: <why no fence is needed>`. Rationale: `UartRxRing` and `TriggerRing` lost wakes
  (~1% of `sim_test_uart_rx_ring` runs hung); TSan, the shared-variable inventory and every single
  test run passed.
* **Rationale**: 2026-10-26: the RPMsg review found races (non-atomic ISR handle), memory bugs
  (host address passthrough, double reads) and a test that claimed a requirement it never ran. All
  of it was in code that every gate passed. TSan and RTL lint existed as skills but did not run in
  CI, and no compiler warnings were enabled on host or ARM builds.
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`), `static-analysis`, `boundary-race-review`, `ipc-transport-audit`
* **Implementation Target**: `.github/workflows/ci.yml`, `CMakeLists.txt`, `cmake/toolchains/arm-none-eabi.cmake`, `.clang-tidy`, `tools/run_static_analysis.py`, `tools/boundary_review.py`, `tools/spectrace_matrix.py`

### `[SPEC-AUDIT-17]` Full Audit: One Gate That Cannot Be Skipped, Measured Tests, Findings Become Tests
* **Requirement (gate)**: `tools/gate.sh` builds and runs the host suite plain, with ASan/UBSan
  (`-fno-sanitize-recover=all`) and with TSan (under `setarch -R`). A build error stops it before any
  ctest runs, so a stale binary can never pass for a test that no longer compiles. `--quick` runs the
  plain build only. It is the command behind AGENTS §10.2 and the pre-push hook.
* **Requirement (review layers in the gate, 2026-11-06)**: the full gate (not `--quick`) also runs
  `tools/run_static_analysis.py` (clang-tidy against the shrink-only baseline, ~25 s) and
  `tools/boundary_review.py --check` (every shared variable has an ownership note, every wake handshake
  is fenced), the two AGENTS §10.9 review layers that until now ran only when someone remembered. A tool
  that is not installed is reported `[SKIP]` with the reason, never as passing.
* **Requirement (ctest builds first, 2026-11-04)**: in the host build, ctest's first test
  (`build_tree`) runs `cmake --build` on the tree, and every other test requires it (CTest fixture
  `abx_build`); when the build fails, every test is reported Not Run and ctest fails. A plain
  `ctest` can therefore never pass with a binary whose source no longer compiles (review G-1).
* **Requirement (a skip is visible, 2026-11-04)**: a test that cannot run part of itself (a tool or
  build output missing) still runs the rest, then exits 77; ctest registers 77 as `SKIP_RETURN_CODE`
  and reports the test Skipped, never Passed (review G-9: three Python tests printed "skip" and
  returned, so ctest showed Passed).
* **Requirement (full audit)**: `tools/full_audit.py` runs every automatic stage (gate, traceability
  and contract audits, static analysis, coverage, mutation, fuzzing, E906 cross-build and layout, CI
  status) and writes one report with a status per stage: `PASS`, `FAIL`, `REPORT` (a measurement with
  no threshold yet), `SKIPPED` (with the reason: tool not installed, no targets yet, no access) or
  `MANUAL` (a checklist the reviewer must answer). A stage that did not run is never `PASS`; the
  script exits 1 on any `FAIL`.
* **Requirement (static-analysis stage status)**: the full-audit static stage is `PASS` only when
  its required clang-tidy analysis ran successfully. If clang-tidy is unavailable, the stage is
  `SKIPPED` even when optional advisory cppcheck runs; report that partial result and any cppcheck
  findings in the details. If neither analyzer is installed, report `SKIPPED` with the missing-tool
  reason, never `PASS`.
* **Requirement (other operating systems)**: the audit covers the OSes AbstractX is meant to run on
  and compete with (FreeRTOS, Zephyr, ChibiOS, Linux with Boost.Asio, bare metal). Automatic: which
  hosts exist (`hosts/<os>`). Manual, per OS: its native event loop and async model, how the host
  contract (`step()` deadline + wake, `[SPEC-ARCH-15]`) maps onto it, which of its coroutine or async
  runtimes must never mix with AbstractX coroutines, where driver completions enter, who owns timers
  and interrupt priorities, and per service (timeouts on every wait, multi-object waits, priorities,
  work queues, init order, power, tracing, latency) whether AbstractX is better, equivalent, missing
  it, or does not need it. The Boost.Asio mixing rule was missed until 2026-11-04 because no check
  asked this question.
* **Requirement (findings)**: a finding from a manual or LLM review is a candidate until it is a
  failing test, a lint rule or a recorded hardware fact; only then does it go into the report as
  confirmed. LLM reviewers are given the code or the diff and the requirements, not the reviewer's
  suspicions.
* **Rationale (2026-11-04)**: `936d023` was committed without the host suite; one test aborted, one
  no longer compiled, and ctest kept running the old binary of the second, so it looked green. The
  spec claimed a 5 ms idle cap that was never coded, and the GUI tests only render frames. Each was
  a check that existed but was not run, or a test that could not fail.
* **Verified by**: `full-audit` (`.agents/skills/full-audit/SKILL.md`), `host-tests`
  (`tests/test_full_audit.py`)
* **Implementation Target**: `tools/gate.sh`, `tools/full_audit.py`, `tools/git-hooks/pre-push`

### `[SPEC-AUDIT-18]` Unit Tests That Run on the Processor Too (2026-11-06)
* **Why**: every unit test ran on the PC only; code that behaves differently on the target compiler,
  ABI or memory model (packed TLP layout, atomics on a single-hart RV32, byte order) was never tested
  where it runs. CppUTest itself needs `malloc` and `printf` (leak detector), which the targets do not
  have ([SPEC-E906-MEM-01] zero heap).
* **Requirement (one source, two places)**: portable unit tests live in `tests/unit/` and use
  `include/abstractx/test/unit.hpp`: a freestanding runner (no heap, no `printf`, no static
  registration); tests are listed in one table (`tests/unit/all_tests.cpp`), a check records file and
  line, and results leave through a text callback. The same sources build into
  `sim/test_unit_host.cpp` (ctest, `printf`) and into the E906 firmware `e906_unit_tests`, which writes
  the results to remoteproc `trace0` and ends with `UNIT: <n> passed, <m> failed`.
* **Requirement (one command on the board)**: `tools/run_e906_unit_tests.py` copies the firmware to
  `/lib/firmware`, restarts remoteproc0 with it, reads `trace0` until the `UNIT:` line (time limit),
  restores the previous firmware, and with `--record` adds a `source: board` ledger record.
* **Requirement (Pico 2 W)**: the same table builds into `apps/pico_unit_tests` (`pico_stdlib` only: no
  Wi-Fi, no target library), which prints the results on the stdio console (UART1, GP8 / GP9, 115200,
  [SPEC-PICO-HAL-03]) once a second. Load the `.uf2` with `picotool load -x` (BOOTSEL) or the SWD probe and
  read UART1; a script for this waits for the board setup to be fixed (probe or USB).
* **Verified by**: `host-tests` (`sim/test_unit_host.cpp`; `tests/test_run_e906_unit_tests.py`: output
  parser and commands, no board), `e906-build-layout` (the firmware links and fits), `board-bringup`
  (a run on the A5E: not run yet)
* **Implementation Target**: `include/abstractx/test/unit.hpp`, `tests/unit/`, `apps/e906_unit_tests/`, `apps/pico_unit_tests/`, `tools/run_e906_unit_tests.py`

### `[SPEC-AUDIT-19]` The Zero-Heap Check Reads Defined Symbols and Can Fail (2026-11-06)
* **Why**: `tools/track_memory_footprint.py` ran `nm -u`, which lists only *undefined* symbols. A
  firmware links newlib statically, so `_malloc_r`, `_free_r` and `_sbrk` are *defined* in the ELF and
  were never seen: EL-1027-31 (`malloc` linked into four E906 apps) passed the check for weeks. A
  missing ELF also passed ("Binary not found"), and the script exited 0 whatever it found. Found by
  the 2026-11-06 article review.
* **Requirement (what counts)**: the check reads the whole symbol table (`nm`, defined and undefined)
  and fails if any of these names is present, by exact name: `malloc`, `free`, `calloc`, `realloc`,
  `_malloc_r`, `_free_r`, `_calloc_r`, `_realloc_r`, `_sbrk`, `_sbrk_r`, or a global `operator new`
  (mangled names starting `_Znw`, `_Zna`). `operator delete` is not listed: libstdc++'s calls `free`
  (caught), and a target's own trapping `delete` cannot allocate ([SPEC-E906-MEM-03]).
* **Requirement (no silent pass)**: a configured target whose ELF is missing is reported `NOT BUILT`
  and fails, unless `--allow-missing` is given; then it is reported `SKIPPED`, never `PASS`.
  The script exits non-zero when any target fails.
* **Requirement (which targets are strict, 2026-11-06)**: a configured target fails on a heap symbol
  unless it has `"heap_policy": "report"` in `tools/membrowse-targets.json`; then its heap symbols are
  printed as `REPORT` and do not fail the run. The E906 is strict (the model platform,
  [SPEC-E906-MEM-03]); the Pico 2 W reports (its SDK, Wi-Fi driver and lwIP may allocate).
* **Requirement (any ELF)**: `--elf PATH...` checks the given ELFs instead of the configured targets
  (for example every `build_e906/apps/*` image).
* **Verified by**: `memory-footprint` (`tests/test_membrowse_tracking.py`: an object that defines
  `_malloc_r` fails the new check and passed the old one; a missing ELF fails; exit code)
* **Implementation Target**: `tools/track_memory_footprint.py`

### `[SPEC-AUDIT-20]` CI: Separate Jobs, Every Check Runs, Firmware Built and Sized (2026-11-06)
* **Why**: CI was one job of about 20 steps. The first failing step (`audit_specs.py`, every run)
  stopped the job, so the steps after it (zero-heap check, dashboard, PR comment) never ran and a
  red run said nothing new. CI built only the host: no E906 or Pico image existed in CI, so the
  firmware size graph was fed only by records someone made by hand.
* **Requirement (jobs)**: `.github/workflows/ci.yml` has independent jobs that run in parallel and
  fail on their own: `firmware-e906`, `firmware-pico`, `host` (one per build: plain, ASan/UBSan,
  TSan), `static`, `docs`, and `report`. The `rtl` job is commented out while FPGA work is paused
  (owner, 2026-11-06), and the report shows it as NOT RUN, never as passed. RTL is not checked in CI
  until the job is restored; `rtl-lint` and `cocotb-regression` still run locally.
* **Requirement (every check runs)**: inside a job, each check step runs even when an earlier one
  failed (`if: ${{ !cancelled() }}`); the job fails if any of them failed. A check that is not yet
  triaged is marked advisory (`continue-on-error: true`) with a comment saying what it waits on.
* **Requirement (firmware)**: `firmware-e906` installs the xPack RISC-V toolchain (cached), builds
  every E906 image with the `e906` preset (the post-build layout and zero-heap checks fail the build,
  [SPEC-E906-MEM-03]), and records sizes with `trac.py size` against the `SRAM_FAST` window.
  `firmware-pico` does the same with the xPack ARM toolchain and Pico SDK 2.3.0; its heap is
  reported, not failed. Both upload the ELF, map file and size records as run artifacts.
* **Requirement (size accounting)**: a target with a `budget_region` in
  `tools/membrowse-targets.json` counts only the sections inside that address window against
  `ram_budget_bytes` and reports the rest as `outside_budget_bytes`. The E906 image spans SRAM
  Space 0 (`SRAM_FAST`, the 192 KB budget) and Space 1 (MicroPython's code, `.sram_c`); adding both
  reported the REPL app as 262 KB against a 192 KB budget when `SRAM_FAST` held 136.6 KB.
* **Requirement (report)**: `report` runs after all jobs, also when they failed. It writes one
  table to the run summary (each job: success / failure / skipped), merges the jobs' size and test
  records, and on `main` publishes them to the GitHub Pages benchmark graphs. CI never commits to
  the repository: the evidence ledger in git is still written from PCs and boards.
* **Verified by**: `host-tests` (`tests/test_trac.py`: budget window), `spec-change-review`; a CI run
  on GitHub (not run from here: the workflow is checked only by building the same commands locally)
* **Implementation Target**: `.github/workflows/ci.yml`, `tools/trac.py`, `tools/trac_lib/size_perf.py`, `tools/membrowse-targets.json`

### `[SPEC-AUDIT-21]` From Code Back to a Requirement (2026-12-29)
* **Why**: `audit_specs.py` and the matrix start at a requirement and look for its code. Nothing started at the code, so 7 source
  files in `targets/` named no requirement and every check passed. `[SPEC-ARCH-14]` was defined twice, and the
  matrix silently kept the second one.
* **Requirement (files)**: `python3 tools/spectrace_matrix.py --check-untagged` fails for a tracked source file under `targets/` without an
  `@impl` or `@verifies` line. Not counted: build files, drawing sources, the ESP-IDF package manifest, and C/C++ files with nothing but comments and includes.
* **Requirement (IDs)**: it fails when two headings define the same requirement ID.
* **Limit**: one tag anywhere in a file is enough, so it does not show that every function has a requirement, or that the requirement
  describes the code well. That is `spec-change-review`. Other directories (`TAGGED_DIRS` in the tool) are not checked yet.
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`), `full-audit`
* **Implementation Target**: `tools/spectrace_matrix.py`, `tools/full_audit.py`, `.github/workflows/ci.yml`

### `[SPEC-AUDIT-22]` Documents Are Linked, and One of Them Is Right (2026-12-29)
* **Why**: `README.md` did not link to the index, so 133 of 177 documents could not be reached from it. 88 links were
  broken, most with a path of another PC. Two documents that called themselves authoritative said the packets are
  big-endian and listed driver functions that do not exist.
* **Requirement (links)**: `python3 tools/spectrace_matrix.py --check-links` fails on a relative link to a missing file, on a `file:` link, and on
  a document that no chain of links from `README.md` reaches. Links into a submodule and links
  in an `engineering_log.md` (it names files that are gone) are not checked.
* **Requirement (one source)**: a fact is stated in one specification; other documents link to it. A document that no longer
  describes the code is deleted (owner, 2026-12-29); git keeps it. It is not marked as old and kept.
* **Limit**: the tool can not see that two documents disagree. That is a review question (`spec-change-review`).
* **Verified by**: `host-tests` (`tests/test_spectrace_matrix.py`), `full-audit`
* **Implementation Target**: `tools/spectrace_matrix.py`, `docs/README.md`

### `[SPEC-AUDIT-16]` Block Diagrams Are SVG, Generated From a Source File
* **Requirement**: a block diagram (boxes joined by arrows or nesting: architecture, dataflow,
  topology, memory layout, pipeline) in any tracked Markdown file is an SVG image, not ASCII or
  box-drawing art in a code fence. The Markdown links it with alt text that says what the diagram
  shows: `![<what it shows>](assets/<name>.svg)`.
* **Requirement (source)**: every such SVG is generated by `tools/render_diagrams.py` from a
  `<name>.diagram.yaml` file next to it (`<doc dir>/assets/`). The YAML is the source that gets
  edited and reviewed; the SVG is committed so GitHub and other viewers show it without a build
  step. Hand-drawn article illustrations that predate this rule (`docs/articles/*/assets/*.svg`)
  are left as they are.
* **Requirement (style)**: one shared style: an explicit background so the image reads in light and
  dark viewers, real `<text>` (searchable, diff-able), `<title>` and `<desc>` for screen readers,
  no external fonts, images or scripts.
* **Requirement (timing and behaviour)**: timing diagrams (who does what, when: ISR -> ring ->
  dispatcher -> coroutine, link handshakes) are Mermaid UML `sequenceDiagram`s; lifecycles and
  modes are Mermaid `stateDiagram-v2`. GitHub renders both natively, so they stay in the
  Markdown. Mermaid `flowchart`s that are really block diagrams may stay until they are touched.
* **Requirement (what stays text)**: directory trees, register bit layouts, packet byte layouts,
  terminal output, tables and sketches of a physical face (a round instrument, a connector) stay
  as text. Files that agents load as instructions (`AGENTS.md`, `CLAUDE.md`, `GEMINI.md`,
  `.agents/rules/`, `.agents/skills/`) use numbered lists instead of drawings, because an agent
  reads them as text and cannot see an image. A code fence that the check below flags but is one of these carries
  `<!-- ascii-ok: <reason> -->` on the line above it.
* **Requirement (check)**: `python3 tools/render_diagrams.py --check` exits 1 when (a) an SVG
  differs from what its YAML renders (stale or hand-edited), or (b) a tracked Markdown file has a
  code fence with a box corner (`┌`, `╔`, `╭` or an ASCII `+---` corner joined to a `|` side) or
  an arrows-only flow (`▼`, `▲`, or a line holding only `│`) and no `ascii-ok` marker. Fences listed in `tools/ascii_diagram_baseline.txt` are tolerated and the
  list only shrinks (same rule as `[SPEC-AUDIT-14]`).
* **Rationale**: 2026-10-30: 57 ASCII box diagrams in 39 Markdown files broke with proportional
  fonts, wrapped on narrow screens, and could not be restyled together; the project owner asked
  for SVG block diagrams in the specs and docs. The first scan matched box corners only and
  missed an arrows-only flow drawing; the conversion agents found it, and the check now matches
  arrow glyphs as well.
* **Verified by**: `doc-diagrams` (`tests/test_render_diagrams.py`)
* **Implementation Target**: `tools/render_diagrams.py`, `tools/ascii_diagram_baseline.txt`, `.agents/skills/doc-diagrams/SKILL.md`, `tools/spectrace_matrix.py` (`*.diagram.yaml` counts as docs, not code)

### `[SPEC-AUDIT-01]` Module-Scoped Audit Inputs
* The default audit scope MUST be the current staged, unstaged, and untracked
    changes; it MUST NOT recursively audit unrelated targets or generated output.
* `--path <module>` MUST audit only the explicitly selected module path and its
    Markdown and production source files. `--related-path <path>` MAY be repeated
    to add associated tests or shared-interface contracts stored elsewhere. Linux
    host sources are excluded from default and `--all` scans; selecting
    `targets/linux` explicitly is the opt-in to audit that target.
* `--base-ref <ref>` MUST add the committed merge-base diff against `<ref>` to
    the working-tree changes. `--all` MUST remain an explicit sweep of maintained
    project modules and MUST prune build, vendor, and generated-output directories.
* Requirement-tag indexing MUST use maintained production source roots and MUST
    not load generated Buildroot/kernel/toolchain trees.
* **Verified by**: `host-tests` (`tests/test_adversarial_invariants.py`)

### `[SPEC-AUDIT-02]` Bounded AI Review Context
* The audit CLI MUST be able to emit an AI-review prompt containing the selected
    module scope, relevant spec/source/test paths, and review instructions for
    severity-ranked, evidence-backed findings. It MUST NOT claim that static
    checks prove correctness or replace module tests and human review.
* AI review MUST stay within the selected module unless cross-module interfaces
    are named as dependencies; unrelated Linux host code MUST NOT be pulled into
    the context by default.
* **Verified by**: `host-tests` (`tests/test_adversarial_invariants.py`)

### `[SPEC-AUDIT-03]` Foldable Audit Tool Sections
* The Python audit tool MUST group its CLI, scope selection, and invariant stages
    with named VS Code-recognized folding regions so maintainers can navigate each
    audit stage independently.
* **Verified by**: `host-tests` (`tests/test_adversarial_invariants.py`)

### `[SPEC-AUDIT-05]` Canonical Cross-Agent Review Command
* Copilot, Antigravity, and terminal users MUST share one repository command for
    the module review workflow: `python3 tools/spectrace.py --review`.
* The command MUST accept the module path, repeatable related test/contract paths,
    an optional Git base ref, and explicit full-sweep/Linux opt-ins. It MUST invoke
    the same scoped invariant auditor and preserve its exit status.
* The command MUST emit the bounded AI-review prompt by default; disabling the
    prompt MUST NOT skip static checks. Agent-specific prompts and rules MUST call
    this same command rather than implementing competing audit logic.
* **Verified by**: `host-tests` (`tests/test_adversarial_invariants.py`)

```mermaid
flowchart LR
        Change[Changed files or explicit module] --> Scope[Scoped file selection]
        Scope -->|Exclude by default| Noise[Linux host and generated/vendor trees]
        Scope --> Static[Static invariant checks]
        Scope --> Prompt[Bounded AI review prompt]
        Static --> Review[Module report with test pointers]
        Prompt --> Review
```

### Stage 4: Autonomous Closed-Loop Learning Gate
When a test fails, a bug is discovered, or an adversarial audit fails, SpecTrace categorizes the issue:

1. **Category A: Implementation Deviation**
   * *Diagnosis*: The specification was correct, but the AI or developer wrote code violating the spec.
   * *Resolution*: Correct the C++ code, ensure `// @impl` matches, and re-run audits.

2. **Category B: Specification Defect / Missing Invariant**
   * *Diagnosis*: The code obeyed the spec, but the spec failed to anticipate a hardware reality (e.g., DMA FIFO overrun on high-rate bursts, cache coherency between RISC-V and ARM, interrupt race).
   * *Resolution*:
     1. **Log in Episodic Memory**:
        ```bash
        python3 tools/log_mistake.py \
          --title "DMA FIFO overrun on 8kHz IMU burst" \
          --target "asp_router" \
          --spec "docs/DESIGN_SPECIFICATION.md" \
          --tag "SPEC-ROUTER-DMA-002" \
          --append
        ```
     2. **Update the Spec FIRST (`SPECIFICATION.md`)**: Add the missing hardware invariant or dataflow constraint.
     3. **Update Agent Rules (`AGENTS.md` / `.agents/rules/`)**: If the defect represents a class of architectural traps that future AI agents might repeat, add an explicit invariant rule.
     4. **Implement Code**: Implement the solution adhering to the updated spec.
     5. **Verify Zero Drift**: Run `audit_specs.py` and `run_adversarial_audit.py`.

### Stage 5: Full Round-Tripping (Bidirectional Spec <-> Code Synchronization)

What happens when engineers design in Markdown first, or write C++/RTL code first?

In traditional systems engineering, bidirectional synchronization is nonexistent: either code drifts from stale specs, or specs block developers from writing code. SpecTrace solves this with **Full Round-Tripping** orchestrated by `tools/spectrace.py`:

```mermaid
flowchart LR
    subgraph SpecDomain ["Specification SSOT (Markdown)"]
        SPEC["SPECIFICATION.md<br>[SPEC-*] Requirements"]
    end

    subgraph RoundTripEngine ["SpecTrace Engine (tools/spectrace.py)"]
        FSYNC["Forward Sync (--to-code)<br>Scaffolds @impl stubs into C++/RTL"]
        RSYNC["Reverse Sync (--to-spec)<br>Synthesizes [SPEC-*] from code"]
        STATUS["Audit & Parity Matrix<br>(--status / --roundtrip)"]
    end

    subgraph CodeDomain ["Freestanding C++20 / RTL Domain"]
        CODE["Source Files (*.hpp, *.cpp, *.sv)<br>// @impl [SPEC-*]"]
    end

    SPEC -->|Forward Sync| FSYNC -->|Injects Stubs| CODE
    CODE -->|Reverse Sync| RSYNC -->|Appends Specs| SPEC
    SPEC <--> STATUS <--> CODE
```

#### 1. Inspect Synchronization Status
Displays the real-time bidirectional matrix comparing requirements in `SPECIFICATION.md` against active code implementations:
```bash
python3 tools/spectrace.py --status
python3 tools/spectrace.py --spec apps/gps_imu_app/SPECIFICATION.md --status
```

#### 2. Forward Synchronization (Spec -> Code)
When new requirements are authored in Markdown, SpecTrace discovers their `* **Implementation Target**:` and automatically injects matching `// @impl [SPEC-*]` tags and function stubs into the target files:
```bash
# Preview code injections (default without --apply):
python3 tools/spectrace.py --to-code

# Commit code injections:
python3 tools/spectrace.py --to-code --apply
```

#### 3. Reverse Synchronization (Code -> Spec)
When a programmer writes new C++ methods, device drivers, or register maps first, SpecTrace extracts their contracts, docstrings, and signatures, pushing formal requirement blocks back into `SPECIFICATION.md`:
```bash
# Preview spec additions (default without --apply):
python3 tools/spectrace.py --to-spec

# Commit spec additions:
python3 tools/spectrace.py --to-spec --apply
```

#### 4. Full Two-Way Round-Trip Reconciliation
Reconciles both directions atomically in a single pass, ensuring 100% bidirectional parity across specifications and code:
```bash
python3 tools/spectrace.py --roundtrip --apply
```

---

## 4. Why AI Semantic Review Beats Traditional Static Analysis

Traditional code quality tools (Clang-Tidy, Cppcheck, SonarQube, Coverity) analyze **AST syntax and language grammar**. While necessary for catching null pointer dereferences or unused variables, static analysis is **architecturally blind**:

| Capability | Traditional Static Analysis (Linters) | Human Code Review | **SpecTrace AI Adversarial Review** |
| :--- | :--- | :--- | :--- |
| **Architectural Intent** | ❌ Blind to specifications and design patterns | ⚠️ Inconsistent; misses subtle edge cases | ✅ Compares code directly against `SPECIFICATION.md` |
| **Concurrency Invariants** | ❌ Checks syntax; cannot evaluate cooperative coroutine pacing | ⚠️ Hard to trace without dynamic execution | ✅ Audits primary-paced channels, zero spinloops, yield symmetry |
| **Cross-Layer Parity** | ❌ Operates inside a single translation unit | ⚠️ Difficult across heterogeneous CPU/FPGA code | ✅ Validates 64B TLP framing, CTF schemas, and bus flushes |
| **Bidirectional Sync** | ❌ Emits error messages only | ❌ Manual editing required | ✅ Autonomously pushes code back to spec (`--to-spec`) |
| **Episodic Learning** | ❌ Amnesic; flags the same error without learning | ⚠️ Knowledge trapped in reviewers' heads | ✅ Chronicles root causes into `engineering_log.md` |

---

## 5. Architectural Comparison Matrix

| Dimension | NASA / DO-178C Traditional | Traditional Static Analysis | Standard AI ("Vibe Coding") | **SpecTrace (AbstractX)** |
| :--- | :--- | :--- | :--- | :--- |
| **Source of Truth** | Word/DOORS documents (slow) | Language AST / Lint config | Ephemeral chat prompts | Markdown Specifications (`SPECIFICATION.md`) |
| **Semantic Review** | Human peer review committees | Regex / Syntax rules only | Agent reviews own code (echo chamber) | **Multi-Stage Adversarial Critic (`spectrace.py --audit`)** |
| **Traceability** | Manual compliance spreadsheets | Zero specification awareness | Zero traceability | **Automated `[SPEC-*]` $\leftrightarrow$ `// @impl` checks** |
| **Velocity** | Weeks/months per revision | Seconds, but shallow syntax | Seconds, but breaks architecture | **Seconds, with deep architectural verification** |
| **Round-Tripping** | ❌ None (Specs rot) | ❌ None | ❌ None | **✅ Full Two-Way Round-Trip (`spectrace.py --roundtrip`)** |
| **Defect Memory** | Static bug tracker (Jira) | None | Forgotten when context clears | **Episodic Learning (`engineering_log.md`)** |

---

## 6. Continuous SpecTrace Embedded Dashboard & Observability

Just as **Static Memory Footprint Tracking** (`tools/track_memory_footprint.py`) continuously monitors `.text`, `.rodata`, `.data`, and `.bss` allocations commit-by-commit to prevent RAM/Flash bloat, AbstractX applies this exact continuous tracking paradigm to **Specification Parity and Invariant Verification**:

```text
==============================================================================
 AbstractX SpecTrace Embedded Dashboard & Verification Matrix
==============================================================================
 Commit:  4a25c32 (main) - fix: finalize E906 and Zynq integration review
 Timestamp: 2026-10-09T15:45:47+00:00
------------------------------------------------------------------------------
 Specification Parity:    25 / 25 specs (100.0%) [● Stable]
 Adversarial Invariants:  8 / 8 passed [PASS] [● Stable]
 Test Suite Runtime:      235.1 ms (+25.8 ms vs prev)
 Dynamic Heap Budget:     0 B (Verified Freestanding)
------------------------------------------------------------------------------
 Trend Verdict:           STABLE - All invariants and specifications preserved (100% parity).
==============================================================================
```

### Answering: *"Are We Getting Better Over Time?"*
Executed via `python3 tools/track_quality_trends.py`, the embedded dashboard engine:
1. **Aggregates Specification Metrics**: Measures total requirements, implemented count, and drift count commit-over-commit.
2. **Measures Invariant Regressions & Execution Speed**: Runs the adversarial invariant test suite, recording test counts and suite runtime in milliseconds.
3. **Ingests Embedded Static Memory Metrics**: Ensures zero dynamic heap violations ($0\text{ B}$ heap) and SRAM/Flash boundaries across target ELF binaries.
4. **Maintains Historical Time Series**: Emits `tools/visualizer/quality_trends.json` for rendering in AbstractX Studio.
5. **Evaluates Trend Direction**: Automatically flags whether changes `IMPROVED`, remained `STABLE`, or `REGRESSED`.
6. **Maintains Living Git Profile**: Updates `docs/verification/RUNNING_PROFILE.md` with ASCII gauges and Mermaid charts.

---

## 7. Tooling Reference

* `tools/spectrace.py`: Master CLI for full round-trip synchronization, status reporting, and adversarial audits.
* `tools/track_quality_trends.py`: SpecTrace Continuous Quality & Embedded Observability Dashboard.
* `tools/track_memory_footprint.py`: Static RAM/Flash section footprint & zero-heap symbol auditor.
* `tools/sync_code_to_spec.py`: Reverse-sync engine pushing new C++/RTL functions and contracts back into specifications.
* `tools/audit_specs.py`: Bidirectional grand traceability checker.
* `tools/run_adversarial_audit.py`: 6-stage adversarial invariant analyzer.
* `tools/log_mistake.py`: Automated generator and logger for `engineering_log.md`.
* `tools/create_app_spec.py`: Scaffold new applications with compliant `SPECIFICATION.md`.
* `tools/render_diagrams.py`: Renders `*.diagram.yaml` block diagrams to SVG and flags ASCII box art in Markdown (`[SPEC-AUDIT-16]`).

---

## 8. Architectural Positioning: HW/SW Co-Design & EDA Toolchains

Recent EDA initiatives (such as AMD Vivado AI research and Synopsys.ai Copilot) explore *"RAG-based knowledge bases to assist Agentic AI"* in digital hardware design. Commercial EDA tools excel at deep silicon compilation, technology mapping, timing closure, and hardware DRCs.

SpecTrace complements these EDA engines by addressing the critical **hardware/software systems boundary**:

1. **Deterministic Symbolically-Anchored Knowledge Base (SSOT / MBSE)**:
   Replaces fuzzy text chunking with structured, machine-parseable Markdown specifications (`[SPEC-*]`), memory maps, and register schemas that unify firmware and RTL.
2. **Bi-directional Requirement Traceability (RTM)**:
   Complies with DO-178C and DO-254 standards via `// @impl [SPEC-*]` source tags verified continuously across both C++20 software and SystemVerilog RTL by `tools/audit_specs.py`.
3. **Shift-Left Formal Policy Gating (SL-FPG)**:
   Catches interface drift, 0-heap violations, and 64B wire framing defects in < 250 ms before initiating synthesis or simulation runs.
4. **Reflexive Closed-Loop Learning (Actor-Critic-Chronicler)**:
   Enforces that specifications and episodic memory (`engineering_log.md`) are hardened *first* upon any silicon or interface defect.

*(For detailed architectural breakdown and comparison matrix, see [Deterministic HW/SW Co-Design: Structuring Knowledge Bases for Agentic AI in FPGA & Embedded Systems](./articles/AGENTIC_AI_AND_RAG_COMPARISON.md).)*

