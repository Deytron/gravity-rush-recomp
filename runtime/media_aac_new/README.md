# `runtime/media_aac_new` — GPL-Compatible Drop-In AAC Decoder (FAAD2 2.11.4)

Drop-in replacement for the former FDK-AAC decoder (`runtime/media/third_party/fdk-aac`, GPL-incompatible) implementing the exact `aacDecoder_*` API used by `runtime/media/audiodec.inc.c` on top of **FAAD2 2.11.4** (**GPL-2.0-or-later**).

## Upstream Source & License

- **Library:** FAAD2 (Freeware Advanced Audio Decoder 2)
- **Pinned version:** `2.11.4` (last standalone pure-C single-library release; `2.12.0` switched to an external shim over FAAC 3.0 / `libfaad3` + `libfaar`)
- **Upstream repository:** `https://github.com/FreewareAdvancedAudio/faad2` (moved from `knik0/faad2`)
- **Archive URL:** `https://github.com/FreewareAdvancedAudio/faad2/archive/refs/tags/2.11.4.zip`
- **Archive SHA-256:** `F4D3630FFDBF17EF17E358007C91D6B51E487DE0771DD2D3B3E994D4F0AD81FF`
- **License:** **GPL-2.0-or-later** (`COPYING` + source headers in `libfaad/*.c`)
- **GPLv2 §2(c) attribution notice:** Include `"Code from FAAD2 is copyright (c) Nero AG, www.nero.com"` in about/credits/license notices.
- **Vendor destination:** `third_party/faad2/` (do not commit the full archive; use the fetch script below or vendor only `COPYING`, `README`, `include/neaacdec.h`, and `libfaad/`).

## 1. Fetch FAAD2 2.11.4

From ``:

```powershell
powershell -ExecutionPolicy Bypass -File tools/fetch_aac.ps1
```

This downloads the `2.11.4` source zip, verifies its SHA-256 checksum, and extracts only the minimal library files (`COPYING`, `README`, `properties.json`, `CMakeLists.txt`, `include/neaacdec.h`, `include/faad.h.in`, `libfaad/**`) into `third_party/faad2/`.

## 2. How to Swap Into `runtime/media`

Once the active movie-bug edits in `runtime/media/` are complete:

### Option A (Minimal 2-line edit — keep `runtime/media_aac_new/` as a sub-target)

1. **`runtime/media/audiodec.inc.c` line 12:**
   ```c
   // Replace:
   #include "third_party/fdk-aac/libAACdec/include/aacdecoder_lib.h"
   // With:
   #include "../media_aac_new/aacdecoder_lib.h"
   ```
   No other changes are needed in `audiodec.inc.c` — all 7 called functions (`aacDecoder_Open`, `aacDecoder_Close`, `aacDecoder_ConfigRaw`, `aacDecoder_SetParam`, `aacDecoder_Fill`, `aacDecoder_DecodeFrame`, `aacDecoder_GetStreamInfo`), `HANDLE_AACDECODER`, `CStreamInfo`, `INT_PCM`, `UCHAR`, `UINT`, `INT`, `TT_MP4_RAW`, `TT_MP4_ADTS`, `AAC_DEC_OK`, and `AAC_PCM_MAX_OUTPUT_CHANNELS` match verbatim.

2. **`runtime/media/CMakeLists.txt`:**
   - Remove the `FDK_SRC` glob/filter (lines 11–16) and the `${TP}/fdk-aac/...` include directories (lines 29–31).
   - Remove `${FDK_SRC}` from `add_library(rt_media STATIC ...)`.
   - Add:
     ```cmake
     add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../media_aac_new ${CMAKE_CURRENT_BINARY_DIR}/media_aac)
     target_link_libraries(rt_media PRIVATE rt_media_aac)
     ```
   - Update the top comment (line 4) from `fdk-aac` to `third_party/faad2 (GPL-2.0-or-later)`.

3. **Remove FDK-AAC:**
   Delete `runtime/media/third_party/fdk-aac/` completely.

### Option B (Fold adapter into `runtime/media/`)

Move `aacdecoder_lib.h` and `aac_faad2_adapter.c` into `runtime/media/`, glob `../../third_party/faad2/libfaad/*.c` directly into `rt_media` with the defines in `CMakeLists.txt`, change line 12 of `audiodec.inc.c` to `#include "aacdecoder_lib.h"`, and delete `runtime/media/third_party/fdk-aac/` and `runtime/media_aac_new/`.

## 3. Verification

- **Desktop (MinGW-w64 GCC):**
  ```powershell
  cmake --build build
  # Standalone media test harness:
  cmake -S runtime/media/test -B build_media_test -G Ninja -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
  cmake --build build_media_test
  ./build_media_test/media_test.exe audio app0:/mp4/ep0103.mp4 ep0103_faad2.wav
  ```
- **Android NDK (`arm64-v8a` and `x86_64`):**
  Pure C99 with zero assembly or external dependencies; compiles cleanly with NDK r27 Clang (`-O2 -DHAVE_INTTYPES_H=1 ... -lm`).

## Notes on Behavioral Parity with FDK-AAC

- **DRC disabled by default:** `APPLY_DRC` is intentionally not defined so FAAD2 matches FDK-AAC's default DRC-off output level (avoids unexpected dynamic range attenuation).
- **Implicit SBR upsampling:** `dontUpSampleImplicitSBR = 1` prevents pure AAC-LC streams `<= 24 kHz` from being unconditionally upsampled 2x; actual SBR/HE-AAC payloads in the bitstream are still decoded.
- **Frame size units:** FAAD2's `NeAACDecFrameInfo.samples` is total interleaved samples (`frameSize * channels`); the adapter converts this to per-channel `CStreamInfo.frameSize = samples / channels` to match FDK-AAC.
- **Channel caps:** `AAC_PCM_MAX_OUTPUT_CHANNELS` enables FAAD2's `downMatrix` for 5.0/5.1 -> stereo and falls back to explicit downmix/upmix in the adapter for other channel combinations (e.g., stereo -> mono).
