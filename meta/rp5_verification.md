# RP5 verification checklist (Retroid Pocket 5)

Target device: Retroid Pocket 5 — Snapdragon 865, Adreno 650, Vulkan.
Protocol: one run per configuration, 60 s free-roam after the opening, device warm
(never first launch after boot). All claims below are hypotheses until measured;
no numbers are invented here.

## How to build

1. Install the standard APK (or rebuild: `android/` — see [BUILD.md](../BUILD.md)).
2. Runtime-only changes (gxm, core) ship in the same APK; no new import is
   needed for issues 1–3, but a guest rebuild is required only when
   `tools/patches60.py` or the recompiler output changes.
3. After install, delete the old logcat: `adb logcat -c`.

## Log lines to grep

| Line | Meaning |
| --- | --- |
| `imports: N/M game imports implemented` | baseline import count |
| `UNIMPL ...sceClibMspace*` | mspace import still missing (was 5) |
| `sceClibMspaceCreate(%08x, %x) cap %u MB` | heap creation, capacity |
| `gheap mspace(…): OOM #` | per-heap OOM (rate-limited); note used/capacity/max_free |
| `libc: heap %08x size %u MB` | heap size sanity |
| `missing function 0x...` | unresolved indirect target not in the function table |
| `trap at` | unsupported instruction executed (expect: none for issue 5) |
| `framebuffer fetch path: A\|B` | fbf path selected at init |
| `ring: overrun` | ring-buffer stall (rate-limited; first 8, then every 1024th) |
| `ring: all slots in flight` | ring alloc failure (rate-limited) |
| `drawlog:` | last-512-draw dump (needs `GXM_DRAWLOG=1`) |

## Environment knobs

`GXM_SENTINEL=1`, `GXM_FBFETCH=A|B`, `GXM_DRAWLOG=1`, `GXM_HAZARD_TRACKING=1`,
`GXM_SCALE`/`GR_SCALE`, `GR_FRAMERATE`, `GXM_PRESENT_MODE`, `GXM_VALIDATION`.
Set via `adb shell setprop` (needs a rooted/debuggable build) or the launcher's
args path; see [meta/android_build.md](android_build.md).

## CSV export

In-game cog → **Share performance CSV**. The file is
`cacheDir/performance/gravity-rush-performance.csv` (1 MiB cap, replaced on the
next run). Columns: `elapsed_ms, presented_fps, mean_frame_interval_ms,
cpu_time_ms_per_frame, process_cpu_percent_one_core, game_pss_mib,
system_available_ram_mib, battery_temp_c, android_thermal_status,
system_used_ram_mib, system_total_ram_mib, soc_temp_c, gpu_busy_percent,
gpu_clock_mhz, gpu_max_clock_mhz, game_kgsl_kernel_mib,
gpu_queue_elapsed_ms_per_frame, gpu_timestamp_coverage_ms_per_frame,
one_percent_low_fps, vulkan_driver, cpu_freq_mhz_per_core,
thermal_zones_celsius, run_meta`.

## M1 — Baseline (1× System 60 fps)

- Config: 60 fps, `GXM_SCALE=1`, System driver, no overlay sampling.
- Run: 60 s free-roam after the opening cutscene, device warm.
- Pass: median `presented_fps` ≥ 59.5, `one_percent_low_fps` ≥ 55.
- Record: CSV + logcat (grep table above).

## M2 — 0.75× scale

- Config: `GXM_SCALE=0.75` (or `GR_SCALE=0.75`), System driver, 60 fps.
- Pass: same as M1; the point is to measure the GPU-bound headroom.

## M3 — GPU-vs-CPU bound

- Config: same as M1. Read `gpu_busy_percent` and
  `gpu_queue_elapsed_ms_per_frame` from the CSV.
- Pass/record: classify as GPU-bound (busy ≥ 90%) or CPU-bound (< 70%) with
  evidence, not assumption.

## M4 — Driver comparison

- Config: System vs Turnip v27 R2, 1×, 60 fps, same scene.
- Pass: record both CSVs; the faster driver wins only if 1% low is also
  better.

## M5 — Green artifacts (A/B + sentinel)

- Config 1: `GXM_FBFETCH=B`, `GXM_SENTINEL=1`, 1×, 60 fps — screenshot any
  frame with magenta regions: those regions are never written by the game
  (fbf input-attachment reads stale/undefined content there).
- Config 2: `GXM_FBFETCH=A`, same run — compare artifacts.
- Pass: A and B produce identical images on the checked frame; either one
  removes the green artifacts. Record which path wins on Adreno 650.

## M6 — Sustained 15 minutes

- Config: M1, no thermal throttling intervention, 15 min.
- Pass: `android_thermal_status` ≤ 3 (moderate) after 15 min and 1% low ≥ 55
  for the last 5 min; record the throttle curve from the CSV.

## M7 — Pacing vs throughput

- Config: M1 with `GXM_PRESENT_MODE` at each of MAILBOX / IMMEDIATE / FIFO
  (logged at init), 60 fps.
- Pass: median fps ≥ 59.5 on the chosen mode; record variance (jitter) of
  `mean_frame_interval_ms` per mode.

## Manual test checklist (issue 4, 60 fps audit)

Run once at 60 fps after M1 passes (device warm, same scene sequence).
Each item maps to a hazard in [meta/timing.md](timing.md) §5/§6 and the patch
manifest ([meta/patches_60fps.md](patches_60fps.md)); record pass/fail and a
note in the CSV-adjacent log or `meta/shots/`.

| # | Hazard (timing.md ref) | Test | Pass criterion |
| --- | --- | --- | --- |
| 1 | Master dt + Hz + tick step (§5.1 rows 2–4) | Free-roam camera + Kat movement | Movement/rotation speeds feel identical to the 30 fps reference; no 2× or ½× drift |
| 2 | Havok step, cloth, ragdoll (§6.2) | Kat's scarf/hair in wind; a fall with ragdoll | No visible spring jitter or over-stiff cloth; landing pose same as reference |
| 3 | Screen fades + UI fader (§5.1 Screen Fades) | Area transition, menu open/close | Fade durations equal the 30 fps reference (not 2× faster) |
| 4 | HUDFatal QTE windows (§5.1 Boss HUDFatal) | A boss finisher QTE | QTE window duration matches reference; no instant fail |
| 5 | Timer ×30→×60 conversions (§5.1 Challenge Timer) | Challenge mission stopwatch + countdown | Stopwatch advances at the same rate; countdown reaches 0 at the same time |
| 6 | Lua `wait(N)` + task delays (§5.1, §6.1) | A scripted event with `Fn_Common_Wait` (e.g. a mission beat) | Event beats fire at reference wall-clock times |
| 7 | Lua `for i = 0, sec*30 do wait() end` helpers (§6.1) | Mission banner / caption display | Banner/caption display time ≈ reference (coroutine resumes after 0.5·sec) |
| 8 | Airborne sideways damping (§5.1) | Opening cutscene fall into the next gravity volume | Kat reaches the volume at the reference time (the `0x811a4d54` vsqrt fix) |
| 9 | Polydemo clock (`0x810efb12`) | Opening 3D polygonal demo | Demo clock advances 1,250 ticks/frame; no fast-forward |
| 10 | Projectile speed/homing scale (§2b projectile) | Cannon / sky-enemy bullets | Bullet travel and homing match reference speeds |
| 11 | BGM ducking + ComicDemo throttle (§6.3) | A comic cutscene; a BGM duck moment | Cosmetic only; note any visibly off transition (expected ~0.25 s sub-clips) |
| 12 | Audio sync (SoundTick optional patch) | Any cutscene with dialogue | No audible drift or envelope clicks vs the 30 fps reference |
| 13 | Input repeat (frame-scaled) | Hold a direction in free-roam | Repeat rate matches reference; no double-speed menu scroll |
| 14 | Gravity-shift + camera lerps (§5.1 master dt) | Full gravity shift + camera follow | Shift distance and camera catch-up match reference |

Already verified on desktop: opening timing (`0x810efb12` + airborne damping,
[meta/fps60_status.md](fps60_status.md)); 227/227 patch entries verified with 0
rejects. The 120 fps set is generated but not replayed.
