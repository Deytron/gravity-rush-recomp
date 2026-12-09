# RP5 path to locked 60 FPS — prioritized

Target: Retroid Pocket 5 (SD865, Adreno 650, Vulkan) at 1080p, 60 fps, no
correctness regressions. Each step is measured before the next one is taken.
Current branch: issues 1–3 + 5 instrumented (see [PROGRESS.md](../PROGRESS.md)).

## Priority order

| # | Step | Why first | Measure |
| --- | --- | --- | --- |
| A | M1 baseline + CSV (M1–M3) | everything else is unmeasured | median/1% low, gpu_busy |
| B | GPU work: fbf cost on Adreno, render-pass count, pipeline prewarm, resolution presets | GPU-bound scenes dominate | gpu_busy %, queue spans |
| C | CPU work: generated-code overhead, compiler flags (-O2/-O3, ThinLTO, -mcpu=cortex-a77, PGO), simpleperf, threading | cold builds are ~15 min; flags must not regress the 30 fps path | per-frame CPU time |
| D | Thermals: 15-min sustained | RP5 is a small fanless device | thermal curve, throttle point |
| E | 60 fps audit: `tools/patches60.py` (227 entries: 5 + 222, 0 rejected) vs `meta/timing.md` hazard list | correctness of the 60 fps mode | manual checklist (done offline; device playthrough pending) |

## C. Measurement gaps to close first (issue 6) — DONE

Closed by the CSV diagnostics (commit `7fdc00e`):

- per-core CPU frequency: `cpu_freq_mhz_per_core` (`scaling_cur_freq` per core, cached path discovery);
- GPU frequency: already `gpu_clock_mhz` — verify it is real on Adreno 650 at run time;
- raw thermal zones: `thermal_zones_celsius` (`type=value` pairs for every zone, for cross-checking `soc_temp_c` and `android_thermal_status`);
- per-frame CPU time: `cpu_time_ms_per_frame` (process CPU delta / frames, 5 s window — no guest sampler needed);
- comparable-run metadata: `run_meta` (manufacturer/model, Android release, app versionName); driver, scale and frame rate are already in their own columns / run config.

## B. GPU work items

- Render-pass count per frame (log `S.pass_draws` histogram; `GXM_TRACE=1`
  shows per-pass splits: self-sample / fb-fetch / ring / area).
- fb-fetch cost on Adreno 650: path A vs B (M5) — A uses
  `VK_EXT_rasterization_order_attachment_access`, B a self-dependency with a
  by-region barrier; A is usually cheaper on Adreno.
- Pipeline cache/prewarm: 617 shaders; the persisted cache
  (`pipeline_cache.bin`) covers repeat runs, but the first frame of each scene
  still compiles — consider async pipeline compilation (`GXM_ASYNC_PIPELINES=1`
  exists) or a prewarm pass.
- Resolution presets: benchmark 0.75× / 1× / 1.5× / 2× (M2 + extras). 1× is
  960×544, 2× is 1920×1088 (heavier than the RP5 panel's 1080p).

## C. CPU work items

- Generated-code overhead: `GR_GEN_OPT` is `-O1` today (CMakeLists.txt:28);
  test `-O2`/`-O3` on a single gen TU with simpleperf before committing the
  whole build.
- Flags: `-mcpu=cortex-a77` (RP5), ThinLTO across gen TUs, PGO profile from an
  M1 run — weigh against the ~15 min cold build.
- Threading: `kthread_create` (kernel.c:128-131) stores affinity but does NOT
  apply it to the host thread — check whether applying it changes the
  multi-threaded scenes.

## E. 60 fps audit

`tools/patches60.py` (227 verified entries: 5 stage-1 `data32` + 222 stage-2
`thumb_insn`, 0 rejected) vs
`meta/timing.md` hazard list: physics, fades, QTE, timers, camera lerps,
gravity-shift, audio sync, input repeat. Manual test checklist in
[meta/rp5_verification.md](rp5_verification.md).

Audit status (2026-12-09): the offline half is done — manifest 227/227 verified,
0 rejected; 14-item manual test checklist added to
[meta/rp5_verification.md](rp5_verification.md). The device playthrough of that
checklist is the remaining half.

## Decision rule

A change ships when it raises the median or 1% low without lowering the other,
on the same scene, same driver, same cache. Ties go to the simpler change.
