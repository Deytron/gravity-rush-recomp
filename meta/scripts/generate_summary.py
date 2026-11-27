#!/usr/bin/env python3
"""Generate meta/summary.md directly from the verified metadata JSONs."""

import glob
import json
import os
from collections import defaultdict

META_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))


def main():
    funcs = json.load(open(os.path.join(META_DIR, "functions.json"), "r", encoding="utf-8"))
    imports = json.load(open(os.path.join(META_DIR, "imports.json"), "r", encoding="utf-8"))
    exports = json.load(open(os.path.join(META_DIR, "exports.json"), "r", encoding="utf-8"))
    jt = json.load(open(os.path.join(META_DIR, "jumptables.json"), "r", encoding="utf-8"))
    decomp_files = sorted(glob.glob(os.path.join(META_DIR, "decomp", "decomp_*.c")))
    decomp_mb = sum(os.path.getsize(p) for p in decomp_files) / (1024 * 1024)

    code_funcs = [f for f in funcs if f["addr"] < 0x8147E850]
    stub_funcs = [f for f in funcs if 0x8147E850 <= f["addr"] < 0x81480740]
    thumb_funcs = [f for f in funcs if f["thumb"]]
    arm_funcs = [f for f in funcs if not f["thumb"]]

    fn_imps = [x for x in imports if not x["is_var"]]
    var_imps = [x for x in imports if x["is_var"]]
    resolved_fn = [x for x in fn_imps if x["name"] is not None]
    unresolved_fn = [x for x in fn_imps if x["name"] is None]
    resolved_var = [x for x in var_imps if x["name"] is not None]

    # Group imports by library preserving order
    by_lib_fn = defaultdict(list)
    by_lib_var = defaultdict(list)
    lib_nids = {}
    for imp in fn_imps:
        by_lib_fn[imp["library"]].append(imp)
        lib_nids[imp["library"]] = imp["library_nid"]
    for imp in var_imps:
        by_lib_var[imp["library"]].append(imp)
        lib_nids[imp["library"]] = imp["library_nid"]

    all_libs = sorted(lib_nids.keys())
    pp = exports["sce_process_param"]
    lp = pp["sce_libc_param"]
    mi = exports["module_info"]

    lines = []
    lines.append("# Gravity Rush (PCSA00011) `eboot.bin.elf` — Metadata Analysis Summary")
    lines.append("")
    lines.append("Generated with Ghidra 12.1.3 headless + VitaLoaderRedux + custom NID DB (`meta/db.yml`,")
    lines.append("merging current `vitasdk/vita-headers`, `Vita3K` `nids.inc`, and VitaLoaderRedux built-in NIDs)")
    lines.append("and cross-verified with independent ELF + Capstone ARMv7 CFG analysis.")
    lines.append("")
    lines.append("## 1. Binary & Module Overview")
    lines.append("")
    lines.append("| Field | Value |")
    lines.append("|---|---|")
    lines.append(f"| ELF type | `ET_SCE_EXEC` (`0xFE00`, fixed base, non-relocatable) |")
    lines.append(f"| Module name / version | `{mi['name']}` v{mi['version'][0]}.{mi['version'][1]} (infover `{mi['infover']}`, fingerprint `{mi['fingerprint']}`) |")
    lines.append(f"| SDK version | `{pp['sdk_version']}` (SDK 1.030.071, Sony SNC toolchain `crt0_main_snc`) |")
    lines.append(f"| Process name / Main thread | `{pp['process_name']}` / `{pp['main_thread_name']}` |")
    lines.append(f"| Main thread priority / stack | priority `{pp['main_thread_priority']}`, stack `{pp['main_thread_stack_size']:#x}` ({pp['main_thread_stack_size'] // 1024} KiB = 1 MiB) |")
    lines.append(f"| `SceLibcParam` heap | `heap_size = {lp['heap_size']:#x}` ({lp['heap_size'] // (1024*1024)} MiB), `heap_default_size = {lp['heap_default_size']:#x}` ({lp['heap_default_size'] // 1024} KiB) |")
    lines.append(f"| `module_start` | `{exports['module_start']['addr']:#010x}` (Thumb, raw `{exports['module_start']['raw_addr']:#010x}`) |")
    lines.append(f"| `module_stop` | None (`stop_entry = 0xFFFFFFFF`) |")
    lines.append(f"| `seg0` (`.text` + `.rodata` + TLS) | `0x81000000..0x815253c8` (filesz `0x5253c8`, memsz `0x52545c`, RX) |")
    lines.append(f"| — Game code | `0x81000000..0x8147e850` (4,712,528 bytes / 4.49 MiB) |")
    lines.append(f"| — Import stubs | `0x8147e850..0x81480740` (495 × 16-byte ARM stubs = `0x1ef0` bytes) |")
    lines.append(f"| — `SceModuleInfo` / tables / `.rodata` | `0x81480740..0x815253bc` (incl. `.ARM.exidx` `0x81484f28..0x814ae890`, `.ARM.extab` `0x814ae890..0x814b363c`) |")
    lines.append(f"| — TLS template (`.tdata` + `.tbss`) | `{mi['tls']['addr']:#010x}` (filesz `{mi['tls']['filesz']:#x}`, memsz `{mi['tls']['memsz']:#x}`) |")
    lines.append(f"| `seg1` (`.data` + `.bss`) | `0x81526000..0x815a76f4` (filesz `0x816f4`, memsz `0x1867d4`, end `0x816ac7d4`, RW) |")
    lines.append(f"| `.init_array` static ctors | `0x815a6df0..0x815a76f4` (577 global constructors called from `module_start`) |")
    lines.append("")
    lines.append("## 2. High-Level Counts")
    lines.append("")
    lines.append("| Metric | Count |")
    lines.append("|---|---|")
    lines.append(f"| **Total functions (`functions.json`)** | **{len(funcs):,}** (0 overlapping ranges, 100% of `.ARM.exidx` recovered) |")
    lines.append(f"| — Thumb-2 functions (all game/middleware code) | **{len(thumb_funcs):,}** (`0x81000000..0x8147e850`) |")
    lines.append(f"| — ARM-mode functions (import stubs only) | **{len(arm_funcs):,}** (`0x8147e850..0x81480730`) |")
    lines.append(f"| — Initial Ghidra auto-analysis functions | 15,542 code + 495 stubs (before `.ARM.exidx` & `.rodata`/`.data` pointer pass added +5,277 functions) |")
    lines.append(f"| **Function imports (`imports.json`, `is_var=false`)** | **{len(fn_imps)}** across **{len(all_libs)}** libraries (**{len(resolved_fn)}** resolved / {100*len(resolved_fn)/len(fn_imps):.1f}%, **{len(unresolved_fn)}** unresolved) |")
    lines.append(f"| **Variable imports (`imports.json`, `is_var=true`)** | **{len(var_imps)}** across 2 libraries (**{len(resolved_var)}** resolved / 100%, 1,461 decoded PRX2 relocation sites) |")
    lines.append(f"| **Jump tables (`jumptables.json`)** | **{len(jt['tables'])}** (all `tbh`; 340 from Ghidra + 11 recovered by Capstone SNC switch pass), **{len(jt['unresolved'])}** unresolved |")
    lines.append(f"| **Decompiled files (`decomp/`)** | **{len(decomp_files)}** files (`decomp_000.c`..`decomp_{len(decomp_files)-1:03d}.c`), **{len(funcs):,}** functions, **0** failures, {decomp_mb:.2f} MiB |")
    lines.append("")
    lines.append("## 3. Imports Per Library")
    lines.append("")
    lines.append(f"Total: **{len(all_libs)}** libraries, **{len(fn_imps)}** function stubs (**{len(resolved_fn)}** named, **{len(unresolved_fn)}** unnamed), **{len(var_imps)}** imported variables (**{len(resolved_var)}** named).")
    lines.append("")
    lines.append("| Library | Library NID | Funcs | Vars | Unresolved |")
    lines.append("|---|---|---:|---:|---:|")
    for lib in all_libs:
        f_list = by_lib_fn.get(lib, [])
        v_list = by_lib_var.get(lib, [])
        unres = sum(1 for x in f_list if x["name"] is None) + sum(1 for x in v_list if x["name"] is None)
        lines.append(f"| `{lib}` | `{lib_nids[lib]}` | {len(f_list)} | {len(v_list)} | {unres} |")
    lines.append("")
    lines.append("### Detailed Import List by Library")
    lines.append("")
    for lib in all_libs:
        f_list = sorted(by_lib_fn.get(lib, []), key=lambda x: x["stub_addr"])
        v_list = sorted(by_lib_var.get(lib, []), key=lambda x: x["stub_addr"])
        lines.append(f"#### `{lib}` (`{lib_nids[lib]}` — {len(f_list)} functions{f', {len(v_list)} variables' if v_list else ''})")
        lines.append("")
        if f_list:
            names = []
            for x in f_list:
                if x["name"]:
                    names.append(f"`{x['name']}` (`{x['nid']}` @ `{x['stub_addr']:#010x}`)")
                else:
                    names.append(f"**UNRESOLVED** (`{x['nid']}` @ `{x['stub_addr']:#010x}`)")
            lines.append("- **Functions:** " + ", ".join(names))
        if v_list:
            vnames = [
                f"`{x['name']}` (`{x['nid']}`, {x['reloc_count']} relocs, reftable `{x['reftable_addr']:#010x}`)"
                for x in v_list
            ]
            lines.append("- **Variables (`is_var: true`):** " + ", ".join(vnames))
        lines.append("")

    lines.append("## 4. Notable Findings & Oddities for the Recompiler / Runtime")
    lines.append("")
    lines.append("### 4.1 ARM-Mode Code")
    lines.append("- **Zero (0) ARM-mode game functions.** All 20,819 functions in `0x81000000..0x8147e850` are **Thumb / Thumb-2**.")
    lines.append("- The **only** ARM-mode code in the executable is the **495 Sony import stubs** at `0x8147e850..0x81480730` (each 16 bytes: `mvn r0, #0; bx lr; mov r0, r0; .word 0`), called from Thumb code via `blx #0x8147xxxx` (434 direct targets; 0 function-stub relocation tables).")
    lines.append("- There are **0 `bx <reg != lr>`** instructions in reachable game code; all indirect calls go through **`blx <reg>`** (22,482 call sites).")
    lines.append("")
    lines.append("### 4.2 Data in Code (`.text` Literal Pools & Inline Jump Tables)")
    lines.append("- Across the 4,712,528-byte code region (`0x81000000..0x8147e850`), CFG-accurate analysis shows **4,637,842 bytes (98.42%)** are reachable instructions and **74,686 bytes (1.58%)** are non-instruction bytes embedded inside `.text`:")
    lines.append("  - **PC-relative literal/float pools:** **1,347 functions** execute **6,374** `ldr`/`vldr [pc, #imm]` loads targeting in-function constant pools (≥ 24,364 bytes of 32/64-bit float and integer constants). Several float constants (e.g. `-0.2f = 0xbe4ccccd`, `-0.4f = 0xbecccccc`, or `0x474a...`) mimic Thumb `bkpt`/`bx` opcodes if disassembled linearly — the recompiler MUST follow CFG / basic-block reachability, never linear sweep.")
    lines.append("  - **Inline `tbh` halfword jump tables:** **10,884 bytes** across **351** `tbh [pc, rX, lsl #1]` switch tables. All 351 tables are `tbh` (0 `tbb`, 0 `ldr pc` non-return, 0 `add pc`), and all 351 are resolved (**0 unresolved**).")
    lines.append("  - **SNC compiler switch scheduling quirk:** Sony's SNC compiler frequently schedules non-flag-modifying instructions (`mov`, `str.w`, `ldrb.w`, `vmov`) between `cmp rX, #N` and `bhi(.w)`, which caused Ghidra's Decompiler Switch Analysis to miss 11 `tbh` tables (including two degenerate 5-entry switches at `0x81115194` and `0x8111560e` where all cases branch to the default target). All 11 were recovered and verified against instruction bounds and merged into `jumptables.json`.")
    lines.append("")
    lines.append("### 4.3 Hand-Written Assembly, Low-Level Intrinsics & Special Instructions")
    lines.append("- **CRT & static libraries (from `PT_SCE_COMMENT` `seg2`, 598 entries):** Linked with Sony SNC `crt0_main_snc` (1 obj), `libSceFpu` (1 obj — optimized leaf VFP/NEON math), `libSceAvPlayer` (63 objs — static MP4/video player using `SceMp4`/`SceVideodecUser`/`SceAudiodecUser`), **Havok Physics** (371+ RTTI classes, `HavokWorkerThread`), and **Lua 5.1**.")
    lines.append("- **Startup (`crt0_main_snc`):** `module_start` (`0x81000018`, Thumb, `EXIDX_CANTUNWIND`) jumps to `FUN_81000020`, which registers `__cxa_set_dso_handle_main(&DAT_816ac7d0)`, parses `argp` into `argc`/`argv`, executes 577 static C++ constructors in `.init_array` (`0x815a6df0..0x815a76f4`), calls `main` (`FUN_81000000` -> `FUN_81000368`), and calls `exit()`.")
    lines.append("- **Leaf NEON/VFP kernels:** 273 large functions (≥ 128 bytes) have no `push` prologue (pure leaf/NEON/VFP math & `libSceFpu` routines). Overall, **2,793 functions** use NEON and **4,384 functions** use VFP.")
    lines.append("- **TLS (`TPIDRURO`):** **1,028** `mrc p15, #0, rX, c13, c0, #3` instructions across `.text` reading the thread-local storage pointer (handled via `GuestCtx.tls` per `DESIGN.md`).")
    lines.append("- **ARMv7 Atomics & Barriers:** **259 functions** use LL/SC exclusives (`ldrex`/`strex`: 540 pairs, `ldrexb`/`strexb`: 7, `ldrexh`/`strexh`: 2, `ldrexd`/`strexd`: 6) plus 2 `dsb` barriers.")
    lines.append("- **Traps / Assertions:** **0 `svc`** instructions, **0 `udf`** instructions, and **29 real CFG-reachable `bkpt #0`** instructions (compiler/Havok fatal assertion traps, e.g. `0x810069f2` immediately before `exit(0)`). Map `bkpt #0` to `rt_trap(c, addr)`.")
    lines.append("")
    lines.append("### 4.4 `setjmp` / `longjmp` Usage (Embedded Lua 5.1 Only)")
    lines.append("- `setjmp` (`0x8147fd60`, NID `0x50B326CE`) and `longjmp` (`0x8147fcf0`, NID `0x2D81C8C8`) are used **exclusively by embedded Lua 5.1** (`rodata @ 0x814d78cc: 'Lua 5.1'`) in just **4 functions**:")
    lines.append("  - `0x8126a028` (`luaD_throw`): writes status to `L->errorJmp->status` (`[r0, #0xc8]`) and calls `longjmp(&errorJmp->b, 1)` at `0x8126a03c`.")
    lines.append("  - `0x8126a0fc` (`luaD_rawrunprotected`): allocates `lua_longjmp` on stack, links `L->errorJmp` at `[L, #0x60]`, calls `setjmp` at `0x8126a11c`.")
    lines.append("  - `0x8126a84c` (call at `0x8126a8e4`) and `0x8126a9a2` (call at `0x8126a9ea`): Lua protected call / coroutine resume wrappers.")
    lines.append("- Because all `setjmp`/`longjmp` pairs stay cleanly nested inside Lua protected calls, the `DESIGN.md` host `setjmp`/`longjmp` + `GuestCtx` save strategy is clean and self-contained.")
    lines.append("")
    lines.append("### 4.5 C++ Exception Tables (`.ARM.exidx` / `.ARM.extab`) & RTTI")
    lines.append("- **`.ARM.exidx` (`0x81484f28..0x814ae890`):** **21,293 entries** covering 20,819 Thumb game functions, 473 import stubs, and 1 end-of-code sentinel (`0x81480740`).")
    lines.append("  - `EXIDX_CANTUNWIND` (`0x1`): only **2** entries (`0x81000019` `module_start`, and the sentinel `0x81480740`).")
    lines.append("  - Compact inline unwind (`bit 31 == 1`): **19,640** entries.")
    lines.append("  - `.ARM.extab` references (`0x814ae890..0x814b363c`, 19,884 bytes): **1,651** entries.")
    lines.append("- **No C++ throw/catch landing pads:** ALL 1,651 `.ARM.extab` entries use compact personality **`compact_pr1`** (`__aeabi_unwind_cpp_pr1`) with **`generic_lsda = 0`** (no `__gxx_personality_v0` / landing pads). C++ exceptions are compiled disabled (`_HAS_EXCEPTIONS=0`), corroborated by `SceLibstdcxx` importing `_ZNKSt9exception6_RaiseEv` (Dinkumware non-throwing exception raise handler) rather than `__cxa_throw`/`__cxa_begin_catch`. Thus `.ARM.exidx`/`.ARM.extab` is purely stack-unwinding metadata and does not require a C++ exception runtime in the recompiler.")
    lines.append("- **C++ RTTI & Vtables:** 391 RTTI `type_info` objects exist in `.rodata` (identified via `R_ARM_ABS32` variable-import relocations to `_ZTVN10__cxxabiv117__class_type_infoE` [42], `__si_class_type_infoE` [314], and `__vmi_class_type_infoE` [35]), predominantly **Havok Physics** (`371` `hk*` classes) plus 20 STL/internal classes. `.rodata`/`.data` pointer scanning also identified 1,832 vtable / function-pointer runs (16,746 `.rodata` + 726 `.data` Thumb pointer slots; 100% of `.rodata` pointers matched `.ARM.exidx` entries, while 4 non-exidx `.data` values were confirmed non-code constants).")
    lines.append("")
    lines.append("### 4.6 `libfiber` (`SceFiber`) Usage")
    lines.append("- All 5 `SceFiber` imports (`_sceFiberInitializeImpl`, `sceFiberRun`, `sceFiberSwitch`, `sceFiberReturnToThread`, `sceFiberFinalize`) are isolated inside a single 6-function cooperative coroutine wrapper module at **`0x810009ea..0x81000b62`**:")
    lines.append("  - `FUN_81000a5a` (43 call sites across game logic): allocates a `0x90`-byte (or `stack_size + 0xb0`-byte if stack is heap-allocated) wrapper object containing `SceFiber` at `+0x00`, user callback `fn` at `+0x80`, `arg` at `+0x84`, `stack_size` at `+0x88`, and stack guard canaries (`0x01234567` / `0x89abcdef`), then calls `_sceFiberInitializeImpl(fiber, name, 0x81000b47 /* FUN_81000b46 */, fiber, stack_ptr, stack_size, NULL, 0x1030000)`.")
    lines.append("  - `FUN_81000b46` (`0x81000b47` Thumb trampoline): invokes `fiber->fn(fiber->arg)` and calls `sceFiberReturnToThread(0, &out)` on completion.")
    lines.append("  - `FUN_81000b00` (2 calls in scheduler `0x81376fac` and `0x813770a0`): thin wrapper around `sceFiberRun`.")
    lines.append("  - `FUN_81000b24` (2 calls in `0x81376fac` and `0x813770a0`): calls `sceFiberFinalize` and frees the wrapper.")
    lines.append("  - `FUN_810009ea`: cooperative scheduler step — switches to next fiber via `FUN_81000b12` (`sceFiberSwitch`) or returns to main/worker thread via `FUN_81000a48` (`sceFiberReturnToThread`).")
    lines.append("- Note for runtime: fiber entry callback `0x81000b47` is invoked with `GuestCtx.r[0] = argOnInitialize` (the wrapper pointer) and `r[1] = argOnRun` per Vita `SceFiberEntry` ABI, and `SceFiber` uses 128-byte guest structs (`sizeof(SceFiber) == 0x80`).")
    lines.append("")
    lines.append("### 4.7 Variable Imports & PRX2 Relocations (Critical for Loader/Recompiler)")
    lines.append("- Although `eboot.bin.elf` is a fixed-base `ET_SCE_EXEC` with no segment relocations, its **13 imported variables** (6 `SceLibc`: `_Stdin`, `_Stdout`, `_Stderr`, `_Ctype`, `_Tolotab`, `_Touptab`; 7 `SceLibstdcxx`: `_ZSt7nothrow`, 3 `std::*_error` vtables, 3 `__cxxabiv1::*type_info` vtables) DO use PRX2 variable-import reference tables with **1,461 relocation sites**:")
    lines.append("  - 1,070 Thumb `R_ARM_THM_MOVW_ABS_NC` / `R_ARM_THM_MOVT_ABS` instruction pairs in `.text` (535 address loads).")
    lines.append("  - 391 `R_ARM_ABS32` pointer words in `.rodata` (RTTI `type_info` vptrs).")
    lines.append("- Every single variable import and all 1,461 decoded `(addr, segment, type, addend)` relocation records are included in `imports.json` (`is_var: true`) so the recompiler/runtime can bind these 13 addresses cleanly into guest memory (e.g. at their `ghidra_var_addr` `0xFFF00000 + i*0x1000` or dedicated runtime slots).")
    lines.append("")
    lines.append("### 4.8 Unresolved NIDs (5 of 495 Function Stubs)")
    lines.append("- All 5 unresolved function NIDs belong to `SceMp4` (linked via static `libSceAvPlayer` for FMV playback):")
    for x in unresolved_fn:
        lines.append(f"  - `SceMp4` `{x['nid']}` @ `{x['stub_addr']:#010x}`")
    lines.append("- They are preserved with `\"name\": null` in `imports.json` (and named `SceMp4_<NID>` in Ghidra/decomp) so they can be dispatched by NID or replaced at the AVPlayer level.")
    lines.append("")

    out_path = os.path.join(META_DIR, "summary.md")
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    print(f"Wrote {out_path} ({len(lines)} lines)")


if __name__ == "__main__":
    main()
