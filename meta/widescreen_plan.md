# Widescreen Rendering Plan (20:9 / 19.5:9 / Ultrawide) — Gravity Rush Static Recompilation Port

> **Status**: Analysis & Implementation Blueprint (read-only analysis; no runtime/game code modified).  
> **Target**: Fill modern phone aspect ratios (e.g. Samsung Galaxy S25+ `3120×1440` = `13:6` ≈ `19.5:9` = `2.1667:1`, standard `20:9` = `2.2222:1`, ultrawide `21:9` = `2.3333:1`) with **Hor+ 3D gameplay** instead of pillarboxing `16:9` (`720×408` native / `960×544` logical), addressing [feedback_s25_1.md](meta/feedback_s25_1.md) item #10 while remaining fully composable with [hires_plan.md](meta/hires_plan.md).  
> **Reference binary**: `<dump>/PCSA00011/eboot.bin.elf` (`seg0`: file `0x1000` → vaddr `0x81000000`, `filesz 0x5253c8`; `seg1`: file `0x527000` → vaddr `0x81526000`, `filesz 0x816f4`).

---

## Executive Summary

1. **The 3D camera aspect ratio is governed by a single master global**: `*DAT_8168cce8` (an 8-byte `CameraView` struct `{ float aspect; Camera *cam; }` whose pointer sits at fixed guest BSS address `0x8168cce8`). It is initialized **once** at boot in `FUN_81157210` (`0x8115734a`/`0x8115734e`) to `16.0f / 9.0f = 1.7777778f` (`0x3fe38e39`) and never overwritten afterward across all 161 callers of its getter `FUN_81157204()`.
2. **Projection math is already Hor+**: `FUN_811626d4` computes `f = cot(fovY / 2)`, `m[0][0] = f / aspect`, `m[1][1] = f`. Increasing `aspect` keeps vertical FOV locked and expands horizontal FOV symmetrically with zero distortion.
3. **CPU frustum culling and GPU occlusion culling both adapt automatically**: `FUN_8115b808` passes the widened `ViewProj` into `FUN_811efb48`, which inverts `ViewProj` and unprojects the 8 NDC corners `(±1, ±1, ±1, 1)` to extract the 6 world-space frustum planes. GPU occlusion (`D3`, `180×102` tile in `FUN_810186da`) likewise projects bounding boxes through the widened `ViewProj`. There is **no stale-16:9 CPU frustum culling pop-in**.
4. **Two clean ways to drive the aspect ratio**:
   - **Static `--patches` JSON** (compatible with `tools/patches60.py` and `recomp/main.py --patches`): 4 Stage-1 + 2 Stage-2 Thumb-2 `movw`/`movt` entries (all 18 entries for S25+ `13:6`, `20:9`, and `21:9` verified `PASS` against `eboot.bin.elf` via `tools/patches60.py:verify_entry()`).
   - **Dynamic runtime sync (recommended for shipping multi-device APKs)**: Write `target_aspect = clamp(swap_w / swap_h, 16/9, 2.4)` directly into `*(float*)(guest_mem + *(uint32_t*)(guest_mem + 0x8168cce8))` once initialized — zero recompilation per phone aspect ratio!
5. **`runtime/gxm` widening is minimal and clean**: Split uniform `V.scale` into anisotropic `(scale_x, scale_y)` on full-screen surfaces (`C1`, `C2`, `C3`, `C4`, `D1`), keep fixed-resolution atlases (`C6` bloom, `D2` shadow, `D3` occlusion) and `C5` ComicDemo mask at 1×/16:9, change **1 line** in [shadertool/program.py](shadertool/program.py#L427) so `fragpos.xy` uses per-axis `(inv_sx, inv_sy)` and viewport offset from `pc.fb`, and fix [gxm_vk_core.cpp](runtime/gxm/gxm_vk_core.cpp#L613-L617) (`vk_present`) to blit using `src->w : src->h` instead of `src->vw : src->vh`.
6. **HUD / UI / ComicDemo / Cutscenes**: All 2D UI, HUD, ComicDemo, fades, and movie quads execute in `FUN_810460a4` inside the Display `C1` scene using just **5 identifiable vertex shaders** (`0x815970e4..0x81597a54`). Rendering HUD/ComicDemo/Movies in a **16:9-centred viewport** (while keeping `ToneMap`, screen fades `0x815975a4`, and `C4` pause captures full-width) gives crisp unstretched UI and safe cutout clearance on S25+, with a straightforward fix for world-to-screen HUD markers (`FUN_8118d702`) so reticles and waypoints stay locked to 3D targets even in the side wings.

---

## 1. Reverse-Engineering Findings

### 1.1 Native Resolution vs. Logical UI Space

As established in [hires_plan.md](meta/hires_plan.md), Gravity Rush renders its 3D scene and display framebuffer at **`720×408`** (exact `3/4` of PS Vita's `960×544` OLED, aspect `720/408 = 960/544 = 30/17 = 1.7647059 = 0x3fe1e1e2`), while 2D UI layout coordinates live in logical **`960×544`** space. Interestingly, the 3D camera itself uses **`16/9 = 1.7777778 = 0x3fe38e39`** (~0.74% wider than `30/17`).

### 1.2 Complete 3D Camera Projection & Aspect Pipeline

Exhaustive binary scans of `seg0` and `seg1` for float literals and Thumb-2 `movw`/`movt` immediate pairs (`±1.7647059`, `±1.7777778`, `±0.5667`, `±0.5625`, `960`, `544`, `720`, `408`) plus auditing all 161 callers of `FUN_81157204()` revealed the entire 3D projection chain:

```
FUN_81157210 (startup, decomp_005.c:12227)
  0x8115734a: movw r1, #0x8e39  ; 0x3fe38e39 = 16.0f / 9.0f = 1.7777778f
  0x8115734e: movt r1, #0x3fe3
  0x81157352: vmov s4, r1 -> FUN_81157514() -> *DAT_8168cce8 = 1.7777778f
                                                (CameraView struct: [0]=aspect, [1]=Camera* DAT_8168cce4)
         │  (read-only for the entire lifetime of the process)
         ▼
FUN_8114ec2c (main loop, decomp_005.c:1508)
  └─► FUN_81157442 (decomp_005.c:12298)
        loads s0 = cam->fovY, s1 = *DAT_8168cce8 (aspect), s2 = cam->zNear, s3 = cam->zFar
        └─► FUN_81157d92 (sole caller, decomp_005.c:13454)
              writes ccam + {0x158: fovY, 0x15c: aspect, 0x160: zNear, 0x164: zFar}
                     │
                     ▼
              FUN_811626d4 (decomp_005.c:23411, called from FUN_81161e2a & FUN_81014aa8)
                f = cot(fovY / 2)
                Proj[0][0] = f / aspect   ◄── Hor+ projection! Vertical FOV preserved
                Proj[1][1] = f
                writes Proj (ccam+0x98..0xd7) & ViewProj = Proj * View (ccam+0xd8..0x117)
                     │
                     ▼
              FUN_8100b69e -> FUN_8100b070 (decomp_000.c:11970-12176)
                copies Proj, View, ViewProj, {fovY, aspect, zNear, zFar} -> render_engine+0x40b8..0x429c
                     │
                     ▼
              FUN_81158f5a (decomp_005.c:15247) initializes render_ctx+0x12c = 0x3fe1e1e2 (960/544)
              FUN_8115b808 (decomp_005.c:17753) overwrites render_ctx+0x20..0x204 from render_engine
                └─► FUN_811efb48(render_ctx+0x130 /*ViewProj*/, +0x888 /*planes*/, +0x948 /*signs*/)
                      inverts ViewProj, unprojects 8 NDC corners (±1,±1,±1,1) -> 6 world frustum planes!
```

**All 15 readers of `*DAT_8168cce8` (via `FUN_81157204()`)**:
1. **Main renderer (`FUN_81157442` → `FUN_81157d92` → `FUN_811626d4`)**: 1 caller. Drives every 3D scene pass (main HDR `C2`, half HDR `C3`, occlusion `D3`).
2. **Helper Proj/ViewProj builders (`FUN_8115751c` → `FUN_81157168` → `FUN_81156fbc`, and `FUN_8115752a` → `FUN_81156fbc`)**: 9 callers (`FUN_810593c2`, `FUN_81111a98`, `FUN_8118d702` [world-to-screen], `FUN_81195ce6`, `FUN_811992aa`, `FUN_811b8688`, `FUN_81403a70`, `FUN_81403bf8`, `FUN_810f6964`). All automatically inherit `*DAT_8168cce8`.
3. **Camera frustum collision raycasters (4 callers)**: `FUN_8105f4d6`, `FUN_8106507c`, `FUN_810688ea`, `FUN_810dadc0`. All read `*DAT_8168cce8` alongside `tan(fovY/2)` (`FUN_81246758`) so camera wall-avoidance rays widen automatically with the wider horizontal frustum!

**Additional aspect-ratio constants found in game code & shaders**:

| Location | Function / Asset | Constant | Purpose | Action |
|---|---|---|---|---|
| `0x8115734a` + `0x8115734e` | `FUN_81157210` (`decomp_005.c:12227`) | `0x3fe38e39` (`16/9 = 1.7778`) | Initializes master `*DAT_8168cce8` | **Patch (Stage 1)** / Runtime sync |
| `0x81159020` + `0x81159026` | `FUN_81158f5a` (`decomp_005.c:15247`) | `0x3fe1e1e2` (`960/544 = 1.7647`) | Per-frame default for `render_ctx+0x12c` | **Patch (Stage 1)** (safety/fallback) |
| `0x8101a326` + `0x8101a332` | `FUN_8101a2c8` (`decomp_000.c:26650`) | `0xbfe1e1e2` (`-1.7647`) | Sets `mat+0x38 = param * -aspect` → `u_f4Param1.z` of refraction shader `0x8152b838` (`fb68eedb19e7ac59`) | **Patch (Stage 2)** (preserves isotropic refraction) |
| `0x81561998` (`b5a9bb52000a9fd5`) & `0x81561bc0` (`86052be67c2b1e56`) | Embedded GXP FS (`u_fDistortionScale`, `u_bgTex`) | `0x3fe1e1e2`, `0xc061e1e2` (`1.7647`, `-3.5294`) | Normal-map ripple offset scale on `u_bgTex` (`fragpos * (1/720, 1/408)`) | Leave untouched (UV base exact via `pc.fb`; ~23% wider ripple amplitude is imperceptible) |

### 1.3 2D HUD / UI Pipeline & Coordinate Anchoring

Every frame's final display pass is orchestrated by **`FUN_8114ed92`** (`decomp_005.c:1549`):

```c
if (param_1 & 2) FUN_81006cc0();                  // 3D offscreen passes (D2 shadow, C2 HDR, C3 half, C6 bloom, D3 occ)
FUN_81005856(&DAT_81660ac0, (param_1 & 0x40)!=0); // Select Display C1 (720x408) backbuffer
if (param_1 & 2) FUN_81006c8c(auStack_10);        // Begin C1 scene + ToneMap (VS 0x8158f9cc, C2+C6 -> C1)
if (param_1 & 4) FUN_810460a4();                  // ALL 2D HUD, UI, ComicDemo, pause capture C4, screen fades on C1!
FUN_810058f0(&DAT_81660ac0);                      // sceGxmEndScene on C1
```

Key architectural properties of the 2D HUD/UI system (`FUN_810460a4`, `decomp_001.c:2606`):
- **Single-scene composition**: `FUN_810460a4` draws directly into the **already-open `C1` (`720×408`) scene** right after `ToneMap` (`FUN_8115d6d6`). There is no separate `sceGxmBeginScene` for HUD.
- **Logical `960×544` coordinates**:
  - Layout anchors use center-origin offsets (`x * 100.0 + 480.0` in `FUN_813dcb00`, `decomp_004.c:14015,45368`, `decomp_008.c:4175`; `param * 960 * 0.5 + 480`, `param * 544 * 0.5 + 272` in `FUN_8140ddf4..e284`).
  - `FUN_813b7e04` (`decomp_016.c:7804-7811`) converts `960×544` screen positions to NDC `[-1, 1]` using `x * 0.0020833334 - 1.0` (`2/960`) and `1.0 - y * 0.0036764706` (`2/544`).
  - UI scissor defaults to `(0, 0, 960, 544)` (`FUN_81044dd6`, `FUN_81381220`). `FUN_813d97c8` (`decomp_016.c:40742`) scales `u_v4Scissor` by `0.75` (`720×408`) to compare against `fragpos.xy` (`gl_FragCoord.xy * pc.fb.y`).
  - World-to-screen projection (`FUN_8118d702`, `decomp_006.c:25149-25150`) projects 3D points via `FUN_8115751c` (using `*DAT_8168cce8`) and maps clip NDC `[-1, 1]` to `[0, 960] × [0, 544]`:
    ```c
    screen_x = (ndc_x * 0.5f + 0.5f) * 960.0f;
    screen_y = (ndc_y * -0.5f + 0.5f) * 544.0f;
    ```
  - Lock-on / gravity-kick targeting (`FUN_8105637c`, `decomp_001.c:19880-19888`) calls `FUN_8118d844 → FUN_8118d702` and normalizes by `960.0` and `544.0`, scaling vertical delta by `544.0 / 960.0` for a circular screen-space lock-on radius.
- **Complete inventory of 2D/UI/ComicDemo GXP vertex shaders** (`seg1` `0x815970e4..0x81597a54`):

| GXP VA | Size | SHA-256 prefix (`shadertool`) | Inputs / Uniforms | Role |
|---|---|---|---|---|
| `0x8158f9cc` | `0x17d` | `af1c5abe5e6638c5` | `i_f4PositionTexcoord` | **3D ToneMap VS** (HDR `C2` + Bloom `C6` → `C1`) — MUST stay full-width |
| `0x815970e4` | `0x178` | `9bf6fe700d2e8a8f` | `i_f3Position`, `i_f2Map1`, `i_f4Color`, `u_v4MasterColor` | **2D pass-through NDC quad VS** (UI sprites, `C4` pause capture blit in `FUN_8104590a`, Movie quad) |
| `0x815975a4` | `0x128` | `36725cd43c720772` | `i_f3Position`, `i_f4Color1` | **2D solid color quad VS** (full-screen fades, transitions, solid rects) |
| `0x815976cc` | `0x155` | `faff92cca897344f` | `i_f3Position`, `u_m4ModelViewProjection` | **ComicDemo mask VS** (renders panel masks into `C5` `960×544`) |
| `0x81597824` | `0x22e` | `f713500b26112033` | `i_f3Position`, `i_f2Map1`, `i_f4Color1`, `u_m4ModelViewProjection`, `u_v4MasterColor`, `u_m3UVMatrix` | **Main 2D UI / HUD / ComicDemo textured mesh VS** |
| `0x81597a54` | `0x46d` | `7d26b8c8e0830f45` | Same + `i_f4SkinIndices`, `i_f4SkinWeight`, `u_aSkinMatrices` | **Skinned 2D UI / ComicDemo mesh VS** |

All 9 UI/ComicDemo `fragpos` fragment shaders (`0x8159811c`, `0x815982e0`, `0x81598954`, `0x81598c28`, `0x815997dc`, `0x81599c00`, `0x8159a40c`, `0x8159a800`, `0x8159ac50`) sample the `C5` mask texture via `fragpos.xy * vec2(1/720, 1/408)` and/or compare `fragpos.xy` against `u_v4Scissor` (scaled to `720×408` by `FUN_813d97c8`).

### 1.4 How Cutscene Cameras Differ

Gravity Rush uses three distinct cutscene presentation types:

1. **Real-Time 3D In-Engine Cutscenes** (`FixedCamera` `FUN_813ff9b8`, `FocusCamera` `FUN_814001f0`, `AppleCamera` `FUN_813f81c4`, managed by `CameraManager` `FUN_810dab3c` / `FUN_810dadc0`):
   - **Zero separate projection pipeline**: All camera subclasses only write pose, `fovY`, `zNear`, and `zFar` to `DAT_8168cce4` (`Camera`), which is read every frame by `FUN_81157442` together with `*DAT_8168cce8`.
   - **Result**: Real-time 3D cutscenes automatically render in true Hor+ widescreen with zero extra patches! (See §5 for edge-staging risk and optional gameplay-only gating.)
2. **ComicDemo (Interactive Motion-Comic Cutscenes)**:
   - Initialized in `FUN_81129538` (`decomp_004.c:35396`), which creates `C5` (`960×544` RGBA8 mask surface).
   - `FUN_813da534` (`decomp_016.c:41755`) computes parallax/gyro camera transforms around fixed `480.0 × 272.0` half-screen constants and draws 2.5D art panels through `0x815976cc` / `0x81597824` / `0x81597a54` masked by `C5` (`0x8159811c..0x8159a800`).
   - **Result**: ComicDemo artwork is strictly authored for a 16:9 canvas with hard panel borders. It **must stay 16:9 pillarboxed** (handled automatically by the 16:9-centred 2D viewport in §3).
3. **Pre-Rendered Video (`SceAvPlayer` / `SceVideodec`)**:
   - Decoded 16:9 H.264 frames (`runtime/media/videodec.inc.c`) are displayed as a textured quad via `2D_VS` (`0x815970e4`) on `C1`.
   - **Result**: Automatically pillarboxed at 16:9 when `0x815970e4` (non-`C4`-capture) draws use the 16:9-centred viewport — no stretched movies.

---

## 2. Part (a): Projection Aspect Patches (`tools/patches60.py` / `recomp --patches`)

### 2.1 Verification Against `eboot.bin.elf`

All 6 patch addresses lie in `seg0` (file offset `0x1000` → vaddr `0x81000000`, Thumb-2 code):

| Site | VAddr | File Offset | Original Bytes | Original Thumb-2 Disassembly | Function |
|---|---|---|---|---|---|
| Master aspect lo | `0x8115734a` | `0x15834a` | `48f63961` | `movw r1, #0x8e39` | `FUN_81157210` (`*DAT_8168cce8 = 16/9`) |
| Master aspect hi | `0x8115734e` | `0x15834e` | `c3f6e371` | `movt r1, #0x3fe3` | `FUN_81157210` (`0x3fe38e39 = 1.7777778f`) |
| RenderCtx default lo | `0x81159020` | `0x15a020` | `4ef2e211` | `movw r1, #0xe1e2` | `FUN_81158f5a` (`render_ctx+0x12c = 960/544`) |
| RenderCtx default hi | `0x81159026` | `0x15a026` | `c3f6e171` | `movt r1, #0x3fe1` | `FUN_81158f5a` (`0x3fe1e1e2 = 1.7647059f`) |
| Refraction `-aspect` lo | `0x8101a326` | `0x01b326` | `4ef2e210` | `movw r0, #0xe1e2` | `FUN_8101a2c8` (`0x8152b838` `u_f4Param1.z`) |
| Refraction `-aspect` hi | `0x8101a332` | `0x01b332` | `cbf6e170` | `movt r0, #0xbfe1` | `FUN_8101a2c8` (`0xbfe1e1e2 = -1.7647059f`) |

> **All 18 entries below** (3 aspect profiles × 6 instructions) were verified directly against `<dump>/PCSA00011/eboot.bin.elf` using `tools/patches60.py:verify_entry()` + Capstone `CS_ARCH_ARM | CS_MODE_THUMB` — **18/18 PASS** (exact byte match, identical instruction count/length/mnemonic/register, immediate-only diff).

### 2.2 Ready-to-Use `--patches` JSON (Profile 1: Samsung Galaxy S25+ `3120×1440` = `13:6` = `19.5:9` = `2.1666667f`)

Compatible directly with `recomp/main.py --patches <file.json> --patch-stage 2` (and verifiable by `tools/patches60.py` when `expected_size: 4` is kept):

```json
{
  "target": "PCSA00011",
  "profile": "widescreen_13_6_s25plus",
  "aspect": 2.1666667,
  "patches": [
    {
      "id": "ws_master_aspect_lo_s25plus",
      "stage": 1,
      "kind": "thumb_insn",
      "addr": "0x8115734a",
      "expected_size": 4,
      "orig": "48f63961",
      "new": "4af6ab21",
      "what": "FUN_81157210: master camera aspect (*DAT_8168cce8) low half -> 2.1666667 (0x400aaaab); movw r1, #0x8e39 -> movw r1, #0xaaab"
    },
    {
      "id": "ws_master_aspect_hi_s25plus",
      "stage": 1,
      "kind": "thumb_insn",
      "addr": "0x8115734e",
      "expected_size": 4,
      "orig": "c3f6e371",
      "new": "c4f20a01",
      "what": "FUN_81157210: master camera aspect (*DAT_8168cce8) high half -> 2.1666667 (0x400aaaab); movt r1, #0x3fe3 -> movt r1, #0x400a"
    },
    {
      "id": "ws_renderctx_aspect_lo_s25plus",
      "stage": 1,
      "kind": "thumb_insn",
      "addr": "0x81159020",
      "expected_size": 4,
      "orig": "4ef2e211",
      "new": "4af6ab21",
      "what": "FUN_81158f5a: render_ctx+0x12c default aspect low half -> 2.1666667 (0x400aaaab); movw r1, #0xe1e2 -> movw r1, #0xaaab"
    },
    {
      "id": "ws_renderctx_aspect_hi_s25plus",
      "stage": 1,
      "kind": "thumb_insn",
      "addr": "0x81159026",
      "expected_size": 4,
      "orig": "c3f6e171",
      "new": "c4f20a01",
      "what": "FUN_81158f5a: render_ctx+0x12c default aspect high half -> 2.1666667 (0x400aaaab); movt r1, #0x3fe1 -> movt r1, #0x400a"
    },
    {
      "id": "ws_refract_aspect_lo_s25plus",
      "stage": 2,
      "kind": "thumb_insn",
      "addr": "0x8101a326",
      "expected_size": 4,
      "orig": "4ef2e210",
      "new": "4af6ab20",
      "what": "FUN_8101a2c8: refraction shader 0x8152b838 -aspect low half -> -2.1666667 (0xc00aaaab); movw r0, #0xe1e2 -> movw r0, #0xaaab"
    },
    {
      "id": "ws_refract_aspect_hi_s25plus",
      "stage": 2,
      "kind": "thumb_insn",
      "addr": "0x8101a332",
      "expected_size": 4,
      "orig": "cbf6e170",
      "new": "ccf20a00",
      "what": "FUN_8101a2c8: refraction shader 0x8152b838 -aspect high half -> -2.1666667 (0xc00aaaab); movt r0, #0xbfe1 -> movt r0, #0xc00a"
    }
  ]
}
```

### 2.3 Verified Byte Table for `20:9` (`2.2222222f`) and `21:9` (`2.3333333f`)

| VAddr | File Off | `orig` | **`13:6` / S25+ (`0x400aaaab`)** | **`20:9` (`0x400e38e4`)** | **`21:9` (`0x40155555`)** |
|---|---|---|---|---|---|
| `0x8115734a` | `0x15834a` | `48f63961` | `4af6ab21` (`#0xaaab`) | `43f6e401` (`#0x38e4`) | `45f25551` (`#0x5555`) |
| `0x8115734e` | `0x15834e` | `c3f6e371` | `c4f20a01` (`#0x400a`) | `c4f20e01` (`#0x400e`) | `c4f21501` (`#0x4015`) |
| `0x81159020` | `0x15a020` | `4ef2e211` | `4af6ab21` (`#0xaaab`) | `43f6e401` (`#0x38e4`) | `45f25551` (`#0x5555`) |
| `0x81159026` | `0x15a026` | `c3f6e171` | `c4f20a01` (`#0x400a`) | `c4f20e01` (`#0x400e`) | `c4f21501` (`#0x4015`) |
| `0x8101a326` | `0x01b326` | `4ef2e210` | `4af6ab20` (`#0xaaab`) | `43f6e400` (`#0x38e4`) | `45f25550` (`#0x5555`) |
| `0x8101a332` | `0x01b332` | `cbf6e170` | `ccf20a00` (`#0xc00a`) | `ccf20e00` (`#0xc00e`) | `ccf21500` (`#0xc015`) |

> **Note on `recomp/main.py` compatibility**: `recomp/main.py:apply_patches()` applies patches to the in-memory ELF image *before* lifting instructions to C, so Thumb-2 `movw`/`movt` pairs are automatically lifted with the patched float immediate. Entries can be merged directly into `patches60.json` (or passed as a separate JSON if `recomp/main.py` accepts multiple `--patches` files).

### 2.4 Recommended Enhancement: Dynamic Runtime Aspect Sync (Single APK for All Devices)

Static binary patches lock the recompiled C code to one phone aspect ratio (`13:6`, `20:9`, or `21:9`). Because `DAT_8168cce8` lives at a **fixed guest BSS virtual address (`0x8168cce8`)** and is strictly read-only after `FUN_81157210`, the native runtime (`runtime/gxm` on swapchain create/resize or once per `vk_present`) can dynamically synchronize the camera aspect to **any** display or window aspect ratio at zero CPU cost:

```c
// Called once per frame in gxm_vk_core.cpp (after swapchain is known and guest_mem is mapped):
// Only active when GR_WIDESCREEN=1 (default on Android if swapchain aspect > 1.85).
static constexpr uint32_t kGuestCameraViewPtrVA = 0x8168cce8u;
uint32_t cam_view_va = *(const uint32_t *)(guest_mem + kGuestCameraViewPtrVA);
if (cam_view_va >= 0x81000000u && cam_view_va < guest_mem_end - 8) {
    float *aspect_ptr = (float *)(guest_mem + cam_view_va);
    // Sanity check: only overwrite if it holds a plausible camera aspect [1.5, 3.0]
    if (*aspect_ptr > 1.5f && *aspect_ptr < 3.0f) {
        *aspect_ptr = g_target_aspect; // e.g. clamp((float)V.ext.width / V.ext.height, 16.0f/9.0f, 2.4f)
    }
}
```

- **Why this pairs well with static patches**:
  - Use the **static JSON patch** (Stage 1+2) for immediate validation and fixed-target builds (and to fix `FUN_8101a2c8`'s `-1.7647` refraction constant, which is baked into materials at load time).
  - Use **dynamic `*DAT_8168cce8` sync** for shipping Android/Windows builds so resizing a Windows window or running on a `19.5:9` S25+, `20:9` Pixel, `21:9` Sony Xperia, or `16:9` tablet works seamlessly out of the box without rebuilding `recomp`.

---

## 3. Part (b): `runtime/gxm` Widening Architecture

### 3.1 Core Principle: Anisotropic Host Dimensions, Unchanged Guest Metadata

Guest game code must continue to observe the **exact Vita dimensions, strides, and VRAM pointers** (`720×408`, stride `768`/`720`, `960×544` for `C5`, etc.) so guest VRAM allocators, surface structs, and texture descriptors never break.

Instead of a single scalar `V.scale` (currently `gxm_vk_internal.h:158` & `gxm_vk_core.cpp:113`), `runtime/gxm` defines a **per-axis render scale**:

```cpp
// Native Vita framebuffer aspect (720 / 408 = 30 / 17 = 1.7647059f)
static constexpr float kVitaFbAspect = 720.0f / 408.0f;

// Target display aspect (e.g. 3120/1440 = 2.1667 on S25+, or from GR_ASPECT / swapchain)
float target_aspect = clamp((float)V.ext.width / (float)V.ext.height, kVitaFbAspect, 2.40f);
float wide_ratio    = widescreen_enabled ? (target_aspect / kVitaFbAspect) : 1.0f;

// Composable with meta/hires_plan.md (GR_RES_SCALE, e.g. 2.0 or 3.0):
float scale_y = res_scale;               // e.g. 2.0f -> 816px tall; 3.0f -> 1224px tall
float scale_x = res_scale * wide_ratio;  // e.g. at 2x on S25+: 2.0 * 1.2278 = 2.4556 -> 1768x816
                                         //      at 3x on S25+: 3.0 * 1.2278 = 3.6833 -> 2652x1224
                                         //      at 3.53x (native 1440p height): 3120x1440 exact!
```

Rounding `w = (uint32_t)lroundf(vw * scale_x)` (aligned to 2 pixels) and `h = (uint32_t)lroundf(vh * scale_y)` keeps host pixel aspect ratio strictly `1:1` (square pixels) when `g_target_aspect == (float)w / h`.

> **Important alignment detail**: Recompute `effective_aspect = (float)C1.w / (float)C1.h` after rounding `C1.w, C1.h` and feed *that* exact float to the camera (`*DAT_8168cce8`) so circles are mathematically perfect to sub-pixel precision.

### 3.2 Surface-by-Surface Widening Classification

Coordinating directly with the complete 6-colour + 3-depth surface table in [hires_plan.md](meta/hires_plan.md):

| ID | Surface | Guest `vw × vh` | Format | Widen X? | Scale Policy (`sx, sy`) | Rationale |
|---|---|---|---|---|---|---|
| **C1** | Display framebuffer (×3) | `720×408` | `U8U8U8U8_ABGR` | **Yes** | `(scale_x, scale_y)` | Final ToneMap + HUD target presented by `vk_present` |
| **C2** | Main 3D HDR colour | `720×408` | `F16F16F16F16` | **Yes** | `(scale_x, scale_y)` | Main 3D opaque + alpha + distortion scene |
| **C3** | Half-res HDR / transparent | `360×204` | `F16F16F16F16` | **Yes** | `(scale_x, scale_y)` | Half-res particles/alpha/distortion (`0x81561bc0`, `0x81595e64`) composited 1:1 over `C2` |
| **C4** | 2D capture buffer (`DAT_81683bc4`) | `720×408` | `U8U8U8U8_ABGR` | **Yes** | `(scale_x, scale_y)` | Pause-menu / screen-transition snapshot of `C1` (`FUN_810457b8` / `FUN_8104590a`) |
| **D1** | Main 3D depth + stencil | `720×408` | `D24S8` | **Yes** | `(scale_x, scale_y)` | Paired with `C2` and `C3` |
| **C5** | ComicDemo mask (`DAT_8168830c`) | `960×544` | `U8U8U8U8_ABGR` | **No (16:9)** | `(scale_y, scale_y)` | Hand-authored 16:9 comic panel masks; sampled in centred 16:9 HUD viewport (see §3.4 & §4) |
| **C6** | Bloom / downscale atlas | `768×384` | `F16F16F16F16` | **No (1×)** | `(1.0, 1.0)` | Packed multi-slot mip atlas (`256×128`, `128×64`, `64×32`...) with hard-coded pixel viewports in `FUN_8115c2d4`; bilinear sampling stretches smoothly across full-width `C1` |
| **D2** | Shadow map | `1024×1024` | `D16` | **No (1:1)** | `(shadow_sc, shadow_sc)` | World-space light frustum; unrelated to screen aspect |
| **D3** | Occlusion depth | `256×384` | `D16` | **No (1×)** | `(1.0, 1.0)` | Hard-coded `180×102` tile (`FUN_8100b94c`/`FUN_810186da`) receiving widened `ViewProj` NDC `[-1,1]` |

**Detection rule in `get_rimg()` / `get_dimg()` ([gxm_vk_core.cpp](runtime/gxm/gxm_vk_core.cpp#L418-L465))**:
- **Widen** iff `(vw == 720 && vh == 408)` or `(vw == 360 && vh == 204)` (colour or depth).
- **16:9 HiRes only (no widen)** iff `(vw == 960 && vh == 544)` (`C5`).
- **Fixed 1×** iff `(vw == 768 && vh == 384)` (`C6`) or `(vw == 256 && vh == 384)` (`D3`) or `(vw == 1024 && vh == 1024)` (`D2`, or uniform `shadow_scale`).
- Each `RImg` / `DImg` stores its own `float sx, sy;` alongside `uint32_t vw, vh, w, h;` so every subsequent `begin_scene`, `set_viewport`, `set_scissor`, `get_crop`, and `vk_present` automatically derives exact per-axis factors from the bound target without global ambiguity!

### 3.3 Viewport, Scissor, and Sub-Rect Crop (`gxm_vk_draw.cpp`)

Replace scalar `S.scale` in `SceneState` ([gxm_vk_internal.h](runtime/gxm/gxm_vk_internal.h#L166-L195)) with per-axis `S.sx`, `S.sy` (copied from `col->sx, col->sy`, or `dep->sx, dep->sy` for depth-only scenes):

1. **Full-width 3D / ToneMap / Capture draws** (default for any widened target `C1`, `C2`, `C3`, `C4`, `D1`):
   - **Viewport** ([gxm_vk_draw.cpp](runtime/gxm/gxm_vk_draw.cpp#L351-L361)):
     ```cpp
     float vx = (S.vp_off[0] - S.vp_sc[0]) * S.sx;
     float vw = (2.0f * S.vp_sc[0])        * S.sx;
     float vy = (S.vp_off[1] + S.vp_sc[1]) * S.sy;  // S.vp_sc[1] is negative (Y-down GXM)
     float vh = (-2.0f * S.vp_sc[1])       * S.sy;
     ```
     For full-screen `C1`/`C2` (`vp_off=(360,204)`, `vp_sc=(360,-204)`): `vx = 0`, `vw = 720 * S.sx = col->w`, `vy = 0`, `vh = 408 * S.sy = col->h`.
   - **Region clip / scissor** ([gxm_vk_draw.cpp](runtime/gxm/gxm_vk_draw.cpp#L362-L370)):
     ```cpp
     int32_t x0 = (int32_t)floorf(S.clip_x0 * S.sx);
     int32_t y0 = (int32_t)floorf(S.clip_y0 * S.sy);
     int32_t x1 = (int32_t)ceilf ((S.clip_x1 + 1) * S.sx);
     int32_t y1 = (int32_t)ceilf ((S.clip_y1 + 1) * S.sy);
     ```
   - **Sub-rect crop blit (`get_crop` in [gxm_vk_core.cpp](runtime/gxm/gxm_vk_core.cpp#L540-L570))**:
     Scale `src_x0/x1` by `src->sx` and `src_y0/y1` by `src->sy` instead of uniform `V.scale`, so `C2` (`720×408` cropped out of a `768×416` stride allocation) and `C3` (`360×204`) sample their full widened extents seamlessly!

2. **Centred 16:9 HUD / ComicDemo / Movie draws inside `C1`** (see §4 for exact draw-call classification):
   When a draw on `C1` is classified as **16:9-centred**:
   ```cpp
   float w16 = (float)S.col->vw * S.sy;          // exact 16:9 (30:17) width at current vertical scale
   float ox  = ((float)S.col->w - w16) * 0.5f;   // left pillarbox offset in host pixels
   // Viewport maps guest [0, 720] -> host [ox, ox + w16] with square pixels (sx_eff = sy):
   float vx = ox + (S.vp_off[0] - S.vp_sc[0]) * S.sy;
   float vw = (2.0f * S.vp_sc[0])             * S.sy;
   float vy = (S.vp_off[1] + S.vp_sc[1])      * S.sy;
   float vh = (-2.0f * S.vp_sc[1])            * S.sy;
   // Scissor likewise maps guest [clip_x0, clip_x1+1] -> [ox + clip_x0*sy, ox + (clip_x1+1)*sy]
   ```

### 3.4 Fixing `gl_FragCoord` / `fragpos` for All 14 `fragpos` Shaders (`shadertool/program.py` + `pc.fb`)

Currently [shadertool/program.py](shadertool/program.py#L393) and [line 427](shadertool/program.py#L427) emit:

```glsl
layout(push_constant) uniform GxmPC { uint ub_base[16]; vec4 fb; vec4 zv; } pc;
...
vec4 fragpos = vec4(gl_FragCoord.xy * pc.fb.y, gl_FragCoord.z, gl_FragCoord.w);
```

And `gxm_vk_draw.cpp:415` sets `pc.fb = {sc, 1/sc, col->w, col->h}` — **zero shaders read `pc.fb.x`, `pc.fb.z`, or `pc.fb.w`** (verified across all 619 embedded GXP shaders in `seg1`).

**One-line `shadertool` upgrade** (no push-constant size increase — stays 96 bytes):
- Repurpose `pc.fb` as **`vec4(inv_sx, inv_sy, vp_ox, vp_oy)`**:
  - For **full-width draws** (3D distortion `0x81561998`/`0x81561bc0`/`0x81595c54`/`0x81595e64`, refraction `0x8152b838`):
    `pc.fb = { (float)col->vw / col->w, (float)col->vh / col->h, 0.0f, 0.0f }`
  - For **16:9-centred HUD/ComicDemo draws** (`0x8159811c..0x8159ac50` with `u_v4Mask`/`u_v4Scissor`):
    `pc.fb = { 1.0f / S.sy, 1.0f / S.sy, ox, 0.0f }`
- Change [shadertool/program.py](shadertool/program.py#L427) to:
  ```glsl
  vec4 fragpos = vec4((gl_FragCoord.xy - pc.fb.zw) * pc.fb.xy, gl_FragCoord.z, gl_FragCoord.w);
  ```

**Verify what this single formula achieves across all 14 `fragpos` shaders**:
1. **Full-width 3D background-sampling shaders** (`0x8152b838`, `0x81561998`, `0x81561bc0`, `0x81595c54`, `0x81595e64`): `gl_FragCoord.x ∈ [0, col->w]` maps to `fragpos.x ∈ [0, 720]` (or `[0, 360]` on `C3`), which the shader multiplies by `1/720` (or `1/360`) → exact normalized UV `[0, 1]` across the entire widened framebuffer!
2. **Centred 16:9 ComicDemo mask & UI scissor shaders** (`0x8159811c..0x8159ac50`): `gl_FragCoord.x ∈ [ox, ox + w16]` subtracts `ox` and divides by `S.sy` → `fragpos.x ∈ [0, 720]`, matching both `u_v4Scissor` (`FUN_813d97c8`, `0.75 * 960 = 720`) AND the 16:9 `C5` mask texture (`fragpos.xy * (1/720, 1/408) ∈ [0, 1]`) with **zero misalignment**!

### 3.5 Fixing `vk_present` Blit Aspect ([gxm_vk_core.cpp](runtime/gxm/gxm_vk_core.cpp#L613-L617))

Currently `vk_present` computes letterbox/pillarbox bounds from guest dimensions `src->vw : src->vh`:
```cpp
// CURRENT (forces 720:408 pillarbox even if src->w is widened!):
uint32_t sw = V.ext.width, sh = V.ext.height, dw = sw, dh = sh;
if ((uint64_t)sw * src->vh > (uint64_t)sh * src->vw) dw = (uint32_t)((uint64_t)sh * src->vw / src->vh);
else dh = (uint32_t)((uint64_t)sw * src->vh / src->vw);
```
**Fix**: Compute aspect from the **actual host image dimensions `src->w : src->h`** (which equal `30:17` when widescreen is off, and match `V.ext.width : V.ext.height` when widescreen is on):
```cpp
uint32_t sw = V.ext.width, sh = V.ext.height, dw = sw, dh = sh;
if ((uint64_t)sw * src->h > (uint64_t)sh * src->w) dw = (uint32_t)((uint64_t)sh * src->w / src->h);
else dh = (uint32_t)((uint64_t)sw * src->h / src->w);
```
Result: On S25+ (`3120×1440`), `dw = 3120, dh = 1440, dx = 0, dy = 0` — **true edge-to-edge full screen** with zero black bars! On a mismatched aspect ratio (e.g. if a fixed `20:9` patch runs on a `21:9` display), it still cleanly letterboxes/pillarboxes without stretching.

---

## 4. Part (c): HUD, UI, Touch Input & Cutscene Handling

### 4.1 Strategy Comparison

| Strategy | Pros | Cons | Verdict |
|---|---|---|---|
| **Option A: 16:9-Centred HUD over Full-Width 3D** *(Recommended Phase 1)* | Zero stretched text/icons/gauges; ComicDemo & MP4 cutscenes stay cleanly pillarboxed; HUD naturally avoids phone punch-hole / rounded corners on S25+; trivial to implement in `gxm_vk_draw.cpp` via VS hash | World-to-screen HUD markers (`FUN_8118d702`: lock-on reticles, waypoints, damage numbers) shift inward by `A_16_9 / A_target` unless patched (see §4.3); pause/title menus show side wings or pillarbox | **Recommended Default (Phase 1)** |
| **Option B: Stretch 2D UI to Full Width** | Zero per-draw viewport switching; world-to-screen markers align 1:1 automatically | Horizontally stretches fonts, circular health/gravity gauges, map icons, ComicDemo panels, and MP4 videos by ~1.23–1.26×; clips into camera notch | **Not recommended** (debug toggle only) |
| **Option C: 16:9-Centred HUD + Corrected World-to-Screen Markers + Optional Edge-Anchored Gauges** *(Phase 2 Polish)* | Crisp unstretched HUD, pixel-accurate 3D waypoints/reticles across the full widened screen, ComicDemo/movies pillarboxed, optional wide margins for corner widgets | Requires 1 small runtime/code fix to `FUN_8118d702` (world-to-screen) and optional per-widget anchor offsets for gauges | **Recommended Target (Phase 2)** |

### 4.2 Exact Draw-Call Classification Inside the `C1` Scene (`gxm_vk_draw.cpp`)

Because `ToneMap` and `FUN_810460a4` (2D UI) share the same `C1` render pass, `gxm_vk_draw.cpp` selects full-width vs. 16:9-centred viewport **per draw call** using the bound vertex shader's SHA-256 hash (`g->vs->hash`) and texture binding — zero guest code hooks required:

| Bound VS (`sha256[:16]`) | Condition | Viewport Mode on `C1` | Why |
|---|---|---|---|
| `0x8158f9cc` (`af1c5abe5e6638c5`) | `ToneMap_VS` | **Full-width** (`ox=0`, `sx, sy`) | Composites widened 3D HDR `C2` + bloom `C6` onto full-width `C1` |
| `0x815975a4` (`36725cd43c720772`) | Solid-color 2D quad | **Full-width** if full-screen fade quad (or always full-width for untextured fades); check NDC extents `≈ [-1,1]` | Ensures black/white screen fades & transitions cover the side wings instead of leaving bright bars! |
| `0x815970e4` (`9bf6fe700d2e8a8f`) | Bound `tex0` is `C4` (`720×408` widened capture surface) | **Full-width** (`ox=0`, `sx, sy`) | Pause-menu background snapshot (`FUN_8104590a`) fills the full screen without pillarbox jump |
| `0x815970e4` (`9bf6fe700d2e8a8f`) | Any other `tex0` (HUD sprites, fonts, MP4 video frames) | **16:9-Centred** (`ox=(w-w16)/2`, `sy, sy`) | Keeps HUD quads, menus, and pre-rendered movies unstretched |
| `0x81597824` (`f713500b26112033`) | Textured 2D UI / ComicDemo mesh | **16:9-Centred** (`ox=(w-w16)/2`, `sy, sy`) | Keeps UI widgets, map, and ComicDemo panels crisp and 16:9 |
| `0x81597a54` (`7d26b8c8e0830f45`) | Skinned 2D UI / ComicDemo mesh | **16:9-Centred** (`ox=(w-w16)/2`, `sy, sy`) | Keeps animated UI & ComicDemo elements crisp and 16:9 |
| `0x815976cc` (`faff92cca897344f`) | ComicDemo mask (targets `C5` `960×544`) | `C5` itself is 16:9 (`sy, sy`) | Matches 16:9-centred `fragpos` sampling in `0x8159811c..0x8159a800` |

> **Edge case — ComicDemo / Menu background bars**: During ComicDemo or 2D-only menus (when `(param_1 & 2) == 0`, i.e., `ToneMap` did not draw 3D into `C1`), ensure `C1`'s load op clears the full widened image to opaque black `(0, 0, 0, 1)` so the left/right sidebars outside `[ox, ox + w16]` stay clean black instead of retaining stale gameplay frames.

### 4.3 Fixing World-to-Screen HUD Markers (`FUN_8118d702`) Under 16:9-Centred HUD

This is the single most important interaction between widened 3D and 16:9-centred 2D:
- `FUN_8118d702` (`decomp_006.c:25149`) projects a 3D world point through the widened `ViewProj` (`aspect = A_target`) to `ndc_x ∈ [-1, +1]`, and converts it to logical `960`-wide UI space:
  ```c
  screen_x = (ndc_x * 0.5f + 0.5f) * 960.0f;  // maps [-1, +1] -> [0, 960]
  ```
- When the 2D HUD is rendered in a **16:9-centred viewport**, logical `x ∈ [0, 960]` only spans the center `A_16_9 / A_target` fraction (`≈ 81.4%` on S25+) of the screen!
- Therefore, without correction, a 3D enemy at the right edge of the widened screen (`ndc_x = +1.0`) would have its lock-on reticle / waypoint drawn at `x = 960` — i.e., at the right edge of the inner 16:9 box (`~9%` inward from the enemy!).
- **Exact mathematical fix** (Phase 2):
  1. Widen `FUN_8118d702`'s X projection scale by `wide_ratio = A_target / A_16_9` around the screen center `480.0`:
     ```c
     screen_x = (ndc_x * 0.5f * wide_ratio + 0.5f) * 960.0f;
     ```
     (which maps 3D NDC `x = ±1.0` to logical UI `x = 480 ± 480 * wide_ratio`, e.g. `[-109, +1069]` on S25+!).
  2. In `gxm_vk_draw.cpp`, for 2D UI draws in 16:9-centred mode, **do not clamp the Vulkan scissor to `[ox, ox + w16]`** when the guest scissor is the default full-screen `(0, 0, 719, 407)` — let the Vulkan scissor cover the full widened `[0, col->w]` (only clamp when the guest sets a *sub-rect* scissor like a scrollable list box or ComicDemo panel!). Because Vulkan clips vertices against the viewport's clip volume `[-w, +w]` (`gl_Position.x ∈ [-1, +1]`), to allow markers outside `[0, 960]` to render in the side wings, apply the 16:9 X-shrink inside the **2D vertex shader** (`gl_Position.x /= wide_ratio`) with a **full-width viewport** instead of narrowing the Vulkan viewport!
     - Wait — look how clean that alternative formulation is:
       - Keep Vulkan viewport **full-width** (`0..col->w`) for ALL draws on `C1`.
       - For 16:9-centred 2D vertex shaders (`0x815970e4`, `0x81597824`, `0x81597a54`), scale `gl_Position.x *= (1.0 / wide_ratio)` via a push-constant field (e.g., `pc.zv.z`, which is currently unused — `shadertool/program.py:366` only reads `pc.zv.xy`!).
       - Then vertices with logical `x ∈ [0, 960]` (`ndc_x ∈ [-1, +1]`) automatically land cleanly inside the centred 16:9 box `[-1/wide_ratio, +1/wide_ratio]`, **AND** world-to-screen markers with `ndc_x ∈ [-wide_ratio, +wide_ratio]` pass straight through clip space without clipping at the 16:9 border and land pixel-exact on top of 3D enemies all the way to the phone's physical left/right bezels!
       - Meanwhile, ComicDemo / sub-rect UI scissor (`u_v4Scissor` / `C5` mask) still clips cleanly to `[0, 720]` via `pc.fb`!
     - **This `pc.zv.z` vertex-shader X-scale trick is strictly superior to narrowing `VkViewport`**: it requires zero `vkCmdSetViewport` churn inside the `C1` pass, prevents clip-plane clipping of markers in the side wings, and still keeps every normal 2D UI widget, ComicDemo panel, and movie strictly 16:9 centred!

### 4.4 Touch Input Coordinate Mapping (`runtime/input/input.c`)

In [runtime/input/input.c](runtime/input/input.c#L267-L270), front touch converts normalized screen `[0, 1]` directly to Vita `1920×1088` panel coordinates (`xs = fx * 1919`).
- When the 2D HUD / menus / ComicDemo are **16:9-centred** (`ox = (sw - w16) / 2`), a touch on the phone screen at normalized `fx ∈ [0, 1]` corresponds to logical 16:9 UI coordinate:
  ```c
  float u0 = (1.0f - 1.0f / wide_ratio) * 0.5f;   // e.g. 0.093 on S25+
  float fx_ui = (fx - u0) * wide_ratio;            // maps [u0, 1-u0] -> [0, 1]
  ```
- Mapping `fx → clamp(fx_ui, 0, 1)` in `build_touches()` (for `port == 0` front touch, leaving `GR_REAR_REGIONS` in physical screen space!) ensures taps on menu buttons, map pins, ComicDemo page turns, and touch gestures match the centred 16:9 UI pixel-for-pixel! (Touches in the side wings outside `[u0, 1-u0]` still trigger swipe/dodge gestures or virtual on-screen controls cleanly.)

### 4.5 Safe Area / Cutouts on Android (S25+)

On Samsung Galaxy S25+ (`3120×1440`), the front camera punch-hole sits ~80–120px from one horizontal bezel in landscape. With 16:9-centred HUD, the left and right wings are each `(3120 - 2541) / 2 = 289.5px` wide — **every HUD element automatically sits well inside the safe area**, completely clear of the camera punch-hole and rounded corners, with zero Android `DisplayCutout` plumbing needed for Phase 1! (If Phase 2 ever pushes corner gauges outward, cap outward shift to `min(wing_px, wing_px - cutout_inset)`.)

---

## 5. Part (d): Risk Register & Mitigations

| # | Risk Area | Severity | Investigation Result & Root Cause | Mitigation |
|---|---|---|---|---|
| 1 | **CPU Frustum Culling Pop-In** | **Low (Verified Safe)** | Audited `FUN_8115b808` → `FUN_811efb48` (`decomp_008.c:6218-6868`): the 6 world-space frustum planes (`render_ctx+0x888`) are extracted by inverting `ViewProj` and unprojecting NDC `(±1, ±1, ±1, 1)`. They widen automatically with `*DAT_8168cce8`. | No patch needed. Smoke-test panning across Hekseville rooftops to confirm no per-entity custom angular culling exists in Lua/scripted objects. |
| 2 | **GPU Occlusion Culling (`D3` `180×102`)** | **Low (Verified Safe)** | Audited `FUN_8100b94c` & `FUN_810186da` (`decomp_000.c:24983-25168`): `D3` projects both occluders and test AABBs through `ViewProj` into NDC `[-1, 1]` mapped onto the `180×102` tile. Full widened frustum is covered; horizontal texel grid is ~23% coarser (conservative for AABBs). | Keep `D3` at `256×384` (1×). Only widen `D3` if testing ever shows thin-pillar false occlusion at screen edges. |
| 3 | **World-to-Screen HUD Markers & Lock-On Drift** | **High** | `FUN_8118d702` maps widened 3D NDC `[-1,1]` into `[0, 960]`. Under 16:9-centred HUD, markers/waypoints/reticles shift inward by `A_16_9 / A_target` (`0.814×` on S25+). Gravity-kick lock-on (`FUN_8105637c`) tests distance in `960×544` normalized space using `544/960` aspect ratio, making the lock-on cone slightly oval (~23% wider horizontally). | **Phase 1**: Acceptable for initial visual verification (reticle near center is exact; drift grows toward edges). **Phase 2**: Use the `pc.zv.z` VS X-scale approach (§4.3) + patch/hook `FUN_8118d702` X scale by `wide_ratio` so markers pin 1:1 to 3D targets edge-to-edge. |
| 4 | **ComicDemo Mask / Scissor Breakage** | **High** | ComicDemo renders 16:9 panel masks to `C5` (`960×544`) and samples them via `fragpos.xy * (1/720, 1/408)` in `0x8159811c..0x8159a800`; `FUN_813d97c8` scales `u_v4Scissor` by `0.75`. Widening ComicDemo exposes unfinished art outside 16:9 panels and misaligns masks. | Keep `C5` at 16:9 `(sy, sy)`, render ComicDemo VS (`0x81597824`/`0x81597a54`) in 16:9-centred mode, and compute `fragpos = (gl_FragCoord.xy - pc.fb.zw) * pc.fb.xy` (§3.4). Clear `C1` to black when 3D is inactive. |
| 5 | **Screen Fades Leaving Bright Sidebars** | **Medium** | Full-screen black/white fade quads drawn via `0x815975a4` (`36725cd43c720772`) during loading/transitions would only fade the center 16:9 strip if treated like HUD. | Keep `0x815975a4` full-width (`pc.zv.z = 1.0`) when quad covers `[-1, 1]`, and keep `C4`-textured `0x815970e4` pause-capture blits full-width (§4.2). |
| 6 | **Post-Process Shaders with Hardcoded Sizes** | **Low–Medium** | Complete scan of all 619 GXP shaders in `seg1`:<br>• **`ToneMap_VS` (`0x8158f9cc`)**: samples 4 neighbors with hardcoded `(+1/720, +1/408)` (`0x3ab60b61`, `0x3b20d20d`) for edge/contour detection — horizontal step becomes ~23% wider on 20:9.<br>• **Bloom (`C6` `768×384`)**: `256×128` downscale slot stays 16:9, causing bloom halos to be ~23% wider horizontally.<br>• **Refraction (`0x8152b838` + `FUN_8101a2c8`)**: uses `-1.7647` to aspect-correct Y refraction offset.<br>• **Distortion (`0x81561998`/`0x81561bc0`, `0x81595c54`/`0x81595e64`)**: base UV uses `fragpos.xy * (1/720, 1/408)` (exact via `pc.fb`); ripple magnitude has `1.7647` literal. | • `0x8152b838`: fixed by Stage-2 patch (`0x8101a326`/`0x8101a332`).<br>• All 14 `fragpos` shaders: fixed by 1-line `shadertool/program.py:427` update.<br>• `ToneMap_VS` & Bloom: visually subtle; optionally scale `ToneMap_VS` `S2` (`1/720`) by `1/wide_ratio` in `shadertool` if horizontal outlines look noticeably thicker than vertical ones. |
| 7 | **In-Engine 3D Cutscene Edge Staging** | **Low–Medium** | Real-time cutscenes (`FixedCamera`/`FocusCamera`) share `*DAT_8168cce8`. Characters waiting to walk on-screen or popping out right outside the original 16:9 edge may become visible in the side wings. | Acceptable in most scenes (standard Hor+ trade-off). If distracting in specific chapters, expose a toggle (`GR_WIDESCREEN_CUTSCENES=0/1`) or detect active `FixedCamera` / cutscene state to temporarily revert `*DAT_8168cce8` to `16/9` and pillarbox `C1`. |
| 8 | **GPU Memory & Fillrate Budget on Android** | **Low–Medium** | Widening `C1` (×3), `C2`, `C3`, `C4`, `D1` adds `~23%` more pixels on S25+ (`2.167 / 1.765`) on top of `hires_plan.md` scaling. At `2×` HiRes (`1768×816`): total widened render-target VRAM increases by only ~`12 MB`; at `3×` (`2652×1224`): ~`27 MB`. | Completely within S25+ Adreno 830 / 12 GB RAM budget (see [hires_plan.md](meta/hires_plan.md) §Memory). Ensure `gxm_vk_core.cpp` respects `GR_RES_SCALE` and `GR_WIDESCREEN` independently. |
| 9 | **Touch Hitboxes Misaligned with 16:9 UI** | **Medium** | `runtime/input/input.c:268` maps raw `[0,1]` touch X to `[0, 1919]`, which would offset taps horizontally by up to ~10% of screen width on 16:9-centred menus/ComicDemo. | Remap front touch X through `(fx - u0) * wide_ratio` in `input.c` when 16:9-centred HUD is active (§4.4), keeping `GR_REAR_REGIONS` in physical screen coordinates. |

---

## 6. Recommended Phased Implementation Plan

### Phase 1 — Minimal Viable Widescreen (Gameplay + Real-Time Cutscenes, 16:9-Centred HUD)
1. **Shadertool (1 line + re-bake)**: Update [shadertool/program.py](shadertool/program.py#L427) to:
   - Fragment `fragpos`: `vec4 fragpos = vec4((gl_FragCoord.xy - pc.fb.zw) * pc.fb.xy, gl_FragCoord.z, gl_FragCoord.w);`
   - Vertex `gl_Position` (line 366): `gl_Position = vec4(pos.x * pc.zv.z, pos.y, (pc.zv.x + pc.zv.y * (pos.z / pos.w)) * pos.w, pos.w);` (default `pc.zv.z = 1.0f`; `1.0f / wide_ratio` for 16:9-centred 2D VS!).
2. **`runtime/gxm` (`gxm_vk_internal.h`, `gxm_vk_core.cpp`, `gxm_vk_draw.cpp`)**:
   - Add `GR_WIDESCREEN` (env/config, default `1` when swapchain aspect > `1.85`) and compute `wide_ratio = clamp(swap_ar, 720/408, 2.4) / (720/408)`.
   - Store per-surface `float sx, sy` on `RImg` and `DImg`; widen `720×408` and `360×204` targets (`C1, C2, C3, C4, D1`), keep `960×544` (`C5`) at `(sy, sy)` and `768×384` / `1024×1024` / `256×384` (`C6, D2, D3`) un-widened.
   - Use `S.sx, S.sy` in viewport, scissor, and `get_crop()`.
   - Populate `pc.fb` and `pc.zv.z` per draw using the VS hash table in §4.2 (16:9-centred for `0x815970e4` non-`C4`, `0x81597824`, `0x81597a54`; full-width for `0x8158f9cc`, `0x815975a4`, `C4`-textured `0x815970e4`).
   - Fix `vk_present` (`gxm_vk_core.cpp:613-616`) to use `src->w : src->h` instead of `src->vw : src->vh`.
3. **Aspect ratio injection**:
   - Either apply the verified Stage 1+2 JSON patch (§2.2) via `recomp/main.py --patches` **or** enable dynamic `*DAT_8168cce8` write in `runtime/gxm` (§2.4) (combining Stage-2 `0x8101a326`/`0x8101a332` or dynamic sync gives best multi-device support).
4. **Touch input (`runtime/input/input.c`)**:
   - Remap front touch X to the centred 16:9 rectangle (§4.4).

### Phase 2 — Polish (World-to-Screen Alignment & Optional Edge-Anchored HUD)
1. **Pin 3D HUD markers (`FUN_8118d702`)**: Scale `FUN_8118d702`'s NDC X by `wide_ratio` around `480.0` (either via a tiny runtime hook on `FUN_8118d702` or static patch) so waypoints, lock-on reticles, and damage numbers track 3D objects across the entire widened screen with zero inward drift (already unclipped thanks to Phase 1's `pc.zv.z` approach!).
2. **Optional `ToneMap_VS` contour width compensation**: Scale `S2` (`1/720`) in `0x8158f9cc` by `1/wide_ratio` if horizontal cel-outlines appear slightly thicker than vertical ones.
3. **Validation checklist (S25+ `3120×1440` + Windows `2560×1080`)**:
   - Gameplay in Hekseville (free-roam, gravity shift, gravity kick lock-on, fast camera pan): verify square circles, zero edge pop-in, full-width rendering, no pillarbox.
   - Distortion/refraction zones (gravity field, water/glass, Nevi attacks): verify `u_bgTex`/`u_texBG` align cleanly with zero offset seam.
   - Pause menu (`C4` capture) & loading fades (`0x815975a4`): verify full-width background & fades without bright sidebars.
   - ComicDemo episode intro & pre-rendered MP4 video: verify crisp 16:9 pillarboxing, intact panel masks/scissors, and accurate touch taps.
