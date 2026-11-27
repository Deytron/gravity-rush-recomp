# Requests to the recompiler (from runtime core)

## 1. setjmp: emit `RT_GUEST_SETJMP(c)` instead of `rt_import(c, 0x50b326ceu)`  (DONE: translate.py call_target; macro also defined in guest.h under #ifndef RT_GUEST_SETJMP)
The game imports SceLibc `setjmp` (NID 0x50B326CE, stub 0x8147fd60) and `longjmp` (0x2D81C8C8); libc is
native in our runtime. A working longjmp needs a host `__builtin_setjmp` executed *in the generated
function's own frame*, so a plain `rt_import` cannot implement setjmp.

Please emit, at every direct call of the setjmp import (currently 3 sites in gen_005.c, e.g. the one after
`lr = 0x8126a121u;`):

```c
    SPILL_ALL();
    RT_GUEST_SETJMP(c);          /* was: rt_import(c, 0x50b326ceu); */
    RELOAD_ALL();
```

`RT_GUEST_SETJMP` is defined in `runtime/core/rt_setjmp.h` (include it from gen.h, or copy the 5-line
macro into guest.h — it only needs `intptr_t *rt_setjmp_slot(struct GuestCtx *c);`). After a longjmp the
macro "returns" again with all guest registers restored in `c` and `c->r[0]` = longjmp value, so the normal
`RELOAD_ALL()` afterwards is all that is needed. longjmp itself stays `rt_import(c, 0x2d81c8c8u)`.
If setjmp is reached through rt_call (function pointer to the stub) it falls back to a save-only setjmp and
a later longjmp is a fatal error with a clear log line.

## 2. Game-shipped modules: NOT needed  (INFO)
libc.suprx (SceLibc/SceLibm/SceLibstdcxx) and libfios2.suprx (SceFios2) are implemented natively by the
runtime; libult.suprx (SceUlt) is not imported by the eboot. No `--module <elf> --base <addr>` support is
required. (SCE relocation format is documented in runtime/core/loader.c should that ever change.)

## 3. Var imports need no recompiler work  (INFO)
All references to imported variables (`_Ctype`, `_Stdout`, C++ vtables ...) in the eboot use unique
placeholder addresses 0x81482118..0x8148214b, including movw/movt pairs in code. The runtime keeps those
placeholders as the variables' addresses (writes pointer values there at load), so the immediates the
recompiler sees in the file are already correct.

## 4. Missing functions
The runtime appends every rt_call target not found in g_func_table to `port/meta/missing_functions.txt`
(`0xADDR thumb|arm`, deduplicated).

## 5. Possible codegen issue: Lua error "table expected, got nil" -> guest exit(1)  (FIXED in recomp, see below)
**Root cause (recompiler bug):** f_parser (FUN_8126ab64) does `r2 = luaY_parser; if (c == 0x1b) r2 = luaU_undump;
r12 = r2; blx r12`. The CFG builder's movw/movt constant tracker did not reset at the join label 0x8126ab9c, so
the `blx r12` was turned into a *direct* call to luaU_undump for every chunk -> every source chunk (e.g. the
`___locator = dofile(...)` string) failed with "bad header in precompiled chunk", dofile returned nil.
Fix: cfg.py `_validate_consts` re-runs constant tracking with the final label set and drops any
const-resolved blx/bx that crosses a join point (they become rt_call). Also fixed in runtime/core/libc.c:
libm/atof/_Stod now use the hard-float ABI (args s0/s1 or d0/d1, result s0/d0; ldexp/frexp/modf int/ptr arg in r0).
Result: pc_kit01.lua now loads, no guest exit; a 150 s run reaches UI asset loading (gcd/mapicon*.gxt,
FontTexture fibers at ~59 s); log goes quiet after ~59 s; one `gheap mspace: out of memory (size 312 align 256)` warning.

Boot reaches ~24-31 s of game time (title -> warning screen -> opening demo scripts), then thread
'BackgroundFiber' raises a Lua error `bad argument #N to '<fn>' (table expected, got nil)`. It is caught
(longjmp from lr 0x8126a041), then the game calls exit(1) (lr 0x8126a0f5). At that point the guest stack still
holds the string `___locator = dofile("/Game/Param/Locator/pc_kit01.lua")` (sprintf at lr 0x811949b9, format
0x814ca4b4). But no game dofile/bsearch/fios activity for pc_kit01.lua follows: the last script loaded before it is
lua/Game/Param/YureMono/Ym_Kit01.lua via FUN_8114c3a2. The runtime side (fios, libc string, bsearch, setjmp) looks
right so far. The Lua VM (lvm/ltable, heavy on VFP double math and NEON copies) is a candidate for wrong
codegen. Useful check: difftest the functions on the error path (FUN_8126a028, FUN_81269c44, FUN_81267c3a,
FUN_81267e7e, FUN_8126c81a, FUN_8126ca64, FUN_81269af8) and the Lua VM main loop. Repro:
`build/grport.exe`; runtime.log ends with a "context dump" that has the guest stack and strings.
