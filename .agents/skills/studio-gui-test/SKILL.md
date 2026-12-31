---
name: studio-gui-test
runs_on: host
verifies: "AbstractX Studio workbench, plugin SDK lifecycle, docking/pop-out, CRC verification, and clickable Dear ImGui behaviour ([SPEC-STUDIO-01], [SPEC-STUDIO-04], [SPEC-STUDIO-06], [SPEC-STUDIO-16])."
description: "Verifies AbstractX Studio SDK logic and clickable Dear ImGui widgets headless via pytest and Dear ImGui Test Engine. Run when changing tools/visualizer/ or plugin SDK hooks."
---

# Skill: studio-gui-test

**What it verifies**: Studio telemetry ingestion, CRC32 verification, MemBrowse status handling, external plugin SDK loading/lifecycle (`on_init`, `on_tlp_packet`, `render_ui`, `render_menu_items`, `on_shutdown`), and real click-driven Dear ImGui behaviour (`[SPEC-STUDIO-01]`, `[SPEC-STUDIO-04]`, `[SPEC-STUDIO-06]`, `[SPEC-STUDIO-16]`).

## How to run

```bash
pytest tests/test_visualizer_sdk.py
xvfb-run -a pytest tests/test_studio_gui_clicks.py
```

## Pass criteria

* `tests/test_visualizer_sdk.py` passes with exit 0.
* `tests/test_studio_gui_clicks.py` passes under `xvfb-run` with exit 0 (report SKIPPED if `xvfb-run` or `imgui_bundle` is unavailable).

## Evidence

pytest summary line in the commit message.
