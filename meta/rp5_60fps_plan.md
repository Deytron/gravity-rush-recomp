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
| E | 60 fps audit: `tools/patches60.py` (219 entries) vs `meta/timing.md` hazard list | correctness of the 60 fps mode | manual checklist |

## C. Measurement gaps to close first (issue 6)

The CSV (`android/app/src/main/java/com/gravityport/app/GamePerformance.java`)
already records fps, intervals, 1% low, GPU work/queue spans, thermal status,
Vulkan driver and KGSL allocations. Missing, to add:

- per-core CPU frequency (per-cluster max is enough; `/sys/devices/system/cpu/cpu*/cpufreq/scaling_cur_freq`),
- GPU frequency (already `gpu_clock_mhz` — verify it is real on Adreno 650),
- raw thermal zones (`/sys/class/thermal/thermal_zone*/temp`),
- per-frame CPU time (process CPU percent is 1-core normalized; add a per-frame
  `rt_time_us()` delta in the guest or a native sampler),
- comparable-run metadata: device, driver, scale, frame rate, cache key, APK
  version — one header line or a sidecar so runs are comparable.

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

`tools/patches60.py` (219 verified entries + `SANCTIONED_REWRITES`) vs
`meta/timing.md` hazard list: physics, fades, QTE, timers, camera lerps,
gravity-shift, audio sync, input repeat. Manual test checklist in
[meta/rp5_verification.md](rp5_verification.md).

## Decision rule

A change ships when it raises the median or 1% low without lowering the other,
on the same scene, same driver, same cache. Ties go to the simpler change.
