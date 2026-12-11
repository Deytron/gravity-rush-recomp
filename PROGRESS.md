# Project progress

This derivative starts from [h5nlol/GRportStaticRecomp](https://github.com/h5nlol/GRportStaticRecomp). See [BUILD.md](BUILD.md) for build and device instructions. Keep APKs and private inputs local.

## macOS bootstrap 0.1.0

One local Apple Silicon run on 2026-12-07 used the unpublished, ad-hoc-signed
candidate built from `260b8d5`. An owned PCSA00011 01.01 PKG imported
successfully and continued through the first native build and launch.

| Step | Observed result |
| --- | --- |
| PKG import | Executable verification logged no percentage. The importer returned `result 0: OK` after about 9 seconds, excluding the preceding source downloads and importer build. |
| First build | The recompiler reported 21,114 functions, three unsupported instructions, and one unresolved item. All 617 shaders translated and validated, and `grport` linked and passed the arm64 check. |

## Open issues (2026-12-09)

Working list for the current branch. Ranked plan: (1) gheap OOM, (2) green
artifacts, (3) dialogue flash, (5) recompiler gaps, then diagnostics, GPU, CPU
and thermals work, then the 60 fps audit. The RP5 verification protocol is in
[meta/rp5_verification.md](meta/rp5_verification.md); the prioritised path to a
locked 60 fps is in [meta/rp5_60fps_plan.md](meta/rp5_60fps_plan.md).

| # | Issue | State |
| --- | --- | --- |
| 1 | gheap OOM warnings | Done (diagnosis). The 5 missing `sceClibMspace*` imports are implemented, both `mspace_*` NID prefixes are registered, per-heap OOM diagnostics rate-limit the log, and `cl_MspaceMallocStats`/`IsHeapEmpty`/`MallocUsableSize` are wired. Allocator strategy stays deferred until device logs show high `max_free` (fragmentation) or used≈capacity (true exhaustion). |
| 2 | Transient green artifacts | Instrumented. Fbf path A/B selection is logged at init; `GXM_SENTINEL=1` clears every non-continued color pass to magenta so never-written regions are visible; `GXM_FBFETCH=A\|B` selects the path at runtime. Device comparison (A vs B, System vs Turnip) is the remaining M5 protocol. |
| 3 | Dialogue text flash | Instrumented. `ring: overrun` / `ring: all slots in flight` are rate-limited in `vkc_ring_alloc`; a 512-entry draw ring dumps with `GXM_DRAWLOG=1` on display-scene start. Leading hypothesis: the captured-frame blit classifies the scene as a UI screen for `WIDE_UI_HOLD` 0.35 s (`g_cap_t`), showing the old text for one frame. |
| 4 | 60 fps timing coverage | Done (audit). The manifest verifies 227/227 entries (5 stage-1 `data32` + 222 stage-2 `thumb_insn`, 0 rejected; 221 verified + 6 sanctioned rewrites). The 14-item manual test checklist mapping each [meta/timing.md](meta/timing.md) hazard to a test is in [meta/rp5_verification.md](meta/rp5_verification.md); device playthrough remains the only unexercised part (the 120 fps set is generated, not replayed). |
| 5 | Recompiler gaps | Done (documented). 3 unsupported CP2 insns (`ldc2`/`stc2`/`stc2l`, one bogus data-scan path) + 1 unresolved indirect jump → `rt_call`. Regen steps in [recomp/README.md](recomp/README.md) §Gap identification. |
| 6 | Measurement gaps | Done. The CSV now adds `cpu_time_ms_per_frame` (per-frame CPU time), `cpu_freq_mhz_per_core` (`scaling_cur_freq` per core), `thermal_zones_celsius` (raw `type=value` pairs for every zone) and `run_meta` (device, Android release, app version) alongside the existing fps, interval, 1% low, GPU work/queue spans, thermal status, driver and KGSL columns. |
| 7 | Audio crackle (EU PCSF00024 test) | Fixed (pending user confirmation). The AAudio buffer request was the stream minimum (`burst * 2`), so any callback stall became an xrun; the stream now asks for a 4× burst floor (`GR_AUDIO_BUZZ` overrides), and each port's ring buffer doubled (~45 ms) so a pacing stall drops samples less often. Ring overruns (`ring: overrun`) plus the accepted buffer size and xrun count are logged. |
| 8 | No scene on Turnip (EU PCSF00024 test) | Diagnosed-pending. Qualcomm system drivers render the 3D scene fine; Turnip ("MrPurple T30 Mesa 27.0.0") shows no scene at all. Turnip v27 R2 rendered correctly on RP5/RP6 with bootstrap builds, so this is new. Every non-SUCCESS Vulkan result is logged (`failed:`), and a missing shader now emits one `SKIP missing shader module` warning per program pair instead of a TRACE-only skip. Needs the share log: `Vulkan driver:`, `framebuffer fetch path:`, and any `failed:`/`SKIP` lines. |

This verifies the local PKG-to-launch path, not a full playthrough, cache reuse,
save restoration across an app replacement, or update discovery. The WSL PC
builder and Android builds were not rerun for this candidate. Keep the draft
unpublished until the [release checks](BUILD.md#prepare-a-macos-release-candidate)
are complete. See [local files, logs, and saves](BUILD.md#local-files-logs-and-saves)
for where to find diagnostics and back up saves.

## Windows desktop status

The repository includes an experimental native Windows host in `desktop/`.
[Historical desktop runs](meta/fps60_status.md#120-fps-variant-experimental-desktop-verified-2026-11-28)
reached the early post-movie tutorial. They do not
verify gameplay on the current branch or a full playthrough. There is no
downloadable Windows executable. To try it, follow the
[source build instructions](BUILD.md#manual-generation-and-windows).
The Linux PC builder, including the WSL 2 route, produces Android import ZIPs
only and is not the desktop host.

## Bootstrap 0.3.9

Android version code 12. The game build shares function discovery between
30 and 60 fps and runs at most two Clang workers. The optimized Retroid build
booted at the selected 60 fps. Updating from 0.3.8 requires one guest rebuild
while reusing compatible shaders. No full optimized OnePlus build was timed.

## Bootstrap 0.3.8

Android version code 11. The 60 fps timing patch fixes the two measured opening
camera intervals. The performance overlay has three detail levels and Off.
Updating in place preserves data and saves. Both cache keys differ from the
published 0.3.7 APK, so the next Play rebuilds game code and shaders.

## Bootstrap 0.3.6

Android version code 9. This patch replaces the separate Recenter and Share log
shortcuts with a persistent top-right settings cog. Both actions remain in the
menu, along with performance controls, touch controls, settings, and Quit.
The old hide-shortcuts preference cannot hide the cog.

The release retains the compatible 0.3.5 game and shader build identities.
It predates the opening timing fix and still needs 30 fps for the original
opening timing.

## Verified on the Retroid Pocket 6

| Area | Result | Limit |
| --- | --- | --- |
| Standard Android APK | The signed arm64 package has distinct 30 fps and stage-2 60 fps game libraries. It installs as `com.gravityport.app`. | The standard package includes generated game code, shaders, and the current importer’s console key material. |
| GPU selection | The launcher can select System or import a trusted driver ZIP. It also offers the pinned Turnip v27 R2 fetch. The device reported Mesa Turnip in `Vulkan driver:` when tested with R2. | A custom loader-open message alone does not establish which driver Vulkan selected. Retest graphics changes on matched driver, scene, and render settings. |
| Opening cutscene at 60 fps | The installed standard build reached the follow-up dialogue and returned control to Kat. | The heavier scene still dipped to about 46 fps at 1×. Graphics profiling showed more time waiting for the GPU. The 0.75× preset was not benchmarked in that comparison. |
| Translucent duplicate viewport | The quadrant duplicate was absent in the checked device frame. The Vulkan pixel test passed at 1× and 1.5×. | This checks the affected pass, not every transparency effect or driver. |
| Offline Android bootstrap | The Retroid built the shared guest module and all 617 shaders. With the original `args.txt`, the same cache presented at 29.3 and 58.4 fps during the first 10 seconds of the corresponding launches. Switching rates did not rebuild the module or shaders. | The first shared build took about 22 minutes. The opening cutscene result above is from the standard build. |
| Bootstrap PKG import | The Retroid imported PCSA00011 01.01 using only the PKG and matching `work.bin` with **Download Vita3K sources and import**. It returned to Play in about 19 seconds. The installed ELF, archive, and startup arguments matched their expected hashes, and no temporary import directory remained. An earlier test verified manual key-bundle import. | This test verified the import, not first Play or gameplay. |
| Bootstrap opening timing at 60 fps | On the Retroid at 1× with Turnip, the clock fix restored the opening camera interval from 2.9 s to 6.1 s and the post-fall interval from 1.7 s to 3.4 s. The 30 fps reference took 6.0 s and 3.4 s. | The private probe stayed near 60 fps and movie playback matched. This does not verify physics, other cutscenes, or the experimental 120 fps build. |
| Performance overlay detail | On the Retroid at 1× with Turnip, all four modes switched in-game. The diagnostic CSV continued across visible modes, and Off stopped sampling. The idle apple scene presented at 59.9–60.0 fps with Off, Minimal, and Full. | The short CPU samples varied even with the overlay Off. They do not isolate overhead or establish performance in busier scenes. |
| Compiled build transfer | A compatible compiled game and shader ZIP exported from the OnePlus imported on the Retroid with bootstrap 0.3.5. The game data was transferred separately. | The ZIP contains native code derived from the game, not saves, game data, settings, keys, or drivers. Only import trusted exports. |
| In-game cog preview | A signed preview installed over bootstrap 0.3.5 without clearing data. Tapping the cog opened the real menu with Recenter and Share Log, and the game reused its compiled cache. Settings remained byte-identical and the runtime presented near 30 fps with Turnip. | The Android 15 gesture-navigation check used an isolated NativeActivity surface and passed 35 UI assertions. It did not run the ARM64 game or verify gyro calibration there. The Retroid check used the preview before the 0.3.6 version bump. |

The [timing investigation](meta/fps60_status.md) separates prerecorded playback from the in-engine opening, records the native clock measurements, and gives replay steps.

## PC and phone build times

The PC and OnePlus 0.3.8 tests started from the same decrypted PCSA00011 01.01
inputs and built both frame rates plus all 617 shaders. These are single runs.

| Device | Time | What was timed |
| --- | ---: | --- |
| Ryzen 7 7700, Linux, bootstrap 0.3.8 recipe | 10m 44s | Build the shared guest and translate shaders. Writing the two ZIPs took another 4s. |
| Same PC, bootstrap 0.3.9 recipe | 7m 36s | Same dump and PC builder. The optimized recipe took 29% less build time. ZIP packaging took another 4s. |
| OnePlus | About 47m 12s | First Play with an empty cache until the build log recorded completion. Second Play reused both cache entries. |
| Retroid Pocket 6, earlier bootstrap | About 22m | An earlier cold, dual-rate build. Different device and build, not a controlled comparison. |
| Retroid Pocket 6, optimized test APK | 15m 18s | One cold build with shared discovery and two Clang workers. Built both rates and all 617 shaders. |

The PC took about one quarter of the OnePlus time in this run. PKG decryption,
USB transfer, and ZIP import were not included in that comparison. The PC-built
cache imported on the OnePlus and presented frames about 15 seconds after Play
at the selected 60 fps, without rebuilding. The PC PKG path was checked for
invalid arguments, license size, and key bundles; a real PKG was not built end
to end in this run.
The 0.3.9 PC build produced a byte-identical guest and shader files compared
with the 0.3.8 PC archive tested on the OnePlus. The compiled ZIP records the new
game cache key and must be imported on a matching Android build.

The recipe translates the guest separately for each frame rate, then merges
the results before native compilation. The OnePlus build logged 21,014 shared
functions and 100 mode-dependent functions. The merged library compiled in
88 translation units, one at a time. Building both variants adds translation
work, but the earlier 22-minute Retroid build also supported both modes. The
tests did not capture comparable CPU clock and thermal traces, so they do not
explain the OnePlus gap. Switching frame rates does not invalidate either cache.

The optimized Retroid build reused stock discovery for the 60 fps pass, then
compiled the 88 native files with at most two Clang workers. Generation took
5m 45s and native compilation took 8m 19s. The patched C and boot patches
matched independent discovery byte for byte, and the Retroid booted the new
cache at 60 fps on the Qualcomm System driver. The run was about seven minutes
shorter than the historical Retroid build. The changes ran together, so this
does not isolate either change's contribution.

## Intermittent rendering issues

- **Dialogue text flashes in the top-left.** Reported when tapping to advance a dialogue bubble: the same text briefly appears outside the bubble, then disappears. The 60 fps recording of two advances in the Kat/Dusty dialogue showed the old text clear and the next line appear normally. A later retry also did not reproduce the flash. On recurrence, note the line being advanced and whether the flashed text is the outgoing or incoming line. Capture the tap and the next few frames before changing settings.
- **Transient green artifacts.** Green rendering artifacts sometimes appear and clear on their own. No affected frame or exact timestamp was captured. The checked bootstrap session ran at 60 fps and 2× on the Qualcomm System driver, using framebuffer-fetch path B. The runtime log and game-process logcat showed no missing shader, Vulkan error, or device loss. The guest logged repeated `gheap mspace: out of memory` warnings, but none can be tied to a green frame — issue 1 fixed the warning spam and added per-heap diagnostics; `GXM_SENTINEL=1` (issue 2) makes never-written regions visible as magenta. Capture the scene and device time first; then compare System and Turnip, and fbf path A vs B, at the same frame rate and render scale if the scene can be replayed (M5).

## What changed

- **Timing.** At 60 fps the opening demo was still advancing 2,500 ticks per update even though the master clock used 1,250. The stage-2 patch matches the demo's step to the master step without changing authored frame times. The separate airborne damping patch preserves the original wall-time retention rate. Both patch manifests verify 227 entries with no rejects. The 120 fps adjustments have not been replayed.
- **Rendering.** A transparency pass uses a 360×204 Vita viewport and writes a four-sample, 2×2 grid into a 720×408 target. The single-sample Vulkan backend now maps that logical viewport across the full attachment for that layout. Ordinary half-resolution passes stay separate.
- **On-device compilation.** The launcher runs the bundled tools from its installed native library directory. It compiles common functions once and includes both versions of changed functions. The game library and shaders are cached separately by build inputs, not by APK update time or frame rate. Play selects the function versions and boot data patches before starting the guest. No separate Termux installation or phone download is required.
- **Launcher and menu.** First-time setup follows Import, Graphics, Controls, and Ready. Settings are grouped into Graphics, Controls, Saves & data, and App, with Play always visible. The in-game top-right cog replaces separate Recenter and Share log shortcuts and opens the existing menu without relying on a held Back gesture. The cog cannot be hidden by the old shortcut-visibility preference.

## Before any public binary release

- The standard APK uses the private key-bearing importer. The bootstrap accepts a decrypted ZIP or a PKG with a matching license. PKG import can fetch Vita3K sources on demand or use a local `.grkeys` file offline. The bootstrap APK does not include Vita keys, game data, or precompiled game output.
- The dump importer rejects bad ELF and archive hashes, missing files, unexpected paths, duplicate entries, and cancellation without publishing a partial install.
- Earlier 0.3.0 and 0.3.1 audits led to resolving symlinked Termux notices, removing gdbm, Readline, and liblzma, and inventorying the NDK files. Those historical candidates are not the current release baseline.
- The signed bootstrap 0.3.5 workflow passed its payload and signer checks, and its compiled-build export/import path was exercised between the OnePlus and Retroid. The 0.3.6 menu code was then exercised in an in-place Retroid preview and on an Android 15 gesture-navigation UI fixture. These checks do not establish correct 60 fps cutscene timing, first Play from an empty cache for 0.3.6, or complete gameplay coverage.
