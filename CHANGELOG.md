# Changelog

## Unreleased

- Audio crackle: the AAudio buffer request was the stream minimum (`burst * 2`), so any callback stall became an xrun. The stream now asks for a 4x-burst floor (`GR_AUDIO_BUZZ` overrides), each port's ring buffer is roughly doubled (~45 ms) so a pacing stall drops samples less often, and ring overruns plus the accepted buffer size and xrun count are logged for diagnosis.
- The share log now records the first skip for every missing-shader program pair (`SKIP missing shader module`), so a driver that fails to compile a shader stops hiding the cause behind `GXM_SKIP_MISSING`.
- gheap OOM warnings are diagnosed: the 5 missing `sceClibMspace*` imports are implemented (both `mspace_*` NID prefixes registered), per-heap OOM diagnostics rate-limit the log, and `MspaceMallocStats`/`IsHeapEmpty`/`MallocUsableSize` are wired. Allocator strategy deferred until device logs show the failure mode.
- Green artifacts: `GXM_SENTINEL=1` clears every non-continued color pass to magenta so fb-fetch never-written regions are visible; `GXM_FBFETCH=A|B` selects the path at runtime; the path is logged at init.
- Dialogue flash: rate-limited `ring: overrun` / `ring: all slots in flight` logs, plus a 512-entry draw ring (`GXM_DRAWLOG=1`). Leading hypothesis: the 0.35 s captured-frame UI hold (`g_cap_t`).
- Recompiler gaps documented (3 unsupported CP2 instructions + 1 unresolved indirect jump → `rt_call`); regen steps in `recomp/README.md`.
- Performance CSV adds `cpu_time_ms_per_frame` (per-frame CPU time), `cpu_freq_mhz_per_core` (per-core `scaling_cur_freq`), `thermal_zones_celsius` (raw thermal zone readings) and `run_meta` (device, Android release, app version) — the measurement gaps closed before the 60 fps plan (issue 6).
- New docs: `meta/rp5_verification.md` (RP5 test protocol, M1–M7, CSV fields, log greps) and `meta/rp5_60fps_plan.md` (prioritized path to locked 60 fps).
- 60 fps timing audit (issue 4): the patch manifest verifies 227/227 entries (5 stage-1 `data32` + 222 stage-2 `thumb_insn`, 0 rejected); a 14-item manual test checklist mapping every `meta/timing.md` hazard to an RP5 test is in `meta/rp5_verification.md`. Device playthrough pending; stale "219" counts fixed in `PROGRESS.md` and `meta/rp5_60fps_plan.md`.

## [PC builder 0.1.1](https://github.com/notquite28/gravity-rush-recomp/releases/tag/pc-builder-v0.1.1) - 2026-12-06

- Refreshed the source download and quick-start guide for Android bootstrap 0.3.9, including Windows setup through WSL 2.
- The same builder took 7m 36s with the 0.3.9 APK, down from 10m 44s with 0.3.8 on the same Ryzen 7 7700. The guest library and all 617 shaders were byte-identical. Compiled ZIPs must match the APK on the phone.
- This is a source-only release. The builder code is unchanged from 0.1.0, and no new Android APK is required.

## [0.3.9](https://github.com/notquite28/gravity-rush-recomp/releases/tag/bootstrap-v0.3.9) - 2026-12-06

Android version code: `12`.

- Faster first Play. Android builds both frame rates using one function discovery pass and two compiler workers. A Retroid Pocket 6 cold build took 15m 18s, compared with about 22m on an earlier build. Both frame rates and all 617 shaders are still built.
- The same Linux PC builder v0.1.0 took 7m 36s with the 0.3.9 APK, down from 10m 44s with 0.3.8 on a Ryzen 7 7700. Use the same APK version on the PC and phone.
- Install over 0.3.8 to keep imported game data, settings, and saves. First Play automatically rebuilds the guest library once and reuses a compatible shader cache.

## [PC builder 0.1.0](https://github.com/notquite28/gravity-rush-recomp/releases/tag/pc-builder-v0.1.0) - 2026-12-06

- Added a Linux desktop builder for private Android bootstrap import ZIPs. Use an owned PKG and matching license with a local key bundle, or start from an already decrypted dump. Run it with `uv` and import the ZIPs before the first Play to skip compilation on the phone.
- A Ryzen 7 7700 built the guest and all 617 shaders in 10m 44s. The OnePlus cold build took about 47m 12s in the same comparison. The OnePlus imported the PC-built cache and booted without recompiling.
- This source-only release works with Android bootstrap 0.3.8. No new APK or Android update is required.

## [0.3.8](https://github.com/notquite28/gravity-rush-recomp/releases/tag/bootstrap-v0.3.8) - 2026-12-05

Android version code: `11`.

- Fixed the opening camera and post-fall scenes running roughly twice as fast at 60 fps. Both intervals now match 30 fps on the Retroid Pocket 6, and the prerecorded movie still plays at the same speed.
- Choose Off, Minimal, Medium, or Full for the performance overlay in the launcher or in-game cog. All visible modes keep the same diagnostic CSV. Off stops sampling.
- Update in place to keep imported data and saves. The first **Play** after updating from 0.3.7 rebuilds game code and translates shaders again.

## [0.3.7](https://github.com/notquite28/gravity-rush-recomp/releases/tag/bootstrap-v0.3.7) - 2026-12-05

Android version code: `10`.

- Download and install bootstrap updates from **App → Check for updates**. The launcher verifies the APK before opening Android's installer for confirmation. Install the first updater-enabled build manually over 0.3.6.
- A failed download clears the old release offer so the next attempt checks GitHub again. If Android stops the launcher before installation, reopen it and download the update again.
- The performance overlay shows frame pacing, 1% low FPS, and the active Vulkan driver. GPU work is shown separately from the full queue span. Performance CSV exports include 1% low FPS and both GPU measurements.
- The performance sampler keeps a full five-second window at 120 fps in experimental builds. The public bootstrap still offers only 30 and 60 fps.
- The in-game settings cog is smaller and more translucent, with the same touch target.

## [0.3.6](https://github.com/notquite28/gravity-rush-recomp/releases/tag/bootstrap-v0.3.6) - 2026-12-05

Android version code: `9`.

- A permanent top-right cog opens the in-game menu without a long Back gesture. Recenter and Share Log moved into the menu.
- Install over the existing bootstrap to keep game data, saves, settings, and compatible 0.3.5 game and shader caches.
- The 60 fps in-engine cutscene timing bug remains. Use 30 fps pending a fix.
