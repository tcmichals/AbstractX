---
name: boundary-enforcement
runs_on: host
verifies: "Checks that include/abstractx/ contains no concrete off-chip peripheral driver filenames and that legacy root drivers/ does not exist ([SPEC-ARCH-01], [SPEC-ARCH-12])."
description: "Check skill. Verifies architectural layer boundaries enforced by tools/audit_boundaries.py: prohibits concrete peripheral driver headers in include/abstractx/ and checks legacy root drivers/ is absent. Run when adding, moving, or refactoring drivers or framework headers."
---

# Skill: boundary-enforcement

**What it verifies**: `tools/audit_boundaries.py` checks that `include/abstractx/` filenames contain no concrete off-chip peripheral drivers (`icm42688p`, `qmc5883l`, `ublox`, `bmp388`, etc.) and that the legacy root `drivers/` directory does not exist (concrete prototype drivers belong in `applib/`, AGENTS.md §14). Note: `src/`, `targets/`, and `rtl/` are reviewed manually / via `audit_interfaces.py`.

## How to run

```bash
python3 tools/audit_boundaries.py
```

## Passing criteria

* Output displays `[PASS] Core framework is 100% pure! Zero concrete peripheral drivers in core.`.
* Exit code is `0`.
