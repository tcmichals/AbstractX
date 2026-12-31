---
name: profile-report
runs_on: host
verifies: "Live runtime status ([SPEC-TRACE-08]), PC-sampling profiler ([SPEC-TRACE-09]), and timeline spans ([SPEC-TRACE-10]) decoded from CTF streams."
description: "Diagnoses stalls, latency spikes, and CPU load using AbstractX's own live profiler and timeline report tool (tools/profile_report.py) before writing test programs (AGENTS.md §10.12)."
---

# Skill: profile-report

**What it verifies**: CPU utilization, task run times, IRQ/driver events, profiler hotspots, and timeline spans from AbstractX CTF trace data (`[SPEC-TRACE-08]`, `[SPEC-TRACE-09]`, `[SPEC-TRACE-10]`).

## How to run

```bash
python3 tools/profile_report.py --elf <path/to/firmware.elf>
```

For headless decoding tests:

```bash
pytest tests/test_runtime_stats_decode.py tests/test_event_streams_decode.py
```

## Pass criteria

* Report prints real decoded counters/hotspots from the CTF stream (before and after any fix).
* Never substitute invented timing numbers or ad-hoc benchmark scripts when the profiler already captures the path (`AGENTS.md §10.12`).

## Evidence

Before/after `profile_report.py` output in the commit message or `engineering_log.md`.
