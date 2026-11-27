# 60 fps variant - status (2026-11-27)

## Result
`gen60s2` (stage 1+2) boots and runs at **59-60 fps steady** on the desktop build (display `frames:` counter, 1 s buckets, 100 s run,
GR_AUTOTOUCH script). Game speed is normal (not 2x): the health warning lasts ~6.5 s wall time (mean-brightness plateau t=4..10.5 s after boot).
The same eboot at 30 fps (gen/) runs at only 20 fps on the current runtime (see Issues), where the warning lasts ~9.5 s = 6.3 s x (30/20),
i.e. the 60 build matches the "ideal 30 fps" game-time. No subtitle/animation was seen running fast; "Tap the Apple" prompt reached at ~20 s and
stays until the scripted touch (70 s) as before. Movie (~85 s+, black frame with spinner) is the known media blocker, unrelated.
Frames: `build60/shots_60/frame_t030|060|090.0s.png`. Nothing needed hand-editing in gen*/.

## What changed (runtime/core + CMake only)
- `runtime/core/boot.c`: after `loader_load_eboot()` and before any guest code, every `g_data_patches[]` entry `{addr,value}` is written to guest memory
  (logged as `data patch 81528280: 3d088889 -> 3c888889`; 5 patches for gen60s2/gen60: dt 1/60, 60.0 Hz, 1250 ticks, Lua wait const 0.5, challenge-timer div 60 [s2 only 5th]).
  gen/'s empty `{0,0}` entry is skipped.
- `CMakeLists.txt`: cache option `GR_GEN_DIR` (`gen` default | `gen60` | `gen60s2`) selects the generated dir (glob + optional CMakeLists).
- Display cap: stage 1 patches the Thumb insn at 0x81006992 (cap flag -> 1), so the game calls `sceDisplayWaitSetFrameBufMulti(1)`; runtime/gxm
  `display_wait_vblank(n)` honours n on a 60 Hz virtual vblank, and Vulkan present is FIFO (vsync, follows monitor refresh). No runtime change was needed
  there (gxm not touched). On a 60 Hz monitor FIFO caps at 60; on a 120 Hz monitor the virtual vblank still paces at 60.

## How to build each variant
Env: add WinLibs mingw64/bin to PATH. Use own build dir per variant.
```
cmake -S  -B build60 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ -DGR_GEN_DIR=gen60s2 "-DGR_GEN_OPT=-O1;-g0"
cmake --build build60 -j3
```
- 30 fps: `-DGR_GEN_DIR=gen` (done in `build60_30/`), stage 1 only: `-DGR_GEN_DIR=gen60`, full: `gen60s2`.
- Build tip: RelWithDebInfo adds -g to the gen TUs (11 x ~10 MB) and gcc hits "variable tracking size limit exceeded, retrying" which is extremely slow.
  Passing `"-DGR_GEN_OPT=-O1;-g0"` (note: a list, not a space) cuts a gen build to ~35 min at -j3 on a loaded machine.
- Run: `VK_LOADER_LAYERS_DISABLE='~implicit~' GR_FRAME_STATS=1 GR_AUTOTOUCH="70-165/1.5:0.5,0.5;0.5,0.35;0.5,0.65" GR_DUMP_FRAMES=30,60,90 build60/grport.exe --data <dir>`.

## Issues found
1. **30 fps (gen/) pacing problem in runtime/gxm, not caused by this work**: with the current runtime the unpatched game renders at 20 fps and from the opening 3D
   scene (~t=26 s) the display queue stalls (`GXM: sync object wait timed out (display queue stalled?)`, frame rate collapses to ~1 fps, reproducible 2/2 runs).
   Cause is likely that the game's display-queue callback calls `sceDisplayWaitSetFrameBufMulti(2)` and `display_wait_vblank(2)` (virtual 60 Hz clock, waits
   after the present's own vsync) costs ~3 vblanks/frame, and the queue then falls behind. The 60 build (n=1) never stalled. For the GXM agent: pace the callback
   against the actual present rather than adding the wait on top; this also matters if 30 fps is kept as an option.
2. No missed fixed-step site was observed up to the movie (health warning, opening scene, Tap-the-Apple, loading). Gameplay/story (subtitles, Lua timers,
   combat) is not reachable yet because of the movie blocker, so stage-2 inlined sites (QTE, fades, timers, the 6 rejected patches) are untested in game.
   Re-verify once past the intro: subtitle duration, screen fades (s2_screenfade_*, currently rejected = not applied, fades will run 2x fast in gen60s2),
   QTE/HUD scale and `SetMin/SetMax` timers (rejected `s2_timer_*` = 2x-wrong), challenge timer.
3. The 6 rejected stage-2 patches (see patches_60fps.md) are NOT applied in gen60s2: screen fade rgba/alpha scale, 2 HUD QTE scales, 2 timer mul-by-60 sites.
   Expect fades and those timers to be wrong at 60 until `recomp` gets an opt-in to apply them (valid encodings, documented there).
4. Frame dumps run via `GR_DUMP_FRAMES` use wall seconds since boot (log clock starts at 10.0 s).

## 120 fps variant (not built)
Same mechanism, scaled further. In `tools/patches60.py` (generates meta/patches_60fps.json) add a `--fps 120` target and recompile with `recomp --patches ... --stage 2`:
- `DAT_81528280` (master dt): 1/120 = `0x3c088889`; `DAT_81528284` (fps Hz): `120.0f = 0x42f00000`; `DAT_81528288` (75 kHz ticks per frame): 625 = `0x00000271`.
- Lua `wait` const at 0x815a41ee: 0.25 (`0x3e800000`) (original 1.0 at 30, 0.5 at 60). Challenge timer divisor 0x81527d90: 120.
- Stage 2: every `movt #0x3d08` (1/30 hi half) becomes 1/120 (`#0x3c08`), the ~24 core sites and `vcvt`/mul-by-60 rewrites scale x4 instead of x2
  (60.0f does not fit a vmov imm8 so these go through literal/`vcvt ..., #n` forms; mul-by-60 -> mul-by-240).
- Display: the virtual vblank must become 120 Hz (`display_vcount`, `display_wait_vblank` in runtime/gxm) and the cap flag stays 1 (one vblank per frame at 120 Hz);
  present mode must be MAILBOX/IMMEDIATE or a 120 Hz display. Physics (Havok step) and animation are driven by dt so should follow; CPU cost per frame must stay < 8.3 ms.
