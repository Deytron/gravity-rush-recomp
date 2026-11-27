# GXM -> Vulkan status (runtime/gxm)

Build: static lib `rt_gxm` (alias `gr_gxm`), exports `rt_exports_gxm[]` (85 SceGxm + 3 SceDisplay imports, all implemented).
Standalone test: see below. ABI for shaders: runtime/gxm/SHADER_ABI.md.

## Implemented
- Init/terminate, contexts, render targets, sync objects, color/depth surfaces (own guest struct layout), scenes (one Vulkan slot+submit per scene,
  render pass variants, depth force load/store, clear/load policy, mid-scene split on ring/descriptor exhaustion), notifications (written by completion thread),
  display queue thread (guest callback via rt_call_guest on a core guest thread created with kthread_create/start), sceDisplaySetFrameBuf -> letterboxed blit+present,
  60 Hz virtual vblank for sceDisplayWaitSetFrameBuf[Multi], FIFO swapchain.
- State: viewport (negative-height Vulkan viewport, depth transform via push constants zv), region clip -> scissor, cull, polygon mode, depth func/write/bias, stencil, blend/color mask
  (from fragment program), fragment program disable, visibility queries (occlusion query -> visibility buffer on completion), vertex streams + indexed draws (all prim types).
- Uniforms: default + user buffers 0..6 copied per draw into one 128 MiB ring (SSBO set0), offsets in push constants; dedupe of unchanged buffers.
- GXP header parsing, all program/parameter queries, sceGxmSetUniformDataF (type conversion + array stride rules), shader patcher (programs, vertex input from attributes/streams, blend info).
- Textures: init/set/get API on raw control words; decode U8/S8/U8U8/U16/F16/F32/RGBA8/S8x4/16bit-x4/F32F32/2-10-10-10/F11F11F10/SE5M9M9M9, 565/4444/5551/332, U8U8U8, P4/P8,
  UBC1-5, PVRTC (see caveat), X8U24, F32M, YUV420/422 (best effort), swizzled/tiled/linear/strided/cube/arbitrary, mip chains, swizzle->VkComponentMapping, sRGB gamma;
  texture cache (content hash re-checked once per scene), sampler cache, render-target-as-texture by guest address, LRU eviction (1.5 GB budget).
- Pipeline cache (VkPipelineCache persisted in <data_root>/pipeline_cache.bin), sub-allocator for GPU memory, deferred destruction per slot.

## Tests
`gxm_test` (runtime/gxm/test): drives the exports through a fake GuestCtx with fabricated GXP programs + GLSL test shaders; render-to-texture, swizzled texture, blending,
default uniform buffers, display queue + callback; pixel checks via gxm_debug_readback. Result on RTX 3060 (Windows): ALL TESTS PASSED, ~48 fps incl. startup.
Note: on this PC third-party implicit Vulkan layers (Epic/Overwolf/Steam/OBS) break enumeration; the test sets VK_LOADER_LAYERS_DISABLE=~implicit~.

## Framebuffer fetch (done)
fb_fetch fragment programs (327 of 505 real shaders): input attachment at set1/binding32, blending disabled, render pass "fbf" variant, path A (rasterization-order
attachment access) or B (self-dependency + by-region barrier) chosen at device creation and logged; see SHADER_ABI.md section 10. Runtime reads `fb_fetch` from the shader JSON.
Tests: gxm_test has an fb_fetch draw (verified, path B on RTX 3060). `gxm_test --smoke <shadertool/corpus> <shadertool/out>` registers all 617 GXPs
(hash == file name for all), creates 616 pipelines (0 failures) and draws once with each: SMOKE PASSED (47 s on RTX 3060 = ~75 ms per pipeline -> pipeline
compilation will hitch in game; needs prewarm/async compile or the persisted pipeline cache; vertex/fragment pairing in the smoke test is arbitrary).
No validation layer was available on this PC, so Vulkan validation of these paths is still outstanding.

## Stubbed / caveats / next steps
- Draws with a missing `<hash>.spv` are skipped (logged to missing_shaders.txt). Real shaders load fine (smoke test); no real-game rendering seen yet.
- gxm_pvrtc.c (cheap-model written) interpolation positions are approximate, never verified against real data; BC4/5 signed, U32/S32 textures, U2F10F10F10 swizzle unverified.
- Depth buffers cannot be sampled as textures (dummy bound). MSAA, precomputed draws, deferred contexts, instanced draws: not implemented (not imported).
- Static vertex data is copied every draw (no vertex cache) - optimise if bandwidth shows up on Adreno. Pipelines are compiled synchronously (possible hitches; consider prewarm).
- Not yet run on Android/Adreno; descriptor/limits assumed: maxStorageBufferRange >= 128 MiB, push constants 96 B, fillModeNonSolid optional.
- JSON sidecar: only `fb_fetch` is read.
- Viewport z: default viewport at BeginScene = offset 0.5 scale 0.5 (GL-style clip z); shaders must apply the pc.zv transform (see ABI).

## Build/test
  set PATH=<WinLibs mingw64\bin>;<Android cmake 3.31.6\bin>;%PATH%
  cmake -S port/runtime/gxm -B port/build_gxm -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
  cmake --build port/build_gxm && cd port/build_gxm/test && gxm_test.exe [--frames N] [--scale S] [--hold]
  gxm_test.exe --smoke shadertool/corpus shadertool/out
Also built through the top-level port CMake (rt_gxm is linked automatically).

## Issues from boot (resolved)
1. sceGxmGetRenderTargetMemSizes is 2-arg in this game's SDK: gxm no longer writes ARG(2) (the core override in runtime/core/overrides.c can be removed).
2. Black frames: ROOT CAUSE = the Vita ABI is HARD-FLOAT (eabihf): float args to imports arrive in s0.. (VFP), not in r1-r3/stack. sceGxmSetViewport and
   sceGxmDepthStencilSurfaceSetBackgroundDepth read garbage -> 0x0 viewport, every draw rasterised nothing. Fixed by reading c->vfp.f[0..5] / f[0].
   NOTE FOR ALL SUBSYSTEMS: any import with float/double args (audio volume, motion, libm wrappers...) must read s0../d0.. from c->vfp and return floats in s0.
   DESIGN.md's "softfp for imports" is wrong (gen code sets c->vfp.s[0..5] right before rt_import(0x3eb3380b)).
   Verified: meta/shots/frame_t012.0s.png is the real "WARNING: IF YOU HAVE A HISTORY OF EPILEPSY..." screen (also frame_t006/t009, frame_surf_*.png).
Debug aid: env `GXM_TRACE=1` logs every BeginScene and draw (programs, prim, index range, viewport, scissor, state, target size) and skip reasons.
Later frames: some scenes still read max 0-7 (e.g. fb 70140000 at 24 s); the game then exits via the Lua panic (core issue), so only the warning screens were checked.
3. **Broken geometry/textures in the opening scene** - RESOLVED (gxm, 2026-11-27). ROOT CAUSE: most vertex attributes use `SCE_GXM_ATTRIBUTE_FORMAT_UNTYPED`
   (raw PA-register contents, e.g. position = 2 words holding 4 packed halfs, param type F16 comps 4). I mapped UNTYPED + game comps (=32-bit words) to
   R32G32_SFLOAT / R32_UINT, i.e. garbage positions. Now UNTYPED attributes are reinterpreted from the program's parameter type + component count
   (F16 -> R16G16B16A16_SFLOAT, U16/S16/U8/S8/U32/S32 -> matching UINT/SINT, F32 -> R32*). Also: memory-read user uniform buffers (skinning palettes, no container
   size) now copy up to 4096 words (clamped to committed guest pages) instead of 1024.
   Verified: meta/shots/frame_t030.0s.png (the opening: apple tree on floating rock island, castle, clouds) and frame_t060.0s.png (close-up apple,
   leaves, "Tap the Apple" prompt) are recognisable. Remaining visual issues: colours look over-contrasty/over-bright (cyan-tinted rocks, white holes in foliage,
   hard outlines) - suspects: untested lighting/tone paths (fb_fetch blends, gamma, alpha-test/discard, depth-replace, MRT/F16 offscreen targets, 2D-after-3D
   blending), not yet investigated. Debug: `GXM_TRACE=2` also prints vertex attribute formats/bindings and program attributes per draw.

## Rendering-correctness pass (2026-11-27, gxm)
Frames: before = `meta/shots/before/`, after = `meta/shots/after/` (t030 opening, t060/t090 apple). Intermediate targets: `meta/shots/targets/` (HDR F16 scene buffer,
bloom atlas, final).
Findings and fixes (all in runtime/gxm):
1. **Colour surface gamma** (`sceGxmColorSurfaceSetGammaMode`, 1 call site) is now honoured: RGBA8 targets are created MUTABLE_FORMAT and rendered through an
   R8G8B8A8_SRGB view when gamma is set; sampling a target with texture gamma set uses the sRGB view. (Removed the cyan, over-contrasty look.)
2. **Render-target sub-rectangles as textures.** The game packs its bloom chain into one 768x384 U2U10U10U10 surface (0x70d00000) and samples sub-rects of it as
   LINEAR_STRIDED textures (e.g. 128x64 at 0x70dc0800). Textures are now matched to the *containing* surface (offset -> x,y via pitch) and a cropped copy is made in the
   upload command buffer once per render pass. A draw that samples the surface it renders into (ping-pong blur inside one scene, which relied on tile memory on the Vita)
   flushes the pass first (scene split) so the region can be copied out.
3. **Depth and stencil buffers sampled as textures** (fog / DoF composite reads depth as F32M and stencil as U8 `1RRR` at the depth surface's data addresses):
   depth/stencil aspects are copied into R32F/R16/R8 colour images on demand (once per scene) via a ring staging buffer.
4. UNTYPED attribute reinterpretation + memory-read uniform buffer sizes (earlier today). fb_fetch/Path B, blend mapping, swizzles, discard: no errors found in
   these paths during this pass (fb_fetch scenes produce plausible output; the HDR target 0x70400000 dumps look right: dark, correctly lit, sky holes show blue).
Result: the opening (frame_t030) now looks like the game's hazy, bright intro with the "JAPAN Studio" logo; the apple frames are recognisable but the final
composite (shader 7f34dd7446bbf9ce: tone map + bloom + mask) is still much brighter/flatter than the HDR input - the exposure/bloom *uniform values* (computed on the CPU
by the game, possibly from a luminance readback we do not provide) are the next suspect, followed by U2U10U10U10 target precision. Not verified against a real Vita frame.
Tools: `GXM_DUMP_TARGETS=<present counts>` + `GXM_DUMP_DIR` dumps every live colour target (HDR scaled by `GXM_DUMP_SCALE`) and depth buffers (PPM) when the first display
scene of that frame starts; `GXM_TRACE=3` adds per-draw texture bindings; depth/stencil/RT-as-texture usage is logged once with `GXM_TRACE>=1`.
Build note: the shared build/ dir was in use by another agent; this pass used `build_gxm_fast/` (relinks grport.exe from build/'s objects with the gxm lib built in
build_gxm/: `build_gxm_fast/link.sh`, run with `build_gxm_fast/run.sh <secs>`); `build_gxm_game/` holds a top-level configure whose full gen build was abandoned.

## Exposure / readback / pacing / Android swapchain pass (2026-11-27, gxm)
**Exposure hypothesis (CPU readback of a luminance target) was not confirmed.** For the final composite (shader 7f34dd7446bbf9ce) the uniform buffer
`u_toneExposureParam` is constant over time (halfs 70e2 70e2 4500 3c00 -> the shader uses .z = 5.0 and .w = 1.0), `u_bloomParam` = (0,0,0,0.19): game constants, not an auto-exposure
feedback; no SetUniformDataF is used for it (written straight into the buffer). So the very bright look of the apple scene is probably the intended high-key composite
(HDR input is dark: max ~3.5, x5 exposure + Reinhard-like tone map). Not verified against a real Vita frame.
**GPU->guest writeback implemented** (opt-in, `GXM_WRITEBACK=1` small non-display linear targets <= 400k px at final scene end, `=all` every supported target, default 0):
copies the render target into the ring in the scene's command buffer and the completion thread converts (point-sampled to Vita resolution, swizzle4 packing, F16/R8/RG8/R32F/
A2B10G10R10) into guest memory *before* notifications fire. Test: gxm_test checks the guest-memory pixels of the offscreen RTT (passes). It is OFF by default because
enabling it changed the game's behaviour/timing (run stalled around the first 3D scene, then logo screens at 60-90 s) and no CPU read of a surface was found.
**30 fps pacing / stall fix.** Profiling (`GXM_PROFILE=1`, prints every 300 presents; `GXM_TRACE_UNIFORM=<name>` traces SetUniformDataF) showed the render thread 100 % waiting on the display
queue and the display callback costing ~3 vblanks: the game calls `sceDisplayWaitSetFrameBufMulti(2)` in the callback and then `sceDisplayWaitSetFrameBuf()` (n=1) right after; I treated the latter as another 1-vblank
wait (3 vblanks/frame = 20 fps). Now: `WaitSetFrameBuf()` returns when the last set frame buffer is on screen (no extra pacing); `Multi(n)` returns at max(prev_flip + n, set_vblank + 1) so the period is
ceil(frame time / 16.7 ms) vblanks, at least n, and present time is not added on top; sleeping uses a high-resolution waitable timer on Windows (std sleep granularity 15.6 ms
overshot whole vblanks); present mode is MAILBOX when available (else IMMEDIATE, else FIFO; `GXM_PRESENT_MODE=fifo|immediate`) so a blocking vsync present no longer stacks on the virtual vblank.
Result: ~25-26 fps in the opening 3D scene (was ~19) on the RTX 3060 while another agent was compiling; no sync-wait timeouts except 2 at the scene change. A 30 fps lock needs frame time < 33 ms; remaining cost is mostly
render-thread CPU (up to 500 draws/frame, ~8 scene splits/frame from the bloom ping-pong, 75 ms pipeline compiles on first use).
**Android swapchain** (code only, not run on a device): `create_swapchain` now requests `preTransform = IDENTITY` when the surface reports a rotated `currentTransform` (the compositor rotates; extent
is swapped to the display orientation), and `vk_present` ignores `VK_SUBOPTIMAL_KHR` unless the surface extent actually changed (no per-frame rebuild). The workaround in
android/app/src/main/cpp/platform_android.cpp (loader wrapper that fakes IDENTITY and swallows SUBOPTIMAL) can therefore be removed once verified on a phone (I did not edit android/).
**exit(1) at ~24 s:** not reproduced in 8+ later runs (it appeared mostly while the debug-dump option raced with the display thread, now fixed by running the dump on the render thread); the Lua panic path
(core) remains the only known source: nothing render-related was found.
Helper scripts: `build_gxm_fast/link.sh` (relink grport.exe from build/ objects + gxm lib built in build_gxm/), `build_gxm_fast/run.sh <secs>` (runs with its own data dir; env must be set in the same shell command).

## Performance pass (2026-11-27, gxm; interrupted by the usage limit - code on disk compiles and runs)
Setup: gen60s2 objects from build60/ relinked with the gxm lib via `build_gxm_fast60/link.sh`, run with `build_gxm_fast60/run.sh <secs>` (env GR_AUTOTOUCH etc. must be exported in the same command;
`GXM_PROFILE=1` is on by default in run.sh and prints every 300 presents).
Baseline (before this pass, opening 3D scene, RTX 3060, another agent compiling): 55-59 fps with 60 fps pacing; render-thread CPU ~7 ms/frame (draw 4 ms, end-scene 2.4 ms, ~330-500 draws,
~3.3 bloom-chain scene splits/frame); pipeline compile only 0.7 s total (63 pipelines, ~10 ms each) - not the bottleneck; sync-wait (render thread waiting for the display queue) dominates.
Done:
- Fence pool (no vkCreateFence per submit), lazily begun upload command buffer (ucb only submitted when used), quick descriptor-set cache keyed by raw texture words + pass id
  (descriptor-set time per draw 3.8 -> ~2.5 us), finer profile counters (idx-scan/copy, uniform copy, descriptor sets, state+record, begin/end scene).
- VkPipelineCache is saved every ~900 presents when new pipelines appeared (temp file + rename), plus at shutdown; path = `<plat_data_root>/pipeline_cache.bin` (platform-configurable). Verified the file is written (974 KB).
- Each guest thread now owns its scene state and recording slot (`thread_local Scene S`, `g_cur_slot`), shared caches are protected by `g_be_mu` per call. The game renders from DrawThread and Gfx::VisibilityTestThread with
  different contexts; the old global scene state was a data race and a likely cause of the intermittent display-queue stalls / NotificationWait hangs (an earlier scene-wide lock instead deadlocked: the game waits for the other
  thread between Begin and End, so do NOT hold a lock across a scene). Final run: 54-57 fps in the 3D scene, 2 transient sync timeouts.
- Experimental, OFF by default (`GXM_HAZARD_TRACKING=1`): only split the pass when the sampled sub-rect of the bloom atlas was already written in the pass (cuts splits from 3.3 to 1.4 per frame), but it coincided
  with hangs in 3 of 5 runs (probably the same threading bug; retest with the thread-local scenes).
Measured but not optimised: uniform copy+hash is ~40 % of draw CPU (memory-read skinning buffers copy 4096 words per draw; JSON `uniform_buffers[].words` could size them exactly), 1.4 splits/frame minimum costs
a full load/store of the 1536x768 atlas on tilers.
Next steps (in order): 1) retest `GXM_HAZARD_TRACKING=1` now that scenes are thread-local; if stable make it default. 2) render-area-limited passes (renderArea = draw scissor) so atlas splits are cheap on Adreno.
3) read `uniform_buffers[].words` from the shader JSON to size memory-read buffers; skip the content hash for buffers the game never rewrites. 4) async pipeline creation (worker thread + skip draw) if hitches appear on a
cold cache on the phone. 5) re-run the standalone `gxm_test` (not re-run after the thread-local change) and `--smoke`.
