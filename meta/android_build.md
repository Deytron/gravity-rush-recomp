# Gravity Rush native port — Android build, test and tester guide

Status (2026-11-27): the real runtime + generated code (`gen/`) run on Android. Verified on the x86_64 emulator `grport`
(API 35, Vulkan via host GPU): health warning -> opening 3D scene (floating island, apple tree) -> "Tap the Apple"
(real touch input works) -> apple falls -> black frame (= the known avPlayer/movie stall, same as desktop).
Screenshots: `port/meta/shots/android_*.png`. The arm64 build also boots on the same emulator through its ARM translation
layer (reaches the JAPAN Studio logo and the opening; `android_arm64_translated.png`), which exercises the arm64 code paths (setjmp,
fibers asm, mmap reservation) but is no substitute for real hardware: the first run on the S25+ is the real test.
A forced SIGSEGV writes the runtime crash dump (guest registers, last 256 imports) into `gravityport.log`; the previous run's log
is kept as `gravityport.prev.log`. Share Log (FileProvider + ACTION_SEND), pause/resume (HOME + relaunch) work.

- Package `com.gravityport.app`, `NativeActivity` subclass `MainActivity` (landscape, immersive, "Share Log" button).
- ABIs `arm64-v8a` (device) and `x86_64` (emulator). minSdk 29, target/compile 35, NDK 27.0.12077973, CMake 3.31.6, JDK 21.

## 1. Tester guide (the friend with the Samsung S25+)

You need: the APK, the "support files" (decrypted eboot ELF, shaders, symbols), and the game's own data
(`PCSA00011` folder = Vita `ux0:app/PCSA00011`, ~1.5 GB, contains `Gravite.psarc`). A PC with `adb` (platform-tools,
USB debugging enabled on the phone) is by far the easiest way, because Android 13+ blocks file managers from
`Android/data`.

### 1.1 Files and where they go
Everything lives in the app's external files dir (created when the app is installed):
`/sdcard/Android/data/com.gravityport.app/files/` (call it `FILES`):

| What | Where on the phone |
|---|---|
| game data folder `PCSA00011` (with `Gravite.psarc`, `sce_sys`, ...) | `FILES/ux0/app/PCSA00011/` |
| decrypted eboot ELF `eboot.bin.elf` | `FILES/eboot.bin.elf` |
| translated shaders (folder with ~1850 `*.spv`/`*.json`) | `FILES/shaders/` |
| symbol names for crash reports (optional) `functions.json` | `FILES/meta/functions.json` |
| optional knobs file (see 1.4) | `FILES/gr_env.txt` |

The app creates and uses: `FILES/save/` (savedata), `FILES/ux0/...` (other ux0 content), `FILES/pipeline_cache.bin`,
and the logs (1.3). Layout is identical to what the desktop build uses (`ux0/app/PCSA00011`).

### 1.2 Install + copy + launch (PC with adb)
Ready-made: `port/android/friend_package/` (git-ignored, ~150 MB, built by `gradlew assembleDebug -Pabis=arm64-v8a`) contains `app-debug-arm64.apk` (124 MB debug build, unstripped), `support/` (eboot, shaders, functions.json) and
`install_and_push.bat` (usage: put the `PCSA00011` folder next to the .bat, double-click). Manually:
```
adb install -r app-debug-arm64.apk
adb shell mkdir -p /sdcard/Android/data/com.gravityport.app/files/ux0/app
adb push PCSA00011 /sdcard/Android/data/com.gravityport.app/files/ux0/app/
adb push support/eboot.bin.elf /sdcard/Android/data/com.gravityport.app/files/eboot.bin.elf
adb shell mkdir -p /sdcard/Android/data/com.gravityport.app/files/shaders /sdcard/Android/data/com.gravityport.app/files/meta
adb push support/shaders/. /sdcard/Android/data/com.gravityport.app/files/shaders/
adb push support/functions.json /sdcard/Android/data/com.gravityport.app/files/meta/functions.json
adb shell am start -n com.gravityport.app/.MainActivity
```
(If `adb shell mkdir` is refused on your phone: install, open the app once so Android creates the folder, force-stop, retry.)
Launch the app "Gravity Rush Port". If the data is missing it shows a message ("game data missing") and logs which file
it expected; copy the files and relaunch. First start takes ~10 s to initialise, the health warning appears after
~20 s, the opening 3D scene at ~30-40 s. The game is landscape and letterboxes the 16:9 picture.

Controls: touch screen = Vita front touch (swipes, "Tap the Apple" etc. — in the "Tap the Apple" scene tap the apple),
a Bluetooth/USB gamepad = Vita buttons (A=cross, B=circle, X=square, Y=triangle, shoulders/triggers, sticks, d-pad,
Start/Select), gyro/accelerometer = Vita motion sensors (rotation handled).

### 1.3 Sending logs back
- In the app: tap **Share Log** (top right) -> pick Messenger/Drive/e-mail. It sends `gravityport.log` (everything the
  runtime prints, plus the crash dump with guest function name/registers when it crashes).
- After a crash the same button still works after relaunch, but the relaunch overwrites `gravityport.log`; the previous run
  is kept as `FILES/gravityport.prev.log` (send that one: `adb pull
  /sdcard/Android/data/com.gravityport.app/files/gravityport.prev.log`).
- With a cable: `adb pull /sdcard/Android/data/com.gravityport.app/files/gravityport.log` (+ `gravityport.prev.log`,
  `runtime.log`), and `adb logcat -d -s GravityPort > logcat.txt`; `adb logcat -d | findstr /i "gravityport tombstone DEBUG"`
  also catches native crashes (signal 11 with a tombstone) that never reached our handler.
- Please also tell us: phone/Android version, whether the picture/sound is right, and the lines
  `GXM: GPU ...`, `framebuffer fetch path: A|B`, `AAudio stream: ...`, `surface caps: ...` from the log.

### 1.4 Optional knobs: `FILES/gr_env.txt`
One `KEY=VALUE` per line (`#` comments), applied as environment variables before boot. Useful ones:
`GR_SCALE=2` render scale (0.5..4, gxm default 2.0 = 1920x1088), `GXM_FBFETCH=A|B` force the framebuffer-fetch path,
`GR_TRACE_IMPORTS=1` (very verbose), `GXM_TRACE=1` (per draw), `GR_LOG_LEVEL=0` (debug), `GR_GYRO_SENS=1.0`,
`GR_GYRO_INVERT=<mask>`, `GR_ACCEL_SIGN=-1`, `GR_REAR_REGIONS=x0,y0,x1,y1` (screen region acting as the rear touch pad),
`GR_AUTOTOUCH` / `GR_AUTOPRESS` are desktop-only. Delete the file to go back to defaults.

## 2. Building

### 2.1 One command (both ABIs, Gradle runs CMake)
From ``: `.\build_android.ps1` (debug) / `-Configuration Release`; APK:
`port/android/app/build/outputs/apk/debug/app-debug.apk`. Single ABI: `cd android; .\gradlew.bat assembleDebug -Pabis=arm64-v8a`
(or `x86_64`). A full native build compiles the 113 MB of generated C: **~12 min per ABI on this PC** (full arm64 Gradle build measured: 11m43s), up to ~3 GB RAM per gen TU;
gen compiles are capped to 3 parallel jobs by `GR_MAX_GEN_JOBS` (set in `app/src/main/cpp/CMakeLists.txt`, override with
`-DGR_MAX_GEN_JOBS=N`); the generated code is built `-O1 -g0` (`GR_GEN_OPT`). Incremental rebuilds only recompile what changed
(except changes to `runtime/guest.h`, which every gen TU includes).

### 2.2 Structure
`app/src/main/cpp/CMakeLists.txt` does `add_subdirectory(<port>)` of the top-level `port/CMakeLists.txt` with
`GR_BUILD_DESKTOP=OFF` (no top-level edits), which provides `rt_core rt_gxm rt_media rt_input grgen`, and links them
whole-archive into `libgravityport.so` together with the Android shell:
- `main.cpp` — `android_main`: init, wait for the ANativeWindow, `rt_boot()`; the glue thread is the runtime's host main thread
  (it pumps `plat_pump_events()` every 4 ms: lifecycle, input, sensors).
- `platform_android.cpp` — `runtime/platform.h` for Android: paths, logging, `ANativeWindow` -> `VkSurfaceKHR`
  (`VK_KHR_android_surface`, created lazily; blocks until a window exists; TERM_WINDOW bumps `plat_surface_generation()` so the
  renderer rebuilds surface+swapchain), touch (letterbox-corrected, short taps held 120 ms so a game frame sees them), gamepad,
  gyro/accel (200 Hz `ASensorEventQueue`, converted with `inp_android_to_screen()` using the live display rotation),
  AAudio output (48 kHz s16 stereo, low latency, restarts on disconnect), JNI (display rotation, toast, log path).
- `gr_log.c` — logcat tag `GravityPort` + `FILES/gravityport.log` (every `rt_log` line goes here via `plat_log`; stderr is
  dup'ed into the same file so crash dumps are included); previous log rotated to `gravityport.prev.log`.
- `gr_crash.c` — early crash handler (before `rt_boot`); the runtime then installs its own guest-aware one.
- `MainActivity.java` — NativeActivity + Share Log overlay (FileProvider + ACTION_SEND), `showToast()` for the shell.
- `gr_vulkan.cpp`, `triangle_spv.h`, `shaders/` — the old shell-only triangle renderer; no longer built (kept for reference).

### 2.3 Fast dev loop (no Gradle-CMake)
`port/android/nativebuild/<abi>` holds my own CMake/Ninja build dirs; `port/android/dev_install.sh [abi]` runs ninja there, copies the
`.so` into `jnilibs-dev/`, builds the APK with `-Pprebuilt=<dir>` (skips CMake inside Gradle), installs on the connected
device/emulator and starts it. Data push for an emulator/phone with adb: `port/android/push_data.ps1`.
Configure once: `cmake -S app/src/main/cpp -B nativebuild/<abi> -G Ninja -DCMAKE_TOOLCHAIN_FILE=%NDK%/build/cmake/android.toolchain.cmake
-DANDROID_ABI=<abi> -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Debug -DANDROID_NDK=%NDK%`.

### 2.4 Emulator (`grport`)
`emulator -avd grport -gpu host -no-snapshot -memory 6144` (WHPX; the AVD data partition is 6 GB: game data is 1.5 GB). Host
Vulkan is passed through (here: RTX 3060, no `VK_EXT_rasterization_order_attachment_access` -> fb_fetch path **B**; the Adreno
830 is expected to pick path **A** automatically: `gxm_vk_core.cpp` looks for the EXT/ARM extension). `adb shell` may only create
directories in `FILES` itself, not inside directories the app created (they are `rwxr-x---`); the app now creates dirs 0770, and
`push_data.ps1` is meant to run before the first launch. Drive virtual sensors: `adb emu sensor set gyroscope 0.4:-0.8:1.2`.
Touch: `adb shell input swipe X Y X Y 150` (a 150 ms press; the default `input tap` is very short).

## 3. Changes made outside `port/android`
- `runtime/core/fios.c`: `#include <unistd.h>` for `ftruncate` (bionic needs it).
- `runtime/guest.h`, `runtime/core/rt_setjmp.h`, `runtime/core/libc.c`, `runtime/core/kernel.c`: **clang-aarch64 has no
  `__builtin_setjmp/longjmp`** (the arm64 NDK build failed on every generated function using guest setjmp). New macros
  `RT_SJ_WORDS/RT_SJ_SET/RT_SJ_LONG`: unchanged `__builtin_*` everywhere except clang+aarch64, where bionic `_setjmp/_longjmp` with a
  40-word buffer is used. `RT_GUEST_SETJMP` (gen) keeps the same name and is still inline in the generated function's frame.
  (Requires the next recompiler run to keep using `RT_GUEST_SETJMP`; no gen/ edits.)
- No changes to the top-level CMakeLists, `runtime/gxm`, `runtime/media`, `shadertool`, `gen*`.

## 4. Known issues / notes for the other agents
- **Display rotation**: gxm picks `preTransform = caps.currentTransform` and renders unrotated. On a natural-portrait phone in a
  landscape activity that is `ROTATE_90`, which would give a sideways image. The Android platform layer therefore interposes the
  Vulkan loader entry points handed to gxm (`plat_vk_get_instance_proc_addr` returns a wrapper): it reports
  `currentTransform = IDENTITY` with the landscape window extent, and turns `VK_SUBOPTIMAL_KHR` from `vkQueuePresentKHR` into
  success (otherwise the swapchain was rebuilt every frame). The compositor does the 90 degree rotation. A cleaner, cheaper
  solution (render pre-rotated, or set `ci.preTransform` properly and ignore SUBOPTIMAL in `vk_present`) belongs in gxm
  (`gxm_vk_core.cpp` `create_swapchain`/`vk_present`) — I was told not to touch gxm, so this lives in the platform layer for now.
- Touch is mapped into the letterboxed 960x544 rect (aspect preserved by gxm's present blit). The picture is not stretched to 20:9.
- `plat_fatal` shows a toast and sets quit; `rt_fatal` then `_exit(3)`s.
- Android 13+ file managers cannot write to `Android/data`; adb is the supported copy method. Moving game data to a shared
  location would need MANAGE_EXTERNAL_STORAGE (not implemented).
- Data that must be copied is Sony-derived (eboot ELF, shaders, game files); never commit them or the friend package.
- Android lifecycle: the guest keeps running while paused; a lost window blocks the presenting thread in `plat_vk_create_surface`
  until a new window exists.
- Performance on Adreno 830 is untested; generated code is `-O1`. If it is CPU-bound try `-DGR_GEN_OPT="-O2 -g0"` (slower build)
  and `GR_SCALE=1`. The 60 fps patch sets are selectable: `gradlew assembleDebug -PgenDir=gen60` (or `gen60s2`) -> `-DGR_GEN_DIR` (top-level option; untested on Android).

## 5. Wave 2 (Nov 28): perf, controls, settings, packaging  (for the tester: install the new APK over the old one, data is kept)

What changed for the tester
- App is now called **Gravity Rush** with the cat icon on white. Opening it shows a small launcher/settings screen: **Play**, frame rate
  (30 / 60 fps), internal resolution (0.75x..3x, default 2x), PS4-style triggers on/off, left-stick multiplier (default 1.4x),
  FPS overlay, verbose performance log, "skip this screen next time". Settings are saved to `FILES/gr_settings.txt` (KEY=VALUE, same
  syntax as gr_env.txt, which still overrides it).
- **Exit/menu**: hold the **Back** button (or Back gesture held) in game -> menu: Resume / FPS overlay on-off / Recenter gyro / Share log /
  Graphics & control settings (restarts into the launcher) / Quit game. Quit kills the game process.
- **Controls**: Android L1 = Vita L, R1 = Vita R (R1 = gravity float). (Before, L1/R1 produced the PSTV L1/R1 bits that the game ignores,
  and the triggers were the Vita shoulders: that was the swap.) L2/R2 are the PS4 Remastered extras, implemented by synthesising the
  front-touch gestures the Vita game expects: **L2 + R2 held = Gravity Slide** (two fingers at the bottom corners, default
  (0.10,0.90) and (0.90,0.90) of the panel, override `GR_SLIDE_TOUCH=x1,y1,x2,y2`), **R2 alone (or tap) = dodge** (a 160 ms swipe from the screen centre in the
  left-stick direction, forward when the stick rests; R2 is held back 70 ms to see whether L2 follows). Left stick is multiplied by
  `GR_STICK_MULT` (1.4, clamped per axis) so diagonals reach full run speed. `GR_PS4_CONTROLS=0` turns the trigger gestures off (triggers then
  act as Vita L/R as well). The log shows "PS4 triggers: gravity slide touches DOWN/UP" and "dodge swipe dir" so we can see whether it fired.
  UNVERIFIED on hardware: the exact slide touch regions the game wants (taken from meta/gyro.md: "bottom-left + bottom-right").
- **FPS overlay**: top-left, from the launcher or the in-game menu (counts vkQueuePresentKHR).
- **60 fps**: the APK carries two native libs, `libgravityport.so` (gen, stock 30) and `libgravityport60.so` (gen60s2); the launcher picks
  `Game30Activity` or `Game60Activity` (both in process `:game`). APK ~80 MB (libs are compressed, `useLegacyPackaging=true`).
- **Perf**: the shipped libs are now `Release` (-O3 runtime incl. gxm/openh264/faad2; the old APK was a Debug CMake build = -O0 for everything
  but rt_core) with gen at `-O2 -g0`, stripped by Gradle, non-debuggable (still signed with the debug key so it installs over the old APK).
  The log now contains periodic perf summaries (every `GR_PERF` seconds, default 10, 0 = off):
  `PERF fps:` (presented fps avg/min/max), `PERF host CPU total ...top: <thread>[tid]=%` (all host threads, incl. the renderer),
  `PERF cpu freq: cpuN=MHz` (when readable), `PERF window: ...` + one `PERF   <guest thread> cpu % | guest-code % | <import> % | wait:<kind> %`
  line per busy guest thread (50 ms sampler: share of time executing recompiled code vs inside an import such as sceGxm*/sceDisplay* vs waiting on a
  semaphore/event/delay). That table is what tells us whether the game is CPU-bound or blocked. `GXM_PROFILE=1` (settings: verbose performance
  log, or gr_env.txt) additionally prints the gxm render-thread breakdown.
  Other perf changes: guest threads get host names, nice values (GraviteMain/DrawThread -8, gfx/display -6, audio -4, background +4; logged if
  refused) and CPU affinity (all cores >= 70% of the fastest core's frequency, GraviteMain/DrawThread on the >= 90% "prime" cores; topology is
  logged as `cpu topology:`); indirect guest calls (`rt_lookup`) use a hash instead of a 15-step binary search; the log file is buffered
  (it used to do a write() per line onto the FUSE-backed sdcard; WARN/ERROR lines and a 200 ms timer flush it) and logcat only gets WARN/ERROR + the first 400 info lines.
  No busy-waits / coarse sleeps were found in the core sync primitives (all condvar based; `kwait` uses `pthread_cond_timedwait`).
  The 4 GB guest space is a PROT_NONE+NORESERVE mapping committed with mprotect on demand, nothing is pre-touched.
- gyro: the earlier agent's `platform_android.cpp` edits compile and were reviewed (quaternion remap re-derived by hand for ROTATION_90, sensor
  queue, recenter); `meta/gyro_runtime_patch.diff` was applied to `runtime/platform.h` + `runtime/input/{input.h,input.c}` (the diff has CRLF line
  endings: `tr -d '\r' < diff | patch -p1`). Not yet verified on a real phone.

Build / package (arm64, no emulation): `android/build_native.sh arm64-rel gen` and `android/build_native.sh arm64-rel60 gen60s2`
(CMake+Ninja Release, `GR_GEN_OPT=-O2;-g0`, gen jobs capped at 3 each; ~25 min each from scratch), then `android/package_apk.sh` stages
both libs and runs Gradle `assembleRelease` -> `android/friend_package/app-debug-arm64.apk`. Icons: `python android/tools/make_icons.py`.
The Gradle-CMake route (`gradlew assembleDebug`) now also forces a Release native build (`-DGR_ANDROID_DEBUG=ON` to opt out) but only builds one gen variant.
