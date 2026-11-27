# Gravity Rush (PCSA00011) — True Higher-Resolution Rendering Plan

> **Scope:** Static analysis of game code (`meta/decomp/`, `meta/functions.json`, `eboot.bin.elf`), all 617 translated shaders (`shadertool/`), and the current Vulkan backend (`runtime/gxm/`). No code modified.

---

## 1. Executive Summary & Core Findings

### 1.1 Gravity Rush's True Native Resolution on PS Vita Is `720×408` (Not `960×544`)
Contrary to the assumption in `DESIGN.md` (`2× = 1920×1088`), Gravity Rush does **not** render its display framebuffer at `960×544`. Both the 3D scene **and** the triple-buffered display framebuffers passed to `sceDisplaySetFrameBuf` are allocated and rendered at **`720×408`** (75% of the Vita's 960×544 OLED; Vita's display controller hardware-scales `720×408` to `960×544`):
- `FUN_81006974` ([decomp_000.c:7864-7870](meta/decomp/decomp_000.c#L7864-L7870)) and `FUN_81000160` ([decomp_000.c:288-291](meta/decomp/decomp_000.c#L288-L291)) pass `width = 0x2d0 (720)`, `height = 0x198 (408)` into `FUN_81004d24` (`Sgx::CDevice` init).
- `FUN_81004d24` ([decomp_000.c:6334-6339](meta/decomp/decomp_000.c#L6334-L6339), [6526-6534](meta/decomp/decomp_000.c#L6526-L6534)) stores `DAT_81669310 = 720`, `DAT_81669314 = 408`, `DAT_81669318 = 768` (64-px aligned pitch), and allocates 3 display buffers of `720×408`.
- `FUN_810067d8` ([decomp_000.c:7809-7815](meta/decomp/decomp_000.c#L7809-L7815)) passes those exact `720×408` (`pitch = 768`) dimensions to `sceDisplaySetFrameBuf`.
- Confirmed by live dumps in `meta/shots/targets/`: at `GXM_SCALE=2`, display buffers `0x70000000/70140000/70280000` and HDR scene `0x70400000` are all `1440×816` (`2 × 720×408`), whereas the ComicDemo R8 mask `0x71400000` is `1920×1088` (`2 × 960×544`).

### 1.2 What `runtime/gxm` Already Does vs. What Is Missing for Production N× Rendering
`runtime/gxm` **already performs true rasterization scaling** (not post-upscaling) via global `V.scale` (env `GXM_SCALE`/`GR_SCALE`, default `2.0f`, clamped `[0.5, 4.0]` at [gxm_vk_core.cpp:475-477](runtime/gxm/gxm_vk_core.cpp#L475-L477)):
- Every colour/depth `RImg` is created at `ceilf(vw * V.scale) × ceilf(vh * V.scale)`.
- Viewport and region-clip scissor are scaled by `V.scale`, and `pc.fb = {s, 1/s, scaled_w, scaled_h}` is pushed to shaders.
- `shadertool` emits `vec4 fragpos = vec4(gl_FragCoord.xy * pc.fb.y, gl_FragCoord.z, gl_FragCoord.w);` ([program.py:427](shadertool/program.py#L427)), which automatically keeps all 14 `gl_FragCoord`-reading fragment shaders in Vita pixel coordinates!

However, **uniform global scaling in `runtime/gxm` currently has 8 critical bugs/bottlenecks** that break or severely degrade rendering at higher N× (`8/3× = 1920×1088`, `3× = 2160×1224`, `4× = 2880×1632`):
1. **Shadow map breaks completely at `4×`**: `get_depth_tap` copies the scaled `1024×1024` shadow map (`4096×4096×4 = 64 MiB`) through the 128 MiB `V.ring` ([gxm_vk_draw.cpp:549](runtime/gxm/gxm_vk_draw.cpp#L549)), hitting `vkc_ring_alloc`'s `bytes > R/2` limit ([gxm_vk_core.cpp:246](runtime/gxm/gxm_vk_core.cpp#L246)) and silently returning `VK_NULL_HANDLE` (all shadows disappear).
2. **Massive redundant CPU readbacks every frame**: `do_writeback` ([gxm_vk_draw.cpp:359-370](runtime/gxm/gxm_vk_draw.cpp#L359-L370)) copies **every** non-display linear surface with `vw*vh <= 400,000` (main HDR F16, half-res HDR, UI capture target, full bloom atlas — `15–60+ MB/frame` at `2×–4×`) back to guest RAM on the CPU completion thread, even though **only a single `32×16` sub-rect at `(512, 320)` of the bloom atlas** is ever read by the CPU (`FUN_8115e4a4`).
3. **No per-surface scale exemptions (`RImg::scale`)**: Bloom/exposure (`768×384`), occlusion Z-buffer (`256×384`), and shadow map (`1024×1024`) are blindly scaled by `V.scale`.
4. **Depth-only dummy color target `0xFFFFFFF0` thrashing**: Both the `256×384` occlusion pass and `1024×1024` shadow pass share `cd.data = 0xFFFFFFF0u` ([gxm_api.cpp:137](runtime/gxm/gxm_api.cpp#L137)), causing `get_color_img` to destroy and reallocate a `2048×2048`/`4096×4096` dummy RGBA8 attachment every frame!
5. **Fractional-scale rounding mismatch** (`floor` vs `ceil`) between `get_color_img`, `get_crop`, and `sceGxmSetRegionClip` if `V.scale` is non-integer (e.g., `8/3 ≈ 2.667` for `1920×1088`).
6. **Window vs. render resolution mismatch**: Desktop SDL window defaults to `960*2 × 544*2 = 1920×1088` ([platform_sdl.c:48](desktop/platform_sdl.c#L48)), while `GXM_SCALE=2` renders the `720×408` display surface at `1440×816` (still upscaled `1.333×` in `vk_present`).
7. **Unimplemented `GXM_REGION_INSIDE` and unclamped scissor offsets** ([gxm_vk_draw.cpp:898-902](runtime/gxm/gxm_vk_draw.cpp#L898-L902)).
8. **Unscaled `gl_PointSize`** in `shadertool` ([program.py:377](shadertool/program.py#L377), benign today since 0 Gravity Rush shaders emit `PSIZE`, but a latent ABI bug).

### 1.3 Recommendation: Per-Surface Policy N× Scaling in `runtime/gxm` (Keep Guest Sizes Unchanged)
Do **not** patch the game's guest-visible `720×408` allocations to `960×544` (or higher): 15 GXP binaries hardcode `1/720`, `1/408`, `1/360`, `1/204` in their literal pools, `FUN_813d97c8` hardcodes `× 0.75` for `u_v4Scissor`, and the bloom/occlusion atlases hardcode pixel coordinates and strides. Instead:
- Keep all guest-visible sizes, strides, and VRAM layouts unchanged.
- Add **per-surface `RImg::scale`** in `runtime/gxm`:
  - **Full `N×`** (`V.scale`): Display buffers (`720×408`), Main HDR + Depth/Stencil (`720×408`), Half-res HDR (`360×204`), Secondary 2D capture (`720×408`), ComicDemo R8 mask (`960×544`).
  - **Exempt at `1×`**: Bloom/Exposure atlas (`768×384` `U2U10U10U10`), Occlusion Z-buffer (`256×384` `F32M`).
  - **Capped `min(V.scale, shadow_scale)`** (default `2× = 2048×2048`, env `GXM_SHADOW_SCALE`): Shadow map (`1024×1024` `F32M`).
- Replace `get_depth_tap`'s ring staging copy with **direct depth-aspect sampling (`r->view2`)**, restrict `do_writeback` to the **`32×16` exposure rect only**, and use **true depth-only render passes** (0 color attachments) for shadow/occlusion scenes.
- Recommended scale presets: **`3×` (`2160×1224`)** (integer, sharper than 1080p, zero fractional rounding issues) or **`2×` (`1440×816`)** (performance/battery), with **`8/3` (`1920×1088`)** supported once fractional rounding in `get_crop`/scissor is unified.

---

## 2. Game-Side Inventory: All Render Targets, Depth Surfaces & Display Buffers

The entire game routes surface/RT creation through just **three engine helpers** in `decomp_000.c`:
- `FUN_81004ae0` (`0x81004ae0`, 426 B, [decomp_000.c:6084](meta/decomp/decomp_000.c#L6084)): Allocates colour surface VRAM (`FUN_81004468`) and initializes a texture wrapper (`FUN_810049b2`). Signature: `(dev, dst, gxm_fmt, w, h, stride, layout_type, pool)` where `layout_type`: `0 = LINEAR`, `1 = SWIZZLED`, `2 = TILED`.
- `FUN_8100641a` (`0x8100641a`, 432 B, [decomp_000.c:7511](meta/decomp/decomp_000.c#L7511)): Allocates depth/stencil surface VRAM (64-px aligned stride & height; separate stencil plane appended for `0x66000` `F32M_S8`) and initializes a depth texture wrapper (`FUN_810062ee`).
- `FUN_81004738` (`0x81004738`, 634 B, [decomp_000.c:5876](meta/decomp/decomp_000.c#L5876)): The **sole caller** of `sceGxmColorSurfaceInit` (L5952), `sceGxmColorSurfaceSetGammaMode` (L5960), `sceGxmDepthStencilSurfaceInit` (L5978), `sceGxmGetRenderTargetMemSize` (L5990), and `sceGxmCreateRenderTarget` (L5992).

### 2.1 Complete Table of Every Colour & Depth Surface in the Game

There are only **6 colour surface allocations** and **3 depth surface allocations** across all 21,314 functions:

| # | Purpose | Allocator & Call Site | Guest Size (Stride) | GXM Format (Hex) | Layout | Sampled as Texture? | CPU Readback? | Recommended Scale |
|---|---|---|---|---|---|---|---|---|
| C1 | **Display Framebuffers (×3)** | `FUN_81004d24` ([decomp_000.c:6526](meta/decomp/decomp_000.c#L6526)) | `720×408` (`768`) | `U8U8U8U8_ABGR` + sRGB (`0x3`) | Linear | No (presented via `sceDisplaySetFrameBuf`) | No | **`N×`** |
| C2 | **Main 3D HDR Scene** | `FUN_8100c436` ([decomp_000.c:12883](meta/decomp/decomp_000.c#L12883)) | `720×408` (`720`) | `F16F16F16F16_ABGR` (`0x01000000`) | Linear | Yes (Full-res: ToneMap, Bloom extract, half-res copy) | No | **`N×`** |
| C3 | **Half-Res HDR Refraction/BG** | `FUN_8100c436` ([decomp_000.c:12921](meta/decomp/decomp_000.c#L12921)) | `360×204` (`360`) | `F16F16F16F16_ABGR` (`0x01000000`) | Linear | Yes (`u_bgTex`/`u_txBG` in distortion/water shaders) | No | **`N×`** |
| C4 | **2D/UI Capture / Pause Surface** | `FUN_81045e30` ([decomp_001.c:2513](meta/decomp/decomp_001.c#L2513)) | `720×408` (`720`) | `U8U8U8U8_ARGB` + sRGB (`0x00100003`) | Linear | Yes (`&DAT_81683c10` in `FUN_810460a4`) | No | **`N×`** |
| C5 | **ComicDemo Cutscene Mask** | `FUN_81129538` ([decomp_004.c:35404](meta/decomp/decomp_004.c#L35404)) | `960×544` (`960`) | `U8_R` (`0x80800000`) | Linear | Yes (`u_tex1` via `FUN_8112960e`) | No | **`N×`** |
| C6 | **Bloom & Auto-Exposure Atlas** | `FUN_8115bf8c` ([decomp_005.c:18443](meta/decomp/decomp_005.c#L18443)) | `768×384` (`768`) | `U2U10U10U10_ABGR` (`0x60800000`) | Linear | Yes (9 `LINEAR_STRIDED` sub-rects!) | **YES (`32×16` @ `512,320`)** | **`1×` (exempt)** |
| D1 | **Main 3D Depth + Stencil** | `FUN_8100c436` ([decomp_000.c:12891](meta/decomp/decomp_000.c#L12891)) | `720×408` (`768`) | `F32M_S8` (`0x00066000`) | Linear | Yes: Depth (`FUN_810062ee`, `F32M`) & Stencil (`FUN_810065ca`, `U8 1RRR`) | No | **`N×`** |
| D2 | **Directional Shadow Map** | `FUN_8100c436` ([decomp_000.c:12910](meta/decomp/decomp_000.c#L12910)) | `1024×1024` (`1024`) | `F32M` (`0x00044000`) | Linear | Yes (`u_txShadow`, `textureGather` + `textureSize` in 48 shaders) | No | **`min(N, 2×)`** |
| D3 | **Occlusion / Visibility Z-Buffer** | `FUN_8100b8f0` ([decomp_000.c:12361](meta/decomp/decomp_000.c#L12361)) | `256×384` (`256`) | `F32M` (`0x00044000`) | Linear | No (depth-only + `sceGxmSetVisibilityBuffer`) | No (GPU query) | **`1×` (exempt)** |

### 2.2 Complete Table of All 11 `FUN_81004738` (`sceGxmCreateRenderTarget`) Call Sites

| Call Site | Color | Depth | `param_5` (MSAA / Mode) | `param_6` (Flags) | Notes |
|---|---|---|---|---|---|
| `FUN_81004d24` ([decomp_000.c:6530](meta/decomp/decomp_000.c#L6530)) ×3 | C1 (`720×408`) | None | `0` (`NONE`) | `0` | Normal display RT (`+0x8990`) |
| `FUN_81004d24` ([decomp_000.c:6533](meta/decomp/decomp_000.c#L6533)) ×3 | C1 (`720×408`) | None | `2` (`4X MSAA`, `SCALE_MSAA_DOWNSCALE`) | `0` | Display 4xMSAA RT (`+0x8ad4`), toggled by `FUN_81005856` flag `0x40` |
| `FUN_8100b8f0` ([decomp_000.c:12363](meta/decomp/decomp_000.c#L12363)) | None | D3 (`256×384`) | `0` | `0` | Depth-only occlusion culling RT |
| `FUN_8100c436` ([decomp_000.c:12889](meta/decomp/decomp_000.c#L12889)) | C2 (`720×408`) | None | `0` | `0` | Color-only HDR RT (used by Fog/DoF post pass `FUN_8115ffe8`) |
| `FUN_8100c436` ([decomp_000.c:12894](meta/decomp/decomp_000.c#L12894)) | C2 (`720×408`) | D1 (`720×408`) | `0` | `0` | Main 3D HDR + Depth/Stencil RT (`param_2+0x236c`) |
| `FUN_8100c436` ([decomp_000.c:12912](meta/decomp/decomp_000.c#L12912)) | None | D2 (`1024×1024`) | `0` | `0` | Depth-only shadow map RT (`param_2+0x21e4`) |
| `FUN_8100c436` ([decomp_000.c:12919](meta/decomp/decomp_000.c#L12919)) | C2 (`720×408`) | D1 (`720×408`) | `1` (`360×204`, `4X`, `0xccc44c44`, `CUSTOM_MS_LOC`) | `0` | Half-res custom-sample-locations RT (`param_2+0x24f0`, toggled via `param_3+0x9a0`!) |
| `FUN_8100c436` ([decomp_000.c:12923](meta/decomp/decomp_000.c#L12923)) | C3 (`360×204`) | None | `0` | `0` | Half-res HDR copy RT (`param_2+0x25f0`) |
| `FUN_81045e30` ([decomp_001.c:2514](meta/decomp/decomp_001.c#L2514)) | C4 (`720×408`) | None | `0` | `0` | Offscreen 2D/UI capture RT (`&DAT_81683b58`) |
| `FUN_81129538` ([decomp_004.c:35405](meta/decomp/decomp_004.c#L35405)) | C5 (`960×544`) | None | `0` | `0` | ComicDemo R8 mask RT (`&DAT_816882a0`) |
| `FUN_8115bf8c` ([decomp_005.c:18447](meta/decomp/decomp_005.c#L18447)) | C6 (`768×384`) | None | `0` | `0x3302` | Bloom & Auto-Exposure atlas RT (`param_2+0x4d8`) |

### 2.3 Per-Frame Render Pass Pipeline (`FUN_8114ed92` -> `FUN_8100c9f4` -> `FUN_810460a4`)
1. **Frame start**: `FUN_8114ed92` ([decomp_005.c:1553](meta/decomp/decomp_005.c#L1553)) calls `FUN_81005856(&DAT_81660ac0, (param_1 & 0x40) != 0)` to select the next triple-buffered display buffer (`0..2`) and optional MSAA RT.
2. **Occlusion pass (async worker thread `FUN_8100b86a`)**: `FUN_8100b94c` ([decomp_000.c:12387](meta/decomp/decomp_000.c#L12387)) renders depth-only into **D3 (`256×384`)** across two regions (`(0,0,180×102)` for main camera, `(0,128,256×256)` for secondary/shadow) and runs `FUN_810186da` visibility tests (`sceGxmSetVisibilityBuffer` in `FUN_81156a3c`, waited via `FUN_81156aee`).
3. **Auto-exposure CPU readback**: `FUN_8100c9f4` ([decomp_000.c:13125](meta/decomp/decomp_000.c#L13125)) calls `FUN_8115e5d0` -> `FUN_8115e4a4` ([decomp_005.c:19912-20029](meta/decomp/decomp_005.c#L19912-L20029)), reading the **previous frame's `32×16` luminance sub-rect at `(512, 320)`** inside **C6 (`768×384`)** from guest memory to compute `max_luma`, `avg_luma`, and HDR exposure (`DAT_8152659c+0x2668/+0x266c`).
4. **Shadow pass**: `FUN_8100c9f4` ([decomp_000.c:13132-13136](meta/decomp/decomp_000.c#L13132-L13136)) renders depth-only into **D2 (`1024×1024`)** via `FUN_8115face` (`sceGxmSetFrontDepthBias` at [decomp_005.c:21106](meta/decomp/decomp_005.c#L21106)).
5. **Main 3D opaque + sky + shadow sampling**: Renders into **C2 + D1 (`720×408`)** ([decomp_000.c:13141-13203](meta/decomp/decomp_000.c#L13141-L13203)) with **D2** bound at unit 3; 48 fragment shaders sample `u_txShadow` via `textureGather` + `textureSize`.
6. **Fog / Depth-based post pass**: `FUN_8115ffe8` ([decomp_005.c:21311-21560](meta/decomp/decomp_005.c#L21311-L21560)) renders into color-only **C2** (`param_2+0x2444`), sampling **D1 depth** (`F32M`) and **D1 stencil** (`U8 1RRR`) with `fb_fetch`.
7. **Transparent + refraction/distortion**: If distortion objects exist (`FUN_8100c970`), copies **C2 -> C3 (`360×204`)** ([decomp_000.c:13289-13328](meta/decomp/decomp_000.c#L13289-L13328)), then switches back to **C2+D1** (or half-res `param_2+0x24f0` when `param_3+0x9a0 != 0`) and draws refractive surfaces sampling **C3** via `gl_FragCoord`.
8. **Bloom & Luminance chain (`FUN_8115c2d4`)**: Renders 9 sub-rects inside **C6 (`768×384`)** in a single scene (ping-pong sampling earlier sub-rects via `LINEAR_STRIDED` textures).
9. **Tone Map + Contour Outline + Bloom Composite (`FUN_8115d6d6`)**: Switches to Display buffer **C1 (`720×408`)** ([decomp_000.c:13374-13379](meta/decomp/decomp_000.c#L13374-L13379)), draws fullscreen quad with `ToneMap_VS` (`e5aa3cdf922652a1`) + one of 32 `ToneMap_FS` variants (sampling **C2**, **C6[7]** bloom result, and **D1 stencil**).
10. **2D / UI / ComicDemo (`FUN_810460a4`)**: Renders directly into **C1 (`720×408`)** (plus **C5 `960×544`** mask when ComicDemo panels are active via `FUN_811295e8`), then `FUN_810058f0` ends the scene with a notification, optional `sceCommonDialogUpdate` (`FUN_810059e2`), and `FUN_81005a2e` queues the display flip (`FUN_810067d8` -> `sceDisplaySetFrameBuf`).

### 2.4 Packed Sub-Rect Atlas Layouts (Exact Coordinates from `eboot.bin.elf`)

**Bloom / Exposure Atlas `C6` (`768×384`, `U2U10U10U10_ABGR`, `FUN_8115bf8c` & `FUN_8115c2d4`)** — tables at `0x814c8e60..0x814c8ec0`:

| Pass / Slot | Pixel Rect `(x, y, w×h)` | Region Clip `(x0, y0, x1, y1)` | Role / `u_DxDy` Offset |
|---|---|---|---|
| Emissive / Bright Extract 0 | `(0, 0, 256×128)` | `(0, 0, 255, 127)` | Initial emissive/bloom geometry (`FUN_8115c2d4:18679`) |
| Bright Threshold from HDR `C2` | `(0, 128, 256×128)` | `(0, 128, 255, 255)` | `Bloom_Extract_FS` (`a00b9b2f74321a93`) |
| Blur Pass 0 (`i=0`) | `(0, 256, 128×64)` | `(0, 256, 127, 319)` | `±(1/256, 1/128)` downsample (`DAT_8168dbe8`) |
| Blur Pass 1..5 (`i=1..5`) | `(256,0)`, `(256,128)`, `(256,256)`, `(512,0)`, `(512,128)` each `128×64` | exact tile bounds | `±(1/128, 1/64) × {0.5, 1.5, 2.5, 3.5, 4.5}` (`DAT_8168dc18..60`) |
| Bloom Combine (`C6[7]`) | `(512, 256, 128×64)` | `(512, 256, 639, 319)` | Combines 4 blur levels (`3a18beab561959c5`); sampled by ToneMap |
| **Auto-Exposure Readback** | **`(512, 320, 32×16)`** | **`(512, 320, 543, 335)`** | Downsampled from `(0,256,128×64)`; **CPU-read at `param_2+0x544` (`FUN_8115e4a4`)** |

**Occlusion Z-Buffer `D3` (`256×384`, `F32M`, `FUN_8100b8f0`, `FUN_8100b94c`, `FUN_810186da`):**
- Region 0: `(0, 0, 180×102)` (`x0=0, y0=0, x1=0xb3, y1=0x65`; viewport `(90, 90, 51, -51)`) — quarter-res main camera occlusion (`720/4 × 408/4`).
- Region 1: `(0, 128, 256×256)` (`x0=0, y0=0x80, x1=0xff, y1=0x17f`; viewport `(128, 128, 256, -128)`) — secondary occlusion.

---

## 3. Viewport, Scissor, Ortho, UI & Shader Coordinate Derivation

### 3.1 `sceGxmSetViewport` (11 call sites) & `sceGxmSetRegionClip` (10 call sites)
- **Scene-start default (`FUN_81156756`, [decomp_005.c:11367-11380](meta/decomp/decomp_005.c#L11367-L11380))**: Every time a new render target begins, the engine reads `uVar5 = rt->w`, `uVar6 = rt->h` and calls `sceGxmSetViewport(w*0.5, w*0.5, h*0.5, -h*0.5, 0.5, 0.5)`. (No `sceGxmSetRegionClip` call here — relies on `sceGxmBeginScene` resetting region clip to `NONE`.)
- **Only 3 other functions ever call `sceGxmSetViewport` or `sceGxmSetRegionClip`**, all for sub-rect atlases:
  1. `FUN_8100b94c` ([decomp_000.c:12411, 12417, 12457, 12463](meta/decomp/decomp_000.c#L12411-L12463)) — Occlusion `180×102` and `256×256` inside `D3`.
  2. `FUN_810186da` ([decomp_000.c:24983, 24984, 25089, 25090, 25166, 25167](meta/decomp/decomp_000.c#L24983-L25167)) — Occlusion visibility box tests inside `D3`.
  3. `FUN_8115c2d4` ([decomp_005.c:18674-18956](meta/decomp/decomp_005.c#L18674-L18956), 5 viewport + 5 region-clip pairs) — Bloom & exposure sub-rects inside `C6`.
- Notice that **all 10 `sceGxmSetRegionClip` calls use `0x80000000` (`SCE_GXM_REGION_CLIP_OUTSIDE`)** — `INSIDE` is never used by the game.

### 3.2 2D / UI / ComicDemo Coordinates, Ortho, Scissor & Fonts
- **Virtual `960×544` UI Space**: UI layout, 2D sprites, and ComicDemo panels operate in logical `960×544` coordinates (e.g., `FUN_813b7e04` at [decomp_016.c:7787-7817](meta/decomp/decomp_016.c#L7787-L7817) converts `(x, y)` to NDC via `x * 0.0020833334 (2/960) - 1.0` and `1.0 - y * 0.0036764706 (2/544)`).
- **UI Scissor (`u_v4Scissor`)**: Managed in logical `960×544` (`DAT_81683c80..ca8`, reset to `(0, 0, 960.0, 544.0)` in `FUN_81044dd6` [decomp_001.c:1694-1698](meta/decomp/decomp_001.c#L1694-L1698) and `FUN_81381220` [decomp_014.c:52525-52529](meta/decomp/decomp_014.c#L52525-L52529)). When uploaded to ComicDemo/UI fragment shaders in `FUN_813d97c8` ([decomp_016.c:40777-40785](meta/decomp/decomp_016.c#L40777-L40785)), all 4 components are multiplied by **`0.75`** (`960×0.75 = 720`, `544×0.75 = 408`) so they match `gl_FragCoord` on the `720×408` display surface!
- **ComicDemo Mask (`C5`, `960×544` R8)**: Sampled in 8 fragment shaders (`216c7842dbab7738`, `28585186379f4aec`, `3a504cf819e21a21`, `6c5c8d9eadca7756`, `844222325bacff23`, `c2058ce235c95870`, `cd885c2b7bfb7458`, `e52085a9dec9ecaf`) via `uv = fragpos.xy * vec2(1/720, 1/408)`. Because `shadertool` sets `fragpos.xy = gl_FragCoord.xy * pc.fb.y`, this automatically evaluates at full `N×` sub-pixel precision!
- **PVF Fonts (`FUN_810473da`, `FUN_81047328`)**: `scePvfSetResolution(220.0f, 220.0f)` ([decomp_001.c:3926](meta/decomp/decomp_001.c#L3926)) and `scePvfSetCharSize(px * 72.0 / 220.0)` ([decomp_001.c:3890-3891](meta/decomp/decomp_001.c#L3890-L3891)) rasterize glyph bitmaps on the CPU (`scePvfGetCharGlyphImage`, [decomp_017.c:20396](meta/decomp/decomp_017.c#L20396)) into static textures. Under GXM-layer N× scaling, text quads rasterize sharply at `N×`, while glyph textures remain Vita native resolution (bilinearly filtered) unless PVF DPI is independently enhanced later.
- **Touch Input (`FUN_81153c58`/`FUN_81153ce8`)**: Reads `sceTouchGetPanelInfo` / `sceTouchPeek` (`[0..1920)×[0..1088)` Vita panel space, normalized to `960×544` UI space) — completely decoupled from GXM surface resolution.

### 3.3 Full Audit of Resolution-Dependent Shaders (All 617 GXPs)
Scanning all 617 GXP binaries in `shadertool/corpus/` revealed **every** resolution-sensitive shader in the game:

| Category | Count | Shader Hashes / Examples | Mechanism | Behaviour Under GXM `N×` |
|---|---|---|---|---|
| `gl_FragCoord` (`uses_fragpos`) — Refraction / Water | 5 | `0373011fffc213cc`, `e5c8b47aae88b1fc` (`1/360, 1/204`); `06eb5a929adfe299`, `25ff3f3f439935ff`, `ea6aec8f4a5732fd` (`1/720, 1/408`) | `fragpos.xy * vec2(1/W, 1/H)` -> UV for `u_bgTex`/`u_txBG` | **Works automatically** via `fragpos = gl_FragCoord * pc.fb.y` |
| `gl_FragCoord` (`uses_fragpos`) — ComicDemo Mask & Scissor | 9 | `216c7842dbab7738`, `28585186379f4aec`, `3a504cf819e21a21`, `6c5c8d9eadca7756`, `844222325bacff23`, `c2058ce235c95870`, `cd885c2b7bfb7458`, `d893e9b5b3dc8142`, `e52085a9dec9ecaf` | `u_v4Scissor` test on `fragpos.xy` + mask UV `fragpos.xy * (1/720, 1/408)` + 8-tap `u_v4FrameParam` border | **Works automatically** via `fragpos = gl_FragCoord * pc.fb.y`; border width stays constant in visual screen % |
| Hardcoded `1/720, 1/408` Contour Offset (`ToneMap_VS`) | 1 VS + 16/32 FS | `e5aa3cdf922652a1` (`0x8158f9cc`), paired with 16 contour-enabled `ToneMap_FS` (e.g. `7f34dd7446bbf9ce`, `49c418d75305a5f2`) | Outputs 4 UVs `(u,v), (u+1/720,v), (u,v+1/408), (u+1/720,v+1/408)` for 2×2 Roberts-cross edge detection on HDR `.a` | **Keeps Vita outline thickness** (`N` hi-res px wide, matching comic aesthetic); see §6.1 for optional 1-px thin mode |
| Bloom blur uniform `u_DxDy` | 1 VS + 1 FS | `e9763b276828aea5` (`0x81529b8c`), `752f93dfcb414afd` (`0x81529a38`) | 4-tap UV offsets `±(1/256, 1/128)` and `±(1/128, 1/64) × {0.5..4.5}` | **Exact if bloom atlas `C6` is exempt at `1×`** (at `N×`, bilinear filter still spans Vita-pixel radius, wasting `N²` fillrate for soft bloom) |
| Shadow map PCF (`textureGather` + `textureSize`) | 48 FS | `035a229be637c70a`, `078643f34a07c1c0`, etc. | `textureGather(tex3, uv, 0)` + `fract(uv * textureSize(tex3, lod) - 0.5)` ([handlers2.py:107-118](shadertool/handlers2.py#L107-L118)) | **Auto-adapts to scaled shadow map!** Sharper shadow edges at `2×` (`2048×2048`) |
| `dFdx`/`dFdy` (`VDSX`/`VDSY`) | **0** | None in corpus | — | No risk |
| `gl_PointSize` (`vo1 & 0x100`) | **0** | None in corpus | [program.py:377](shadertool/program.py#L377) omits `* pc.fb.x` | Currently unused; worth fixing for ABI completeness |

*(Note: 75 character/environment fragment shaders contain literal `-0.0078573` / `2.0039062`, which is normal-map `[0,1] -> [-1,1]` unpacking `-1/127.5` and `255/127.5`, unrelated to screen resolution.)*

---

## 4. Current Surface -> Vulkan Image Mapping in `runtime/gxm`

| Layer / Mechanism | Concrete Code Location | Current Behaviour |
|---|---|---|
| Global scale init | [gxm_vk_core.cpp:475-477](runtime/gxm/gxm_vk_core.cpp#L475-L477), [gxm_internal.h:249](runtime/gxm/gxm_internal.h#L249) | `V.scale = G.scale` from `GXM_SCALE` / `GR_SCALE` (default `2.0f`, clamped `[0.5, 4.0]`). |
| Colour surface -> `RImg` | `get_color_img` ([gxm_vk_draw.cpp:254-270](runtime/gxm/gxm_vk_draw.cpp#L254-L270)) | Keyed in `V.colors` by guest `cd.data`. Creates `VkImage` at `ceilf(cd.width * V.scale) × ceilf(cd.height * V.scale)`, stores Vita `vw, vh, vstride`. Mutable RGBA8 gets both UNORM and SRGB views. |
| Depth surface -> `RImg` | `get_depth_img` ([gxm_vk_draw.cpp:271-284](runtime/gxm/gxm_vk_draw.cpp#L271-L284)) | Keyed in `V.depths` by `addr ^ hash(w, h, fmt)`. Creates `VkImage` at `ceilf(vw * V.scale) × ceilf(vh * V.scale)`. Registers `depth_data -> (r, 0)` and `stencil_data -> (r, 1)` in `V.depth_by_addr`. Creates `r->view2` (depth-only view) in `vkc_create_rimg` ([gxm_vk_core.cpp:137](runtime/gxm/gxm_vk_core.cpp#L137)) — **currently unused!** |
| Depth-only scene dummy color | `x_sceGxmBeginScene` ([gxm_api.cpp:135-138](runtime/gxm/gxm_api.cpp#L135-L138)) | Synthesizes hidden RGBA8 surface at `cd.data = 0xFFFFFFF0u` sized `rt->w × rt->h`. **Bug:** occlusion (`256×384`) and shadow (`1024×1024`) collide on `0xFFFFFFF0u` every frame, retiring/reallocating the `RImg`! |
| RT-as-texture & sub-rect crops | `find_rt` ([gxm_vk_draw.cpp:209-218](runtime/gxm/gxm_vk_draw.cpp#L209-L218)), `get_crop` ([220-253](runtime/gxm/gxm_vk_draw.cpp#L220-L253)), `resolve_tex` ([580-589](runtime/gxm/gxm_vk_draw.cpp#L580-L589)) | Matches exact `addr` or interior offset `(x0, y0)` via `vstride * bpp`. Full-surface non-self reads bind `r->view` directly; sub-rects or self-reads copy `[sx, sy, sw, sh]` into a cached `Crop` image via `sl.ucb` (after a scene split if self-sampling, [819-829](runtime/gxm/gxm_vk_draw.cpp#L819-L829)). **Bug:** `get_crop` hardcodes `V.scale` instead of `r->scale`. |
| Depth/stencil-as-texture | `get_depth_tap` ([gxm_vk_draw.cpp:533-569](runtime/gxm/gxm_vk_draw.cpp#L533-L569)) | Copies full `r->w × r->h × bpp` from depth/stencil `RImg` -> `V.ring` -> colour `DepthTap` image once per scene. **Critical bug at `4×`:** `4096×4096×4 = 64 MiB` hits `vkc_ring_alloc`'s `bytes > R/2` ceiling (`R = 128 MiB`) and fails! |
| CPU readback (writeback) | `end_pass_and_submit` ([gxm_vk_draw.cpp:350-370](runtime/gxm/gxm_vk_draw.cpp#L350-L370)), `do_writeback` ([99-121](runtime/gxm/gxm_vk_draw.cpp#L99-L121)) | Copies entire `r->w × r->h × bpp` to `V.ring` on every non-display linear surface with `vw*vh <= 400000`, then point-samples `(x*scale, y*scale)` into `g_gmem` on completion thread. **Critical perf/aliasing bottleneck at N×.** |
| Viewport, Scissor & `pc.fb` | `vk_draw` ([gxm_vk_draw.cpp:890-913](runtime/gxm/gxm_vk_draw.cpp#L890-L913)) | Scales viewport `(vx_off ± |vx_sc|, vy_off - vy_sc, 2|vx_sc|, 2*vy_sc)` and `GXM_REGION_OUTSIDE` scissor `[x0, y0, x1+1, y1+1]` by `S.scale`; pushes `pc.fb = {sc, 1/sc, col->w, col->h}`. |
| Present to swapchain | `vk_present` ([gxm_vk_core.cpp:554-598](runtime/gxm/gxm_vk_core.cpp#L554-L598)), `vkd_find_present_image` ([gxm_vk_draw.cpp:959-991](runtime/gxm/gxm_vk_draw.cpp#L959-L991)) | Looks up `fb.base` in `V.colors`, marks `is_display = true`, blits full `src->w × src->h` with `VK_FILTER_LINEAR` letterboxed by `src->vw : src->vh` (`30:17`) to swapchain. |

---

## 5. Proposed Least-Invasive Architecture for True N× Rendering

Keep **all guest-visible surface dimensions, strides, memory pools, and VRAM addresses 100% untouched**. Perform all scaling cleanly inside `runtime/gxm` with **per-surface scale policy** and **4 targeted backend fixes**.

### 5.1 Step 1 — Per-Surface Scale Policy (`RImg::scale`)
Add `float scale = 1.0f;` to `RImg` ([gxm_vk_internal.h:20-35](runtime/gxm/gxm_vk_internal.h#L20-L35)) and a policy function in `gxm_vk_draw.cpp`:

```cpp
static float color_surface_scale(const SurfaceDesc &cd) {
    if (cd.data == 0xFFFFFFF0u) return 1.0f;                 // replaced by depth-only pass in Step 4
    // Exempt packed bloom/auto-exposure atlas (768x384 U2U10U10U10, CPU readback + u_DxDy kernel)
    if ((cd.format & 0xF1800000u) == 0x60800000u) return 1.0f;
    return V.scale;                                          // 720x408 display/HDR/UI, 360x204 half-HDR, 960x544 ComicMask
}

static float depth_surface_scale(const DepthDesc &ds, uint32_t vw, uint32_t vh, bool has_color, float color_scale) {
    if (has_color) return color_scale;                       // D1 (720x408) must always match C2's scale
    // Depth-only scenes:
    // D3 occlusion Z-buffer (256x384, hardcoded 180x102 + 256x256 clips, occlusion query only) -> 1x
    if (vw <= 256 && vh <= 384) return 1.0f;
    // D2 shadow map (1024x1024 F32M) -> cap at GXM_SHADOW_SCALE (default 2.0f -> 2048x2048)
    return std::min(V.scale, V.shadow_scale);
}
```

**Propagation (all in `gxm_vk_draw.cpp`):**
1. `get_color_img` ([L255](runtime/gxm/gxm_vk_draw.cpp#L255)): compute `float sc = color_surface_scale(cd);`, store `r->scale = sc`, allocate `w = (uint32_t)lroundf(cd.width * sc)`, `h = (uint32_t)lroundf(cd.height * sc)`.
2. `get_depth_img` ([L272](runtime/gxm/gxm_vk_draw.cpp#L272)): accept `float sc`, store `r->scale = sc`, allocate `lroundf(vw * sc) × lroundf(vh * sc)`.
3. `vk_begin_scene` ([L332](runtime/gxm/gxm_vk_draw.cpp#L332)): set `S.scale = S.col ? S.col->scale : S.dep->scale;` (instead of `V.scale`). Viewport, scissor, and `pc.fb` ([L894-912](runtime/gxm/gxm_vk_draw.cpp#L894-L912)) already read `S.scale`, so they automatically follow the active target's scale!
4. `get_crop` ([L221](runtime/gxm/gxm_vk_draw.cpp#L221)): change `const float sc = V.scale;` to `const float sc = r->scale;`, and use consistent `lroundf` for both start `(x0, y0)` and end `(x0 + w, y0 + h)` so `sw = sx1 - sx0`, `sh = sy1 - sy0` never overlap or leave 1-px seams on fractional scales.

### 5.2 Step 2 — Eliminate Depth Staging Copy (Direct `r->view2` Depth Sampling)
In `resolve_tex` ([gxm_vk_draw.cpp:591-597](runtime/gxm/gxm_vk_draw.cpp#L591-L597)) and `get_depth_tap` ([L533-569](runtime/gxm/gxm_vk_draw.cpp#L533-L569)):
- **Depth (`which == 0`, i.e., `D2` shadow map & `D1` depth):** Sample `r->view2` (`VK_IMAGE_ASPECT_DEPTH_BIT`, already created at [gxm_vk_core.cpp:137](runtime/gxm/gxm_vk_core.cpp#L137)) **directly** instead of copying through `V.ring`!
  - Transition `r->img` between `VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL` and `VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL` (or `SHADER_READ_ONLY_OPTIMAL`) when `r != S.dep` and track `r->cur_layout`.
  - Check `VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT` on `D32_SFLOAT` / `D32_SFLOAT_S8_UINT` (mandatory in Vulkan 1.0+ for `D32_SFLOAT` with `NEAREST`; `textureGather` on depth uses `NEAREST` or `LINEAR` without compare, and `linear_ok = false` is already passed at L595).
  - **Result:** Eliminates the `64 MiB` `R/2` overflow crash at `4×`, saves `16–64 MiB/frame` of ring traffic, and removes a full-image copy barrier before every shadow-sampling scene.
- **Stencil (`which == 1`, i.e., `D1` stencil `U8 1RRR`):** Either create a stencil-only `VkImageView` (`VK_IMAGE_ASPECT_STENCIL_BIT` with `tex_map1(swz)` — wait: `S8_UINT` returns `uint` in Vulkan, whereas Gravity Rush's shader samples `sampler2D` float `[0, 1]`, so keeping `DepthTap` R8 copy for stencil is actually **required** to get UNORM `[0,1]`!). At `1 byte/px`, stencil tap is only `1.17 MiB @ 2×`, `2.65 MiB @ 3×`, `4.70 MiB @ 4×` — well within the 128 MiB ring.

### 5.3 Step 3 — Targeted Auto-Exposure Readback (Fix `do_writeback`)
In `end_pass_and_submit` ([gxm_vk_draw.cpp:359-370](runtime/gxm/gxm_vk_draw.cpp#L359-L370)):
- Restrict automatic writeback (`wb_mode() == 1`) **strictly to `U2U10U10U10` (`0x60800000`) surfaces** (i.e. `C6` bloom/exposure atlas). No other surface in Gravity Rush is ever read by the CPU (verified across all 21,314 functions: `FUN_8115e4a4` is the sole pixel readback; `FUN_81005a86` and `FUN_81156aee` only wait on frame notifications and visibility buffers).
- Because Step 1 keeps `C6` at `1×` (`768×384`), the copy drops from `18.8 MiB` (`4×`) / `4.7 MiB` (`2×`) + `37.6 MiB` of wasted HDR copies down to **`1.18 MiB`** (or **`2 KiB`** if we copy only the `(512, 320, 32×16)` sub-region when `vw == 768 && vh == 384`!).
- Even better: if `C6` were ever scaled `> 1×`, `vkCmdBlitImage` with `VK_FILTER_LINEAR` into a `32×16` image before `vkCmdCopyImageToBuffer` avoids point-sampling aliasing in `do_writeback`. At `1×`, 1:1 `memcpy` is exact.

### 5.4 Step 4 — True Depth-Only Render Passes & Scissor/Fractional-Scale Hardening
1. **Depth-only render passes ([gxm_api.cpp:135-138](runtime/gxm/gxm_api.cpp#L135-L138), [gxm_vk_draw.cpp:166-199](runtime/gxm/gxm_vk_draw.cpp#L166-L199), [310-346](runtime/gxm/gxm_vk_draw.cpp#L310-L346)):**
   - Remove the synthetic `0xFFFFFFF0u` color surface in `x_sceGxmBeginScene`. Allow `get_rp(VK_FORMAT_UNDEFINED, dfmt, ...)` to build a 1-attachment depth-only render pass (`colorAttachmentCount = 0`), with `S.col = nullptr` and `S.vw = rt->w, S.vh = rt->h`.
   - Eliminates per-frame alloc/retire thrashing between `D3` (`256×384`) and `D2` (`1024×1024`), and saves a `2048×2048×4` (16 MiB) / `4096×4096×4` (64 MiB) wasted dummy attachment!
   - Also in `get_pipeline` ([gxm_vk_draw.cpp:774](runtime/gxm/gxm_vk_draw.cpp#L774)): set `cb.attachmentCount = (S.cfmt != VK_FORMAT_UNDEFINED) ? 1 : 0`.
2. **Scissor clamping & fractional rounding ([gxm_vk_draw.cpp:898-902](runtime/gxm/gxm_vk_draw.cpp#L898-L902)):**
   - Use `lroundf(c.rc_x0 * sc)` / `lroundf((c.rc_x1 + 1) * sc)`, clamp `x0, y0` to `[0, fw] / [0, fh]` and `x1, y1` to `[x0, fw] / [y0, fh]` so Vulkan validation never sees `offset > extent` or out-of-bounds rects.
3. **Recommended scale presets & desktop window sizing:**
   - Update `vk_init` ([gxm_vk_core.cpp:476](runtime/gxm/gxm_vk_core.cpp#L476)) to allow exact presets / floats up to `4.0f` (or `5.333f` for 4K `3840×2176` on desktop):
     - `GXM_SCALE=2` -> `1440×816` (mobile performance/battery)
     - `GXM_SCALE=2.6667` (`8/3`) -> **`1920×1088`** (exact 2× Vita OLED / 1080p match; `720×8/3 = 1920`, `408×8/3 = 1088`, `360×8/3 = 960`, `204×8/3 = 544` — all 3D/display dims are exact integers because `720, 408, 360, 204` are all divisible by 3! Only `C5` `960×544` rounds `544×8/3 = 1450.67 -> 1451`).
     - `GXM_SCALE=3` -> **`2160×1224`** (**recommended default** for desktop & Snapdragon 8 Elite / Adreno 830: pure integer scale, zero fractional rounding edge cases, downsamples super-crisply to 1080p and fits S25+ 1440p screen beautifully).
     - `GXM_SCALE=4` -> **`2880×1632`** (1440p+ ultra mode).

### 5.5 Optional Phase 2 Enhancements (`shadertool` & `runtime/media`)
- **`ToneMap_VS` (`e5aa3cdf922652a1`) contour outline thickness option**: By default, leave `S2 = 1/720, S3 = 1/408` untouched so Gravity Rush's comic outlines stay faithful to the Vita's artistic screen thickness (`N` hi-res px). Optionally, an env/setting (`GXM_THIN_OUTLINES=1`) can multiply `S2, S3` by `pc.fb.y` (or a dedicated uniform/spec-const) in `e5aa3cdf922652a1` for razor-sharp 1-hi-res-pixel outlines.
- **`gl_PointSize` scaling** ([shadertool/program.py:377](shadertool/program.py#L377)): Emit `gl_PointSize = ({val[0]}) * pc.fb.x;` for ABI correctness (no Gravity Rush shader uses it today).
- **High-DPI PVF fonts (Phase 3)**: Rendering PVF glyphs at `220 * scale` DPI in `runtime/media` would sharpen UI text, but requires either scaling guest glyph buffers (invasive) or intercepting PVF glyph texture lookups in GXM by address; keep out of Phase 1.

---

## 6. Risk Register & Mitigations

| # | Risk | Severity | Concrete Location & Mechanism | Mitigation |
|---|---|---|---|---|
| 1 | **Depth-tap `V.ring` overflow at `4×` (shadows vanish)** | **Critical** | [gxm_vk_draw.cpp:549](runtime/gxm/gxm_vk_draw.cpp#L549), [gxm_vk_core.cpp:246](runtime/gxm/gxm_vk_core.cpp#L246): `4096×4096×4 = 64 MiB` hits `bytes > R/2` limit in `vkc_ring_alloc`. | Replace depth staging copy with direct `r->view2` sampling (§5.2) AND cap shadow scale to `min(V.scale, 2.0f)` (§5.1). |
| 2 | **Per-frame CPU writeback bandwidth & exposure aliasing** | **High** | [gxm_vk_draw.cpp:99-121, 359-370](runtime/gxm/gxm_vk_draw.cpp#L359-L370); `FUN_8115e4a4` ([decomp_005.c:19912](meta/decomp/decomp_005.c#L19912)): currently reads back HDR/UI/bloom (`15–60+ MB/frame`) with nearest point sampling. | Exempt `C6` (`768×384` `U2U10U10U10`) at `1×` and restrict `do_writeback` to `C6`'s `(512, 320, 32×16)` rect only (`2 KiB/frame`, exact 1:1). |
| 3 | **Post-process texel offsets in uniforms (`u_DxDy`) & literals (`1/720, 1/408`)** | **Medium** | Bloom `u_DxDy` (`FUN_8115c2d4:18616-18664`, `e9763b276828aea5`); ToneMap contour `S2=1/720, S3=1/408` (`e5aa3cdf922652a1`); ComicDemo 8-tap `u_v4FrameParam` (`cd885c2b7bfb7458`). | Bloom exempt at `1×` -> exact kernel. ToneMap & ComicDemo offsets are in normalized UV space, preserving constant artistic visual thickness on screen at any `N×`. |
| 4 | **Sub-rectangle / strided-texture sampling & ping-pong self-sampling** | **Medium** | `C6` bloom atlas uses 9 `LINEAR_STRIDED` sub-rects (`FUN_8115bf8c:18449-18515`); `get_crop` ([gxm_vk_draw.cpp:220-252](runtime/gxm/gxm_vk_draw.cpp#L220-L252)) currently uses global `V.scale` and `floor`/`ceil` mix. | Keeping `C6` at `1×` completely eliminates fractional sub-rect drift on the only sub-rect-sampled colour surface in the game; update `get_crop` to use `r->scale` + `lroundf` for safety. |
| 5 | **Depth-only `0xFFFFFFF0` dummy color thrashing & VRAM waste** | **High** | [gxm_api.cpp:137](runtime/gxm/gxm_api.cpp#L137): `D3` (`256×384`) and `D2` (`1024×1024`) share `0xFFFFFFF0`, reallocating every frame (`16–64 MiB` dummy RGBA8). | Implement true 0-color-attachment depth-only render passes (§5.4). |
| 6 | **Shadow bias (`sceGxmSetFrontDepthBias`) at higher shadow res** | **Low** | `FUN_8115face` ([decomp_005.c:21106](meta/decomp/decomp_005.c#L21106)) sets `bias_factor = *(float*)(param_3+0x4d0)`, `bias_units = 1`. | `slopeScaledDepthBias` scales automatically with shadow texel size (reducing peter-panning at `2×`); verify no shadow acne appears at `2×` (`2048×2048`), and keep `GXM_SHADOW_SCALE` tunable. |
| 7 | **UI pixel snapping, fractional scale seams & ComicDemo mask rounding** | **Low–Med** | UI runs in virtual `960×544` (`FUN_813b7e04`), `u_v4Scissor` scaled `×0.75` (`FUN_813d97c8`), `C5` mask is `960×544`. At `8/3×`, `544×8/3 = 1450.67` rounds by `0.33 px`. | Prefer integer scales (`2×`, `3×`, `4×`) as default presets; test `8/3×` (`1920×1088`) on ComicDemo cutscenes & menu sprite atlases for 1-px bleed. |
| 8 | **Half-res custom-MSAA render target (`param_5 == 1`)** | **Low–Med** | `FUN_81004738` ([decomp_000.c:5922-5928](meta/decomp/decomp_000.c#L5922-L5928)) creates `360×204` RT (`param_2+0x24f0`) attached to `720×408` `C2+D1`, toggled when `*(char*)(param_3+0x9a0) != 0` (`FUN_8100c9f4:13076`, set in `FUN_81159c46:16189`). | Currently `vk_begin_scene` ignores `rt->w/h` when `cd` is valid, rendering at full `720*N × 408*N` — verify `FUN_81156756` viewport (`rt->w, rt->h = 360×204`!) does **not** shrink viewport to the top-left quadrant of `720×408` when `param_3+0x9a0 == 1`! **Check:** in `FUN_81004738:6000-6003`, `rt->w/h` is stored as `360×204`, so `FUN_81156756` sets a `360×204` viewport on a `720×408` `C2` surface! If `param_3+0x9a0` triggers in gameplay (heavy particle/alpha scenes), scaling `rt->w/h` vs `cd.width/height` must match Vita's `2×2` MSAA-downscale coordinate mapping (viewport `360×204` fills full `720×408` surface on Vita!). Flag for runtime trace check. |
| 9 | **Mobile GPU tile memory & `fb_fetch` (`Path A`) cost at `N×`** | **Medium** | 327/505 fragment shaders use `fb_fetch` (`VK_EXT_rasterization_order_attachment_access` on Adreno 830). Pixel count grows as `N²` (`3× = 9×` Vita pixels). | Exempting `C6` bloom & `D3` occlusion, eliminating depth staging copies & HDR writebacks, and capping shadow map at `2×` keeps `3×` (`2160×1224`) well within Adreno 830's 60 fps budget. |

### 6.1 VRAM & Per-Frame Staging Memory Budget (With Proposed Fixes)

| Surface | Format (bpp) | `1×` (Vita) | `2×` (`1440×816`) | `8/3×` (`1920×1088`) | `3×` (`2160×1224`) | `4×` (`2880×1632`) |
|---|---|---:|---:|---:|---:|---:|
| C1 Display ×3 | RGBA8 (4 B) | 3.4 MiB | 13.4 MiB | 23.9 MiB | 30.2 MiB | 53.7 MiB |
| C2 Main HDR | RGBA16F (8 B) | 2.2 MiB | 9.0 MiB | 15.9 MiB | 20.2 MiB | 35.8 MiB |
| C3 Half HDR | RGBA16F (8 B) | 0.6 MiB | 2.2 MiB | 4.0 MiB | 5.0 MiB | 9.0 MiB |
| C4 2D Capture | RGBA8 (4 B) | 1.1 MiB | 4.5 MiB | 8.0 MiB | 10.1 MiB | 17.9 MiB |
| C5 Comic Mask | R8 (1 B) | 0.5 MiB | 2.0 MiB | 3.5 MiB | 4.5 MiB | 8.0 MiB |
| C6 Bloom (`1×`) | RGB10A2 (4 B) | 1.1 MiB | **1.1 MiB** | **1.1 MiB** | **1.1 MiB** | **1.1 MiB** |
| D1 Depth+Stencil | D32S8 (5 B) | 1.4 MiB | 5.6 MiB | 10.0 MiB | 12.6 MiB | 22.4 MiB |
| D1 Stencil Tap | R8 (1 B) | 0.3 MiB | 1.1 MiB | 2.0 MiB | 2.5 MiB | 4.5 MiB |
| D2 Shadow (`≤2×`) | D32F (4 B) | 4.0 MiB | **16.0 MiB** | **16.0 MiB** | **16.0 MiB** | **16.0 MiB** |
| D3 Occlusion (`1×`) | D32F (4 B) | 0.4 MiB | **0.4 MiB** | **0.4 MiB** | **0.4 MiB** | **0.4 MiB** |
| **Total RT VRAM** | | **15.0 MiB** | **55.3 MiB** | **84.8 MiB** | **102.6 MiB** | **168.8 MiB** |
| **Ring Copy / Frame (after fixes)** | Stencil tap + `32×16` wb | 0.3 MiB | **1.1 MiB** | **2.0 MiB** | **2.5 MiB** | **4.5 MiB** |
| *(Ring Copy / Frame BEFORE fixes)* | *All taps + all linear wb* | *~10 MiB* | *~41 MiB* | *~73 MiB* | *~93 MiB* | ***>160 MiB (FAILS!)*** |

---

## 7. Implementation & Verification Checklist (For `runtime/gxm` Owner)

1. **`runtime/gxm/gxm_vk_internal.h`**:
   - Add `float scale = 1.0f;` and `VkImageLayout cur_layout = VK_IMAGE_LAYOUT_UNDEFINED;` to `RImg`.
   - Add `float shadow_scale = 2.0f;` to `VkS` (populated from `GXM_SHADOW_SCALE` in `vk_init`, default `2.0f`).
2. **`runtime/gxm/gxm_api.cpp`**:
   - In `x_sceGxmBeginScene` ([L135-138](runtime/gxm/gxm_api.cpp#L135-L138)): pass `cd.valid = false` for depth-only scenes instead of fabricating `0xFFFFFFF0u`, and pass `rt->w, rt->h` through to `vk_begin_scene`.
3. **`runtime/gxm/gxm_vk_draw.cpp`**:
   - Add `color_surface_scale` / `depth_surface_scale` (§5.1) and propagate `RImg::scale` to `S.scale`, `get_crop`, `get_depth_img`, and `do_writeback`.
   - Update `get_rp`, `begin_pass`, `get_pipeline`, and `vk_begin_scene` to support `S.col == nullptr` (true depth-only render passes, `colorAttachmentCount = 0`).
   - Update `resolve_tex` / `get_depth_tap` to sample `r->view2` directly for `which == 0` (depth) with proper layout barriers (`DEPTH_STENCIL_ATTACHMENT_OPTIMAL <-> DEPTH_STENCIL_READ_ONLY_OPTIMAL`), keeping `DepthTap` staging copy only for `which == 1` (stencil).
   - Restrict `end_pass_and_submit` writeback ([L359](runtime/gxm/gxm_vk_draw.cpp#L359)) to `(r->gfmt & 0xF1800000u) == 0x60800000u` (and optionally sub-rect `(512, 320, 32×16)` when `r->vw == 768 && r->vh == 384`).
   - Harden `get_crop` and `vk_draw` scissor rounding with `lroundf` + bounds clamping.
   - Add a `GXM_TRACE` warning if `rt && cd.valid && (rt->w != cd.width || rt->h != cd.height)` to detect if the `param_5 == 1` (`360×204` custom-MSAA) RT ever activates in gameplay.
4. **Verification Matrix**:
   - Run at `GXM_SCALE=1`, `2` (`1440×816`), `2.6667` (`1920×1088`), `3` (`2160×1224`), `4` (`2880×1632`) with `GXM_DUMP_TARGETS` and `GXM_VALIDATION=1` (when validation layer available):
     - Confirm shadows render cleanly at `4×` (no `get_depth_tap` ring failure).
     - Confirm auto-exposure brightness/tone-map matches `1×` across all scales (`C6` at `1×` + `32×16` readback).
     - Confirm bloom halo radius, water/gravity-field refraction (`0373011fffc213cc`), fog (`8373230bf390d23c`), ComicDemo panels (`cd885c2b7bfb7458`), and UI scissor (`FUN_813d97c8`) align pixel-accurately at `2×`, `8/3×`, `3×`, and `4×`.
     - Confirm zero `0xFFFFFFF0` target allocations and `< 5 MiB/frame` ring staging traffic at `4×`.
