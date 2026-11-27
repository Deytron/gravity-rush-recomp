# Gravity Rush (PCSA00011) — Gyro & Motion Controls Specification for Android

> **Scope**: Static analysis of `eboot.bin.elf` (`meta/imports.json`, `meta/functions.json`, `meta/decomp/*.c`, verified against raw ARMv7/Thumb-2 disassembly and Unicorn execution), audit of `runtime/input/input.c` + `android/` + `desktop/platform_sdl.c`, exact Android sensor (`TYPE_GAME_ROTATION_VECTOR`, `TYPE_GYROSCOPE`, `TYPE_ACCELEROMETER`) to Vita `SceMotionState` mapping for both landscape rotations, and a concrete patch plan.

---

## 1. Complete Import & Call-Site Inventory

### 1.1 `SceMotion` Imports (`meta/imports.json`, Library NID `0xDC571B3F`)

Gravity Rush imports **only 4** `SceMotion` functions. It does **not** import `sceMotionStopSampling`, `sceMotionGetSensorState`, `sceMotionGetBasicOrientation`, `sceMotionSetDeadband`, `sceMotionSetGyroBiasCorrection`, `sceMotionSetAngleThreshold`, `sceMotionRotateYaw`, or `sceMotionMagnetometerOn/Off/GetState`.

| Function | NID | Stub Addr | Call Site(s) in `eboot.bin.elf` | Arguments / Usage |
|---|---|---|---|---|
| `sceMotionSetTiltCorrection` | `0xAF09FCDB` | `0x8147e8f0` | `FUN_813df054` (`decomp_017.c:38`, `0x813df070`) | Called once at boot with `1` (enable gravity tilt correction) |
| `sceMotionStartSampling` | `0x28034AC9` | `0x8147e8e0` | `FUN_813df054` (`decomp_017.c:40`, `0x813df07a`) | Called once at boot immediately after `sceCtrlSetSamplingMode(2)` |
| `sceMotionReset` | `0x0FD2CDA2` | `0x8147e8d0` | `FUN_813df054` (`decomp_017.c:41`, `0x813df07e`) | Called once at boot right after `sceMotionStartSampling()`. **Never called again during gameplay** (game does software recentering via `FUN_81152632`) |
| `sceMotionGetState` | `0xBDB32767` | `0x8147e900` | `FUN_813df08c` (`decomp_017.c:153`, `0x813df09a`) | Called once per main-loop frame (`30 Hz` stock, `60 Hz` with 60fps patch) into stack buffer `sp+0x00` (`auStack_258`). **Return code is ignored.** |

### 1.2 Relevant `SceCtrl` & `SceTouch` Imports

| Function | NID | Stub Addr | Call Site(s) | Relevance to Motion / Controls |
|---|---|---|---|---|
| `sceCtrlSetSamplingMode` | `0xA497B150` | `0x8147e890` | `FUN_813df054` (`decomp_017.c:39`) | Called with `2` (`SCE_CTRL_MODE_ANALOG_WIDE`) |
| `sceCtrlReadBufferPositive` | `0x67E7AB83` | `0x8147e880` | `FUN_813df08c` (`decomp_017.c:346`) | Called with `(0, auStack_160, 8)` right after `sceMotionGetState`; ignores return count and reads `auStack_160[0]`; applies stick deadzone `0x5b..0xa4` (`±37` around `128`, scale `1/91 = 0.010989011f`) and negates `ly`/`ry`. Right stick movement triggers motion re-anchor (`FUN_81152632`). |
| `sceTouchGetPanelInfo` | `0x10A2CA25` | `0x8147e950` | `FUN_81153c58` (`decomp_005.c:7818`) | Initializes front (`port 0`) and back (`port 1`) touch panels |
| `sceTouchSetSamplingState` | `0x1B9C5D14` | `0x8147e960` | `FUN_81153c58` (`:7840`), `FUN_81153cd8` (`:7853`) | Starts (`1`) and stops (`0`) touch sampling |
| `sceTouchPeek` | `0xFF082DF0` | `0x8147e970` | `FUN_81153ce8` (`decomp_005.c:7871`) | Called with `(*port, buf, 8)` per frame. Front touch holds (bottom-left + bottom-right) engage **Gravity Slide**, which activates roll-tilt steering (`FUN_81435290`) and Z-accel jump flick (`FUN_814377c0`). Touch drags in ComicDemo (`FUN_8111fd98`) and UI 3D viewers (`FUN_813fa338`/`FUN_813fe08c`) re-anchor `deviceQuat`. |

---

## 2. Exact `SceMotionState` Fields Read by Gravity Rush

`SceMotionState` is `0xF8` (248) bytes (`vita-headers-master/include/psp2/motion.h`, verified against `FUN_813df08c` stack accesses at `0x813df098..0x813df58c`). `SceMotionSensorState` is **never used** (`sceMotionGetSensorState` is not imported).

| Offset | Size | Field | Read by `FUN_813df08c`? | Stored in Input Object (`0x8168c9b8`) | Actually Used by Gameplay? |
|---:|---:|---|---|---|---|
| `0x00` | 4 | `uint32_t timestamp` | **No** | — | No |
| `0x04` | 12 | `SceFVector3 acceleration` (`x,y,z`) | **Yes** (`0x813df520`) | `this + 0x108` (`vec4{x,y,z,0}`) via `FUN_81152282()` | **Yes — `.z` only**, for **Gravity Slide jump flick** (`FUN_814377c0`) |
| `0x10` | 12 | `SceFVector3 angularVelocity` (`x,y,z`) | **Yes** (`0x813df552`) | `this + 0x118` (`vec4{x,y,z,0}`) via `FUN_81152290()` | **No** (debug HUD `FUN_81152342` only, gated on `DAT_8168c2a0 == 0` and calling `bx lr` no-ops `FUN_811522a0/a2`) |
| `0x1C` | 12 | `reserve1[12]` | No | — | No |
| `0x28` | 16 | `SceFQuaternion deviceQuat` (`x,y,z,w`) | **Yes** (`0x813df0b8..0x813df0ea`) | `this + 0xE8` (`vec4{x,y,z,w}`) via `FUN_81152274()`<br>`this + 0xF8` (`euler{rx,ry,rz}` intrinsic `YZX`, order `3`) | **Yes — PRIMARY MOTION INPUT** for all cameras, Gravity Shift, Gravity Slide steering, ComicDemo, and UI 3D viewers.<br>*(Note: `this + 0xF8` Euler angles are computed in `FUN_813df08c` but never read anywhere in the game.)* |
| `0x38` | 64 | `SceUMatrix4 rotationMatrix` | **No** | — | No |
| `0x78` | 64 | `SceUMatrix4 nedMatrix` | **No** | — | No |
| `0xB8` | 4 | `reserve2` | No | — | No |
| `0xBC` | 12 | `SceFVector3 basicOrientation` | **No** | — | No |
| `0xC8` | 8 | `uint64_t hostTimestamp` | **No** | — | No |
| `0xD0` | 40 | `reserve3` / `magnFieldStability` / `dataInfo` | **No** | — | No |

### 2.1 Engine Architecture & Sample Rate

1. **Vita Input Device Singleton** (`DAT_8168c9b8`, vtable `0x815113d8`, created in `FUN_81153e08` when `DAT_81526434 == 1`, default `1`):
   - Initialized in `FUN_81153e08` (`decomp_005.c:7986-7987`) with `deviceQuat` at `0x8168caa0` (`this + 0xE8`) set to **identity `(0, 0, 0, 1)`** (`0x3f800000` in `.w`).
   - Vtable slots: `+0x08 = FUN_813df054` (init), `+0x0C = FUN_813df088` (term), `+0x10 = FUN_813df08c` (poll), `+0x14 = FUN_813df708` (`getPad`), `+0x18 = FUN_813df714` (`getMotion -> this + 0xE8`).
   - Accessed globally via `FUN_81003da2()` -> `FUN_81152274()` (`deviceQuat`), `FUN_81152282()` (`acceleration`), `FUN_81152290()` (`angularVelocity`).
2. **Per-Frame Update & Sample Rate**:
   - Main loop `FUN_8114ec2c` (`decomp_005.c:1496`) calls `FUN_81153c3c()` once per simulation step (**30 Hz** stock, **60 Hz** with the 60fps patch).
   - `FUN_81153c3c()` calls `FUN_81003d72()` (`FUN_813df08c` -> `sceMotionGetState`) and then `FUN_811523dc()`.
   - Because the game integrates orientation inside `SceMotion` (not by integrating `angularVelocity` itself), `SceMotion` should sample Android sensors at **≥200 Hz** (hardware sensor fusion or per-event integration) so `sceMotionGetState` always returns a low-latency, drift-free `deviceQuat` and crisp `acceleration.z` peak.
3. **Game's Software Recentering (`FUN_811523dc` & `FUN_81152632`, verified via Unicorn)**:
   - Globals in `.bss`:
     - `DAT_8168c2b0`: `q_anchor` (saved `deviceQuat` at last recenter; initialized to identity `(0,0,0,1)` by `FUN_81152662` / BSS)
     - `DAT_8168c2c0`: `q_cam_ref` (saved camera orientation at last recenter)
     - `DAT_8168c2d0`: **`q_rel = conj(q_anchor) * deviceQuat`** (verified bit-exact in Unicorn on `0x811523dc`)
     - `DAT_8168c2e0`: `q_delta = conj(q_prev) * deviceQuat` (computed every frame, never read by any function)
     - `DAT_8168c2f0`: `q_prev = deviceQuat`
     - `DAT_8168c300`: `bool is_dummy_motion` (`DAT_81526434 == 0`, always `0` on Vita; when `1`, synthesizes tilt from sticks)
   - `FUN_81152632(q_cam)` sets `q_anchor = q_prev = deviceQuat`, `q_cam_ref = *q_cam`, and calls `FUN_811523dc()`, zeroing `q_rel` to `(0,0,0,1)`. Called automatically whenever entering/exiting camera modes or moving the right stick.

---

## 3. Coordinate Frame, Units & Sign Conventions (Proven from Binary)

### 3.1 Vita Landscape Device Frame

Looking at the screen in landscape orientation:
- **`+X`**: Right along the screen
- **`+Y`**: Up along the screen
- **`+Z`**: Out of the screen, toward the player (right-handed: `+X × +Y = +Z`)

### 3.2 Proof of Every Axis & Sign from Gravity Rush's Code

1. **`deviceQuat` (`{x, y, z, w}`)**:
   - **Reference pose (flat face-up, zero yaw)**: **Identity `(0, 0, 0, +1)`**.
     - Proven by `FUN_81153e08` initializing `this + 0xE8` to `(0, 0, 0, 1)`.
     - Proven by Unicorn execution of `FUN_813df08c`'s inlined `quatToEuler(q, order=3)` (intrinsic `YZX`: `R = R_y(ey) * R_z(ez) * R_x(ex)`):
       - `(0, 0, 0, 1)` -> `euler = (0°, 0°, 0°)`
       - `(0, 0, -1, 0)` (what `input.c`'s current default `GR_MOTION_QUAT_MODE=0` outputs!) -> **`euler = (180°, 180°, 0°)`**!
     - Confirmed by Vita3K (`vita3k/motion/src/motion.cpp:162`): `MotionInput::quat` resets to yuzu-internal `(0,0,-1,0)`, and `get_orientation()` maps `(-q.y, -q.w, q.x, -q.z)` -> **`(0, 0, 0, +1)`**!
   - **Right-handed rotations around `+X`, `+Y`, `+Z`**:
     - **`+X` rotation** (tilting top edge of screen *up/back toward sky*, pitching nose up): `q = (+sin(θ/2), 0, 0, cos(θ/2))`.
       - In `FUN_810688ea` (`decomp_001.c:41108`, Gravity Fall camera), `q_rel` rotates `(0, +1, 0)`: `R_x(+θ)*(0,1,0) = (0, cos θ, +sin θ)` -> `.z * 0.75` pitches camera up.
     - **`+Y` rotation** (turning screen *left*, yaw CCW viewed from above): `q = (0, +sin(θ/2), 0, cos(θ/2))`.
       - In `FUN_8105c2d6` / `FUN_81060aaa` (camera aim), `q_rel` rotates the camera heading left when turning the device left.
     - **`+Z` rotation** (rolling screen *counter-clockwise*, left edge down / right edge up): `q = (0, 0, +sin(θ/2), cos(θ/2))`.
       - **Directly verified via Unicorn on `FUN_81435290` (`0x814352d4..0x81435390`, Gravity Slide steering)**:
         - Rotates `(0, -1, 0)` by `q_rel` and extracts `.x = +sin(θ_z)`:
           - `rotZ(+30°)` (CCW / tilt left) -> `fVar65 = +0.500`
           - `rotZ(-30°)` (CW / tilt right) -> `fVar65 = -0.500`
         - Matches the stick fallback right beside it (`decomp_018.c:39292`: `fVar65 = -left_stick_x`, where left = `+`, right = `-`)!
       - **Directly verified in `FUN_811983b6` (`decomp_006.c:38184`, Gravity Fall steering)**:
         - Rotates `(0, +3.5, 0)` by `q_rel` and extracts `.x = -3.5 * sin(θ_z)`, clamped to `[-1, +1]`, matching stick fallback `+left_stick_x` (right = `+1`, left = `-1`).

2. **`acceleration` (`{x, y, z}` in `g`, where `1.0 g = 9.80665 m/s²`)**:
   - **Vita sign convention**: **Gravity vector in device frame** (`a_vita = -a_proper_android / 9.80665`).
     - Lying flat face-up at rest: **`(0, 0, -1.0)` g**.
     - Held upright facing user at rest: **`(0, -1.0, 0)` g**.
   - **Proven from `FUN_814377c0` (`0x81437fd2..0x81438028`, Gravity Slide jump flick)**:
     - Calls `FUN_81152282()`, extracts `s0 = acceleration.z` (`vdup.32 d0, d1[0]`), and runs a two-stage detector:
       1. While `flag == 0`: if **`acceleration.z > +0.1f`**, arm `flag = 1` and set timer = `15000` ticks (`0.20 s` @ 75 kHz).
       2. While `flag == 1` (within 0.20 s): if **`acceleration.z < -0.1f`**, trigger **Gravity Slide Jump**!
     - Physically, at rest facing the player (`~45°` face-up), `a_vita.z ≈ -0.7 g < -0.1`. Flicking the Vita sharply upward produces a deceleration / negative-specific-force peak (`a_proper.z < -0.1 g` => `a_vita.z > +0.1 g`, arming stage 1), and settling back to gravity (`a_vita.z < -0.1 g`) fires stage 2. If `acceleration.z` were negated (`+1.0 g` at rest), stage 1 would be permanently armed!

3. **`angularVelocity` (`{x, y, z}` in `rad/s`)**:
   - Right-handed angular rate around `+X`, `+Y`, `+Z` (same handedness as `deviceQuat` and Android `TYPE_GYROSCOPE` after landscape axis remap). Not used in gameplay (debug HUD only).

---

## 4. Gameplay Features Using Motion

Every single motion consumer in `eboot.bin.elf`:

| Feature | Functions | Motion Source | Exact Behavior |
|---|---|---|---|
| **3rd-Person / Peek Camera** | `FUN_8105afb8`, `FUN_8105ce4a`, `FUN_8105c2d6`, `FUN_8105e188` (`decomp_001.c`, vtable `0x81508774`, `"PlayerCamera"`) | `DAT_8168c2d0` (`q_rel`) | Converts `q_rel` to Euler (`FUN_8138980c(0)`), derotates `(rx, ry)` by roll `rz`, clamps to `±0.43633232 rad` (`±25°`), scales by in-game gyro sensitivity `DAT_81684070` (`FUN_8105a4d4()`). Re-anchors on stick input via `FUN_81152632`. |
| **Gravity Hover / Shift Aiming Camera (R1)** | `FUN_8105ec4c`, `FUN_8105f4d6`, `FUN_81060aaa`, `FUN_81061c1e` (`decomp_001.c`, vtable `0x81508a04`) | `DAT_8168c2d0` (`q_rel`) | SLERPs identity toward `q_rel` by `0.5 * sensitivity` (`DAT_81684070`) and applies full 3D gyro aiming to the gravity-shift reticle. Re-anchors via `FUN_81152632` whenever right stick is moved or aim mode starts. |
| **Gravity Falling / Flight Camera** | `FUN_8106851a`, `FUN_810688ea`, `FUN_81069c58` (`decomp_001.c`, vtable `0x81508c6c`) | `DAT_8168c2d0` (`q_rel`) | `FUN_810688ea` rotates `(0, 1, 0)` by `q_rel` (`pitch = +z * 0.75`, `bank = -x`); `FUN_81069c58` SLERPs `q_rel` into camera orientation. |
| **First-Person / Lock-On / Special Camera** | `FUN_8106a816`, `FUN_8106bd24`, `FUN_8106cadc` (`decomp_001.c`, vtable `0x81508c8c`) | `DAT_8168c2d0` (`q_rel`) | Scales `q_rel` by `0.5 * sensitivity` via `FUN_81389c18` and composes with camera quaternion. |
| **Kat Mid-Air Gravity Fall / Shift Steering** | `FUN_811983b6`, `FUN_811a469c` (`decomp_006.c`, called from `FUN_81423428`, `81427298`, `814307e8`, `8143b1bc`) | `DAT_8168c2d0` (`q_rel`) | Rotates `(0, +3.5, 0)` (in `811983b6`) or `(0, +1, 0)` (in `811a469c`) by `q_rel`; `.x` steers Kat left/right while falling (clamped `[-1, +1]`). |
| **Gravity Slide — Tilt Steering** | `FUN_814385a4`, `FUN_81435290` (`decomp_018.c`, vtable `0x815183ac`) | `DAT_8168c2d0` (`q_rel`) | Copies `q_rel` to `pauVar42[10]`, rotates `(0, -1, 0)` by `q_rel`, applies deadzone `0.1` (`(|x| - 0.1) / 0.9`) for left/right steering while holding both bottom touchscreen corners. |
| **Gravity Slide — Jump Flick** | `FUN_814377c0` (`decomp_018.c:42014`) | `FUN_81152282()` (`acceleration.z`) | Two-stage Z-axis flick detector: `accel.z > +0.1 g` arms a `0.20 s` window (`15000` ticks @ 75 kHz), then `accel.z < -0.1 g` triggers Gravity Slide Jump. |
| **ComicDemo (Interactive Manga Cutscenes)** | `FUN_81118ffe`, `FUN_8111fd98` (`decomp_004.c:18187, 25328, 25480, 25490`) | `FUN_81152274()` (`deviceQuat` directly) | Captures `conj(deviceQuat)` on panel open / page turn / touch swipe, computes `conj(q_ref) * deviceQuat` every frame for 3D comic-panel tilt parallax. |
| **UI 3D Viewers / Menus (`userzoom` / `userturn` / `motion`)** | `FUN_813fa2dc`, `FUN_813fa338`, `FUN_813fe030`, `FUN_813fe08c` (`decomp_017.c`, vtables `0x81513d7c`, `0x81514018`) | `FUN_81152274()` (`deviceQuat` directly) | Captures `conj(deviceQuat)` on open/reset, computes `conj(q_ref) * deviceQuat` for menu/map/model-viewer tilt parallax. |
| **Debug Motion Overlay (Disabled)** | `FUN_81152342`, `FUN_811522a6`, `FUN_811522ec` (`decomp_005.c`) | `deviceQuat`, `acceleration`, `angularVelocity` | Disabled (`DAT_8168c2a0 == 0`), draw helpers are 2-byte `bx lr` no-ops. |

*(Note: All challenge/minigame modes such as Slide Races, Rift Plane challenges, and Throwing challenges reuse the standard Gravity Slide / Gravity Aim / PlayerCamera motion paths above; there are no separate `sceMotion*` call sites.)*

---

## 5. Audit of Current Implementation — Complete List of Mismatches

### 5.1 Critical Mismatches (`runtime/input/input.c` & `android/`)

1. **`GR_MOTION_QUAT_MODE=0` default injects a bogus 180° Z rotation (`runtime/input/input.c:439`)** — **CRITICAL**:
   - Current code: `if (g_quat_mode == 0) { Quat off = {0, 0, 0, -1}; q = qmul(off, q); } /* Vita3K-compatible offset: flat = (x0,y0,z-1,w0) */`.
   - **Root cause**: Misread Vita3K. `MotionInput::ResetQuaternion()` sets yuzu-internal `quat = (0, 0, -1, 0)`, which `motion.cpp:162 get_orientation()` then permutes via `(-q.y, -q.w, q.x, -q.z)` to **`(0, 0, 0, +1)` (identity)**.
   - **Impact**: Flat face-up returns `(0, 0, -1, 0)` instead of `(0, 0, 0, 1)`. Before the first `FUN_81152632` recenter (while `DAT_8168c2b0 == (0,0,0,1)`), `DAT_8168c2d0` is 180° inverted; `FUN_813df08c`'s Euler output is `[180°, 180°, 0°]` instead of `[0°, 0°, 0°]`.
   - **Fix**: Default `g_quat_mode = 1` (identity at flat reset, `(0, 0, 0, 1)`), or remove the `(0,0,-1,0)` offset entirely.

2. **`TYPE_GAME_ROTATION_VECTOR` is not used on Android, AND raw gyro events are dropped & integrated with stale wall-clock `dt` (`android/app/src/main/cpp/platform_android.cpp:276-376` + `runtime/input/input.c:335-388`)** — **CRITICAL**:
   - `platform_android.cpp` only subscribes to `ASENSOR_TYPE_GYROSCOPE` and `ASENSOR_TYPE_ACCELEROMETER`, ignoring `ASENSOR_TYPE_GAME_ROTATION_VECTOR` (hardware sensor-hub 6-DOF fusion with factory gyro bias calibration and variance-gated tilt correction, available on Samsung S25+ and virtually all modern Android phones).
   - Worse, `gr_platform_process_sensor_events()` (`platform_android.cpp:358-375`) loops over up to 64 events and **overwrites** `g_raw_gyro` / `g_raw_accel` with only the **last** event, discarding all intermediate samples AND `ASensorEvent::timestamp`.
   - Meanwhile `input.c`'s `motion_thread` sleeps 4 ms and integrates that stale `g_raw_gyro` using `now_us()`, causing overshoot/undershoot on fast flicks and beat-frequency jitter against `kthread_wait_all()`'s 4 ms `plat_pump_events()` loop.

3. **First-sample reset race on Android boot (`runtime/input/input.c:323-348, 397-400`)** — **HIGH**:
   - `FUN_813df054` calls `sceMotionStartSampling()` followed immediately by `sceMotionReset()`.
   - If Android sensors have not yet delivered their first event (`has_motion == 0`), `motion_update_locked()` runs `motion_reset_locked()` with dummy `accel = (0, 0, 1)`, sets `g_m.q = (1, 0, 0, 0)`, and clears `g_m.need_reset = 0`.
   - When real sensor data arrives ~50 ms later (with the user holding the phone upright at ~60°), `g_m.q` starts at flat `(0,0,0,1)` and visibly drifts/slews over ~1–2 seconds toward 60° instead of snapping on the first real sample.

4. **Manifest locks single landscape orientation; rotation polling is 500 ms stale (`android/app/src/main/AndroidManifest.xml:36`, `platform_android.cpp:515-541, 870-877`)** — **HIGH**:
   - `AndroidManifest.xml:36` specifies `android:screenOrientation="landscape"`, which blocks `Surface.ROTATION_270` (reverse landscape). Needs `android:screenOrientation="sensorLandscape"`.
   - `platform_android.cpp:870` polls deprecated `WindowManager.getDefaultDisplay().getRotation()` via JNI only every 500 ms. On a 180° landscape flip (`ROTATION_90 <-> ROTATION_270`), Android often does **not** fire `APP_CMD_CONFIG_CHANGED`, leaving motion axes inverted for up to 500 ms, and when `g_display_rotation` finally flips, `input.c`'s orientation filter is not re-aligned to the new display frame.

5. **Over-aggressive Mahony gain in fallback integrator (`runtime/input/input.c:363-369`)** — **MEDIUM**:
   - `kp = 2.0` with wide magnitude gate `0.7 < |a| < 1.3` (time constant `0.5 s`) pulls pitch/roll toward lateral linear accelerations during hand movement or Gravity Slide flicks. Vita3K uses `kp = 0.3` with `0.75..1.25 g`; a tighter gate (`0.85..1.15 g`) and gentler gain (`kp = 0.5`) avoids false tilt during quick movements (only needed for devices lacking `TYPE_GAME_ROTATION_VECTOR`).

### 5.2 Secondary / API-Completeness Mismatches

6. **`rotationMatrix` and `nedMatrix` are written transposed (`runtime/input/input.c:449-454`)**:
   - `SceUMatrix4` is **column-major** (`col0 = {1-2(y²+z²), 2(xy+wz), 2(xz-wy), 0}` per `vita3k/util/include/util/quaternion.h:54-69`). `input.c` writes row-major (`R[r][k]` with `R[0][1] = 2(xy-zw)` at index 1 = transpose). Unused by Gravity Rush, but wrong per Vita ABI.
7. **`basicOrientation` sign is inverted (`runtime/input/input.c:422-430`)**:
   - `input.c` returns `(0, 0, -1)` when lying flat face-up (`acc_vita = (0, 0, -1)`), whereas Vita returns `(0, 0, +1)` (direction of screen-up / `-gravity`, `vita3k/motion/src/motion_input.cpp:245`). Unused by Gravity Rush.
8. **Wrong `SceMotion` error sub-codes (`runtime/input/input.c:409, 434, 436, 461, 463, 473`)**:
   - Uses `0x80360001/02/06` instead of Vita's `SCE_MOTION_ERROR_NOT_SAMPLING = 0x80360206`, `SCE_MOTION_ERROR_ALREADY_SAMPLING = 0x80360207`, `SCE_MOTION_ERROR_NULL_PARAMETER = 0x80360209`, `SCE_MOTION_ERROR_ANGLE_OUT_OF_RANGE = 0x8036020A`, `SCE_MOTION_ERROR_OUT_OF_BOUNDS = 0x80360205`.
   - Also `sceMotionGetState_`: because Gravity Rush ignores the return value, on error or `has_motion == 0` it should still ensure valid identity defaults rather than leaving caller stack uninitialized if ever called early.
9. **`sceMotionRotateYaw` sign (`runtime/input/input.c:416`)**:
   - Uses `+rad` (`qexp(0, 0, rad)`), while Vita3K uses `-rad` (`MotionInput::RotateYaw`). Unused by Gravity Rush.
10. **Dummy initial accel mismatch (`platform_android.cpp:193` and `desktop/platform_sdl.c:63, 174`)**:
    - Both initialize `accel[1] = -1.0f` instead of `(0, 0, +1.0f)` per `PLATFORM_NEEDS.md`.
    - `desktop/platform_sdl.c:196-202` also forwards SDL gamepad gyro/accel without the `(x, -z, +y)` DS4/DualSense axis remap (`vita3k/motion/src/motion.cpp:237`).
11. **`sceCtrlSetSamplingMode(2)` clamped to `1` (`runtime/input/input.c:171`)**:
    - Game calls `sceCtrlSetSamplingMode(2)` (`SCE_CTRL_MODE_ANALOG_WIDE`); `input.c` stores `1`. Harmless for `ReadBufferPositive` (analog is enabled for both 1 and 2), minor mismatch only for `GetSamplingMode`.
12. **No user-accessible Recenter / Calibration trigger on Android**:
    - While Gravity Rush auto-recenters on right-stick input and mode transitions, players using touchscreen-only or wanting to zero drift/comfort pose during long hover/slide segments benefit from a quick Recenter action (e.g., overlay button or gamepad combo) calling `sceMotionReset`-equivalent yaw zeroing.

---

## 6. Android Sensor → Vita `SceMotionState` Mathematical Mapping

### 6.1 Coordinate Frames & Display Rotation Angle `α`

- **Android natural device frame `D_0`**: Fixed to hardware chassis (`+X_0` right, `+Y_0` up, `+Z_0` out of screen in the device's natural orientation — portrait on phones like Samsung S25+, landscape on landscape-natural tablets).
- **`Display.getRotation()` (`Surface.ROTATION_*`)**: Counter-clockwise rotation angle `α` of the logical screen relative to the device's natural orientation:
  - `ROTATION_0` (`0`): `α = 0°` (natural)
  - `ROTATION_90` (`1`): `α = +90°` (standard landscape on phones: earpiece/top on **left**, charging port on **right**)
  - `ROTATION_180` (`2`): `α = +180°` (upside-down)
  - `ROTATION_270` (`3`): `α = -90°` / `+270°` (reverse landscape on phones: earpiece/top on **right**, charging port on **left**)

Because `Surface.ROTATION_*` is **always** measured from the device's natural sensor orientation `D_0`, the same 4-case remap works identically on both portrait-natural phones (`ROTATION_90` / `ROTATION_270`) and landscape-natural tablets (`ROTATION_0` / `ROTATION_180`).

Let `v_S = R_z(+α) * v_{D_0}` map any 3D vector from Android natural frame `D_0` to Vita landscape screen frame `S` (`+X` right, `+Y` up, `+Z` out of screen):

| `Surface.ROTATION_*` | `α` | `v_S.x` | `v_S.y` | `v_S.z` |
|---|---:|---|---|---|
| `ROTATION_0` (`0`) | `0°` | `+v_0.x` | `+v_0.y` | `+v_0.z` |
| `ROTATION_90` (`1`, landscape left) | `+90°` | `-v_0.y` | `+v_0.x` | `+v_0.z` |
| `ROTATION_180` (`2`, reverse natural) | `180°` | `-v_0.x` | `-v_0.y` | `+v_0.z` |
| `ROTATION_270` (`3`, landscape right) | `-90°` | `+v_0.y` | `-v_0.x` | `+v_0.z` |

*(Check: `det(R_z(+α)) = +1`, so both polar vectors like acceleration and axial pseudovectors like angular velocity transform with the exact same table.)*

---

### 6.2 Per-Field Mapping Table (Android → `PlatInput` → `SceMotionState`)

#### A. `TYPE_ACCELEROMETER` (`ASENSOR_TYPE_ACCELEROMETER`, m/s², proper acceleration `+g` upward) → `SceMotionState.acceleration` (in `g`, gravity direction)

1. Convert to `g` and remap `D_0 → S` (`PlatInput.accel` — specific force, flat face-up = `(0, 0, +1)`):
   - **`ROTATION_90`**: `a_spec = ( -a_0.y / g0, +a_0.x / g0, +a_0.z / g0 )`
   - **`ROTATION_270`**: `a_spec = ( +a_0.y / g0, -a_0.x / g0, +a_0.z / g0 )`
   - where `g0 = 9.80665f`.
2. Convert to Vita gravity convention (`SceMotionState.acceleration`, flat face-up = `(0, 0, -1)`):
   - **`acceleration = ( -a_spec.x, -a_spec.y, -a_spec.z )`**, clamped per-axis to `[-7.0, +7.0]` g.
   - Combined direct formula:
     - **`ROTATION_90`**: `acc_vita = ( +a_0.y / 9.80665, -a_0.x / 9.80665, -a_0.z / 9.80665 )`
     - **`ROTATION_270`**: `acc_vita = ( -a_0.y / 9.80665, +a_0.x / 9.80665, -a_0.z / 9.80665 )`
   - **Verification**:
     - Flat face-up (`a_0 = (0, 0, +9.81)`): `acc_vita = (0, 0, -1.0)` in both `ROTATION_90` and `ROTATION_270`.
     - Upright facing user in `ROTATION_90` (`a_0 = (+9.81, 0, 0)`): `acc_vita = (0, -1.0, 0)`.
     - Upright facing user in `ROTATION_270` (`a_0 = (-9.81, 0, 0)`): `acc_vita = (0, -1.0, 0)`.
     - Upward flick stop (`a_0.z < -0.98 m/s²`): `acc_vita.z > +0.1 g` -> arms Gravity Slide jump!

#### B. `TYPE_GYROSCOPE` (`ASENSOR_TYPE_GYROSCOPE`, rad/s, already calibrated by Android HAL) → `SceMotionState.angularVelocity` (rad/s)

- Remap `D_0 → S` (identical sign to Vita, no negation):
  - **`ROTATION_90`**: `angularVelocity = ( -g_0.y, +g_0.x, +g_0.z )`
  - **`ROTATION_270`**: `angularVelocity = ( +g_0.y, -g_0.x, +g_0.z )`
- Apply optional sensitivity / invert knobs (`GR_GYRO_SENS`, `GR_GYRO_INVERT`), deadband (`|ω| < 0.004 rad/s` when enabled), and clamp to `±10π rad/s`.
- **Verification**:
  - Pitching landscape screen top edge UP/away (right-hand `+X_scr`):
    - In `ROTATION_90`, `+X_scr = -Y_0`, so `g_0 = (0, -ω, 0)` -> `ω_scr = (+ω, 0, 0)`.
    - In `ROTATION_270`, `+X_scr = +Y_0`, so `g_0 = (0, +ω, 0)` -> `ω_scr = (+ω, 0, 0)`.
  - Turning landscape screen LEFT (right-hand `+Y_scr`):
    - In `ROTATION_90`, `+Y_scr = +X_0`, so `g_0 = (+ω, 0, 0)` -> `ω_scr = (0, +ω, 0)`.
    - In `ROTATION_270`, `+Y_scr = -X_0`, so `g_0 = (-ω, 0, 0)` -> `ω_scr = (0, +ω, 0)`.
  - Rolling landscape screen CCW / steering left (right-hand `+Z_scr`):
    - In both rotations, `+Z_scr = +Z_0`, so `g_0 = (0, 0, +ω)` -> `ω_scr = (0, 0, +ω)`.

#### C. `TYPE_GAME_ROTATION_VECTOR` (`ASENSOR_TYPE_GAME_ROTATION_VECTOR = 15`) → `SceMotionState.deviceQuat` (`{x, y, z, w}`)

Android's `TYPE_GAME_ROTATION_VECTOR` outputs unit quaternion `q_0 = (x, y, z, w)` (`e.data[0..3]`; if `w` is omitted/zero with `x²+y²+z² <= 1`, reconstruct `w = sqrt(max(0, 1 - x² - y² - z²))`), representing rotation from **device natural frame `D_0` to world frame `W`** (`+Z_W` = up, arbitrary horizontal yaw, no magnetometer jitter):
```
v_W = R(q_0) * v_{D_0}
```

1. **Landscape orientation remap (`D_0 → S`)**:
   Since `v_{D_0} = R_z(-α) * v_S`, the quaternion mapping **landscape screen frame `S` to world frame `W`** is the right-multiplication:
   ```
   q_scr = q_0 * q_z(-α)
   ```
   Expanded closed-form (with `s = √½ = 0.7071067811865475244`):

   | `Surface.ROTATION_*` | `q_z(-α)` | `q_scr = (qx, qy, qz, qw)` |
   |---|---|---|
   | `ROTATION_0` (`0`) | `(0, 0, 0, 1)` | `(  x,          y,          z,          w        )` |
   | `ROTATION_90` (`1`) | `(0, 0, -s, s)` | `( (x - y)*s,  (x + y)*s,  (z - w)*s,  (w + z)*s )` |
   | `ROTATION_180` (`2`) | `(0, 0, -1, 0)` | `( -y,         +x,         -w,         +z        )` |
   | `ROTATION_270` (`3`) | `(0, 0, +s, s)` | `( (x + y)*s,  (y - x)*s,  (z + w)*s,  (w - z)*s )` |

   *(Verified numerically to `< 1e-16` for all 3 screen-axis rotations, arbitrary world yaw, and gravity projection `q_scr⁻¹ * (0,0,1)`.)*

2. **Recentering (`sceMotionReset()` & first-sample / rotation-change / user recenter)**:
   - **When `tiltCorrection == 1`** (Gravity Rush's setting from `FUN_813df054`):
     Zero world-Z yaw `ψ` while preserving pitch and roll relative to gravity, using a **gimbal-lock-free horizontal X-axis projection** (safe at both flat `0°` AND upright `60°–90°` handheld poses!):
     ```c
     // Column 0 of R(q_scr) = screen +X axis in world frame W:
     double xw_x = 1.0 - 2.0 * (q.y*q.y + q.z*q.z);
     double xw_y = 2.0 * (q.x*q.y + q.w*q.z);
     double psi;
     if (xw_x*xw_x + xw_y*xw_y > 1e-4) {
         psi = atan2(xw_y, xw_x);
     } else {
         // Fallback only if rolled ±90° vertically: use screen +Y in world XY
         double yw_x = 2.0 * (q.x*q.y - q.w*q.z);
         double yw_y = 1.0 - 2.0 * (q.x*q.x + q.z*q.z);
         psi = atan2(-yw_x, yw_y);
     }
     // Left-multiply offset to zero world-Z yaw:
     q_yaw_offset = (Quat){ .w = cos(-psi * 0.5), .x = 0, .y = 0, .z = sin(-psi * 0.5) };
     ```
     Then every frame:
     ```c
     q_vita = qnorm(qmul(q_yaw_offset, q_scr));
     ```
     - **Check**: Flat face-up at reset -> `q_vita = (0, 0, 0, +1)` (identity). Held upright at `90°` facing any compass heading -> `q_vita = R_x(+90°) = (+√½, 0, 0, +√½)` (pure pitch, zero yaw).
     - **Check with Gravity Rush's relative anchor**: `q_rel = conj(q_anchor) * q_vita = conj(q_scr_anchor) * conj(q_yaw_offset) * q_yaw_offset * q_scr = conj(q_scr_anchor) * q_scr`, so yaw offset cancels identically in all relative modes while keeping absolute `deviceQuat` clean for `FUN_813df08c` and pre-anchor frames!
   - **When `tiltCorrection == 0`**:
     Full 3-axis recenter to identity: `q_offset = qconj(q_scr)`, `q_vita = qnorm(qmul(q_offset, q_scr))` (or pure gyro integration without accelerometer feedback).
   - **When `GR_GYRO_SENS != 1.0` or `GR_GYRO_INVERT != 0`** (user overrides):
     Either route through the per-event gyro+accel integrator (with scaled/inverted `ω`), OR keep `TYPE_GAME_ROTATION_VECTOR` when `sens == 1.0 && invert == 0` (recommended default, since Gravity Rush already exposes its own in-game gyro sensitivity slider `DAT_81684070`).

3. **Fallback when `TYPE_GAME_ROTATION_VECTOR` is unavailable (e.g., x86_64 emulator or desktop gamepad)**:
   - Integrate **every** `ASensorEvent` of `ASENSOR_TYPE_GYROSCOPE` inside the sensor drain loop using `dt = (e.timestamp - prev_gyro_ts_ns) * 1e-9` (clamped to `[0, 0.05] s`), NOT by polling a stale snapshot at 250 Hz!
   - Apply gentle Mahony tilt correction (`kp = 0.5`, magnitude gate `0.85 < |a_spec| < 1.15 g`) when `tiltCorrection == 1`.
   - Snap `q` to gravity (`motion_reset_locked()`) on the **first valid real sensor sample** (`has_motion` transitioning `0 → 1`) and whenever `display_rotation` changes.

#### D. Remaining `SceMotionState` Fields (for full Vita ABI correctness)

- **`rotationMatrix`** (`+0x38`, 4×4 **column-major**):
  ```c
  // col 0..3 laid out linearly in memory (matches Vita3K quaternion.h:54-69):
  M[0]  = 1 - 2*(y*y + z*z);  M[1]  = 2*(x*y + w*z);      M[2]  = 2*(x*z - w*y);      M[3]  = 0;
  M[4]  = 2*(x*y - w*z);      M[5]  = 1 - 2*(x*x + z*z);  M[6]  = 2*(y*z + w*x);      M[7]  = 0;
  M[8]  = 2*(x*z + w*y);      M[9]  = 2*(y*z - w*x);      M[10] = 1 - 2*(x*x + y*y);  M[11] = 0;
  M[12] = 0;                  M[13] = 0;                  M[14] = 0;                  M[15] = 1;
  ```
- **`nedMatrix`** (`+0x78`): Copy `rotationMatrix` (no magnetometer required; Gravity Rush never reads `nedMatrix`).
- **`basicOrientation`** (`+0xBC`): Dominant axis of **`+a_spec`** (`-acc_vita`, so flat face-up = `(0, 0, +1)`), using `g_m.angle_threshold`.
- **`timestamp`** (`+0x00`, `uint32_t` µs) and **`hostTimestamp`** (`+0xC8`, `uint64_t` µs): Latest sensor sample timestamp in microseconds (monotonic).
- **`magnFieldStability`** (`+0xF4`): `0` (`SCE_MOTION_MAGNETIC_FIELD_UNSTABLE`). **`dataInfo`** (`+0xF5`): `0`.

---

## 7. Concrete Patch Plan

> **Ownership note**: `runtime/platform.h` is owned by runtime core, `runtime/input/*` is owned by the media/input agent, and `android/*` is owned by the Android shell agent. Keep changes cleanly decoupled across the `PlatInput` boundary.

### 7.1 `runtime/platform.h` (Minimal Backward-Compatible Extension)

Extend `PlatInput` (`runtime/platform.h:45-54`) with optional hardware-fused orientation + sensor sequence/timestamp fields (zero-initialized by existing platforms so desktop/tests keep working untouched):
```c
typedef struct PlatInput {
    uint64_t timestamp_us;
    uint32_t buttons;
    uint8_t  lx, ly, rx, ry;
    int      front_count, back_count;
    PlatTouch front[8], back[4];
    float    gyro[3];          /* rad/s, screen axes (+X right, +Y up, +Z out) */
    float    accel[3];         /* specific force in g, screen axes (flat face-up = 0,0,+1) */
    int      has_motion;       /* 1 if gyro/accel are real sensor data */
    /* --- NEW (optional hardware orientation fusion & rotation epoch) --- */
    float    quat[4];          /* {x, y, z, w} screen->world from TYPE_GAME_ROTATION_VECTOR */
    int      has_quat;         /* 1 if quat[] is valid hardware-fused orientation */
    int      motion_epoch;     /* incremented by platform on display rotation flip (90<->270) */
    uint64_t motion_ts_us;     /* hardware sensor timestamp in us (0 = use wall clock) */
} PlatInput;
```

### 7.2 `runtime/input/input.h` & `runtime/input/input.c`

1. **Fix `GR_MOTION_QUAT_MODE` default (`input.c:46, 439`)**:
   - Change default `g_quat_mode` from `0` to `1` (identity `(0, 0, 0, 1)` at flat face-up). Keep `GR_MOTION_QUAT_MODE=0` only as an explicit legacy override if ever needed.
2. **Add `inp_android_quat_to_screen()` helper (`input.h` + `input.c`)**:
   - Implement the exact 4-case scalar formula `q_scr = q_0 * q_z(-α)` from §6.2.C (including `w` reconstruction if `w == 0` and renormalization).
3. **Consume `in.has_quat` fast-path in `motion_update_locked()` (`input.c:335-372`)**:
   - Track `g_m.was_having_motion` and `g_m.last_epoch`:
     - When `in.has_motion` transitions `0 → 1`, or `in.motion_epoch != g_m.last_epoch`, set `g_m.need_reset = 1`.
   - When `in.has_quat && g_gyro_sens == 1.0f && g_gyro_invert == 0`:
     - If `g_m.need_reset`: compute yaw-zeroing `g_m.q_offset` (if `g_m.tilt`: `q_z(-ψ)` via horizontal `+X` projection; else `qconj(q_in)`), clear `g_m.need_reset = 0`.
     - Set `g_m.q = qnorm(qmul(g_m.q_offset, q_in))`.
     - Still run `sceMotionRotateYaw` by pre-multiplying `g_m.q_offset = qnorm(qmul(qexp(0, 0, -rad), g_m.q_offset))`.
   - Else (fallback gyro+accel path):
     - Use `dt` from `in.motion_ts_us` when available (avoiding re-integrating identical samples when `in.motion_ts_us == g_m.last_sensor_ts_us`!).
     - Tune Mahony tilt gain from `kp = 2.0` to `kp = 0.5` with magnitude gate `0.85 < an < 1.15`.
4. **Fix `rotationMatrix` / `nedMatrix` layout (`input.c:449-454`)**:
   - Write column-major (`M[0..15]` per §6.2.D) instead of row-major transpose.
5. **Fix `basicOrientation` sign (`input.c:422-430`)**:
   - Pass `+g_m.accel_spec` (specific force, up = `+1`) instead of negated `ac`, so flat face-up gives `(0, 0, +1)`.
6. **Fix `SceMotion` error codes & `sceCtrlSetSamplingMode` (`input.c:171, 409, 434-473`)**:
   - Update to Vita values: `0x80360206` (`NOT_SAMPLING`), `0x80360207` (`ALREADY_SAMPLING`), `0x80360209` (`NULL_PARAMETER`), `0x8036020A` (`ANGLE_OUT_OF_RANGE`), `0x80360205` (`OUT_OF_BOUNDS`).
   - Store `g_ctrl_mode = (int)ARG(0)` (0/1/2) instead of clamping to 0/1.
7. **Expose `inp_recenter_motion()` (`input.h` + `input.c`)**:
   - Sets `g_m.need_reset = 1` under `g_lock` so Android UI / gamepad shortcut can recenter yaw at any time.

### 7.3 `android/` (`AndroidManifest.xml`, `platform_android.cpp`, `MainActivity.java`)

1. **`android/app/src/main/AndroidManifest.xml:36`**:
   - Change `android:screenOrientation="landscape"` → `android:screenOrientation="sensorLandscape"` so both `ROTATION_90` and `ROTATION_270` work seamlessly.
2. **`android/app/src/main/cpp/platform_android.cpp`**:
   - **Enable `ASENSOR_TYPE_GAME_ROTATION_VECTOR` (`type = 15`)** alongside `ASENSOR_TYPE_GYROSCOPE` and `ASENSOR_TYPE_ACCELEROMETER` at `kTargetSensorPeriodUs = 5000` (200 Hz, clamped to `ASensor_getMinDelay`).
   - **In `gr_platform_process_sensor_events()` (`:353-376`)**:
     - Handle `ASENSOR_TYPE_GAME_ROTATION_VECTOR`: store `g_raw_quat[0..3] = {e.data[0], e.data[1], e.data[2], e.data[3]}`, `g_snap.input.has_quat = 1`, `g_snap.input.has_motion = 1`, `g_last_sensor_ts_us = e.timestamp / 1000`.
     - For `ASENSOR_TYPE_GYROSCOPE` (fallback when `!g_game_rot_sensor`): accumulate `delta_angle += gyro * dt_event` (using `e.timestamp` ns deltas) OR integrate into a fallback quaternion right inside the event loop so zero gyro events are dropped between `plat_pump_events()` ticks!
     - For `ASENSOR_TYPE_ACCELEROMETER`: keep latest `g_raw_accel[0..2]` AND track a short peak-hold or pass latest sample directly (200 Hz drain with 4 ms `kthread_wait_all()` means ≤1 sample latency; ensure peak `accel.z > +0.1 g` for Gravity Slide jump is never missed — optionally hold any `acc_vita.z > +0.15 g` spike for 1 frame = 33 ms so a 5 ms flick peak doesn't vanish between two 30 Hz `sceMotionGetState` polls!).
   - **In `plat_get_input()` (`:755-775`)**:
     - Call `inp_android_to_screen(ra, rg, rot, out->accel, out->gyro)` AND `inp_android_quat_to_screen(rq, rot, out->quat)`.
     - Populate `out->has_quat`, `out->motion_epoch = g_rot_epoch`, `out->motion_ts_us`.
   - **Fix initial dummy accel (`:193`)**:
     - Change `g_snap.input.accel[1] = -1.0f;` → `g_snap.input.accel[2] = 1.0f;`.
   - **Immediate rotation tracking (replace 500 ms JNI polling)**:
     - Register a `DisplayManager.DisplayListener` in `MainActivity.java` calling a lightweight JNI setter `nativeSetDisplayRotation(int rot)` whenever `onDisplayChanged` fires (catches `ROTATION_90 ↔ ROTATION_270` 180° flips instantaneously without polling `getDefaultDisplay()`!), incrementing `g_rot_epoch` when `rot` changes. Keep an initial query on `onCreate`/`onResume`.
3. **`android/app/src/main/java/com/gravityport/app/MainActivity.java`**:
   - Add `DisplayManager.DisplayListener` calling `nativeSetDisplayRotation(getDisplay().getRotation())` (API 30+ `getDisplay()`, fallback `getWindowManager().getDefaultDisplay().getRotation()`).
   - Optional: add a small non-focusable "Recenter Gyro" button next to "Share log" (or bind a gamepad combo like `L3+R3` in `platform_android.cpp`) calling `inp_recenter_motion()`.

### 7.4 `desktop/platform_sdl.c` (Minor Parity Cleanup)

- Fix dummy initial `accel` at lines 63 & 174 from `(0, -1, 0)` to `(0, 0, +1)` to match `PLATFORM_NEEDS.md`.
- Remap `SDL_GameControllerGetSensorData` (`SDL_SENSOR_GYRO` / `SDL_SENSOR_ACCEL`) from SDL gamepad axes `(x, y, z)` to Vita screen axes `(x, -z, +y)` (matching `vita3k/motion/src/motion.cpp:237`) so DualShock 4 / DualSense controllers work out of the box on Windows testing.

---

## 8. Verification Checklist (Real Device — Samsung S25+)

1. **Flat Face-Up Baseline**: Lay phone flat face-up in `ROTATION_90` and `ROTATION_270` -> log `sceMotionGetState`:
   - `acceleration ≈ (0.0, 0.0, -1.0)` g
   - `angularVelocity ≈ (0.0, 0.0, 0.0)` rad/s
   - `deviceQuat ≈ (0.0, 0.0, 0.0, +1.0)` (NOT `(0, 0, -1, 0)`!)
2. **Gravity Shift Aiming (R1 hover)**:
   - Pitch phone top edge UP (toward sky) -> reticle aims **UP**.
   - Yaw phone LEFT -> reticle aims **LEFT**.
   - Move right stick -> reticle smoothly re-anchors without jumping.
3. **Gravity Slide (hold both bottom touchscreen corners)**:
   - Roll phone CCW (left side down, steering wheel left) -> Kat steers **LEFT**.
   - Roll phone CW (right side down, steering wheel right) -> Kat steers **RIGHT**.
   - Flick phone sharply upward -> Kat performs **Gravity Slide Jump** (and does NOT false-jump at rest!).
4. **Both Landscape Rotations (`ROTATION_90` ↔ `ROTATION_270`)**:
   - Flip phone 180° while playing -> screen flips smoothly, all 3 axes (`pitch`, `yaw`, `roll`) and `acceleration.z` maintain identical physical directions immediately (no 500 ms inverted window).
5. **ComicDemo & UI 3D Viewers**:
   - Tilt phone gently -> 3D comic panels / menus shift smoothly in the natural direction; swiping to next page re-centers cleanly.
