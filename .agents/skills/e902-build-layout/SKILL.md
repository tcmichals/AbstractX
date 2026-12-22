---
name: e902-build-layout
runs_on: host
verifies: "The E902 firmware cross-builds, fits its SRAM window and links no heap ([SPEC-E902-MEM-01])."
description: "Check skill. The E902 (A733) firmware cross-builds, every load segment fits its SRAM window and no heap is linked ([SPEC-E902-MEM-01]). Run when a requirement names this skill in its Verified by line or a change touches what it checks."
---

# Skill: e902-build-layout

## How to run

```bash
cmake --preset e902
cmake --build build_e902 -j
```

## Pass criteria

Build succeeds; every segment prints `[ok]`; the heap check passes.

## Evidence

`size` output in the commit message. This proves the image links, not that it runs on the board.
