# shadertool - offline GXP (PowerVR SGX543 USSE) -> SPIR-V translator

Nothing is compiled at runtime. Every shader the game ships is translated offline to Vulkan SPIR-V, and the runtime
(`runtime/gxm`) just loads `out/<hash>.spv`. Python 3.11, no dependencies. Vita3K (https://github.com/Vita3K/Vita3K, GPL-2.0-or-later) was used as a reference for the GXP format /
USSE ISA, and some of its data is incorporated: the USSE bit patterns and field names (`usse_isa.py`), the constant tables
(`consts.py`, credit to motoharu) and the GXP header field names (`gxp.py`). These files carry Vita3K attribution; the
rest is original code. See `THIRD_PARTY_NOTICES.md`.
Game-derived data (`corpus/`, `out/`) is git-ignored and must never be committed.

```
python scan.py  <Gravite.psarc> <eboot.bin.elf>   # 1. collect GXP blobs      -> corpus/<hash>.gxp, corpus/index.json
python build_all.py [--no-opt]                    # 2. translate + validate   -> out/<hash>.spv, out/<hash>.json, out/manifest.json
python cmp_dsm.py                                 # optional: operand-level check against Vita3K .dsm logs
python lint_rbw.py                                # optional: read-before-write lint over all programs
python psarc.py list|extract <archive> [dir]      # PSARC extractor (zlib/stored blocks), tools only
```
SPIR-V is produced by Khronos glslang (prebuilt `port/third_party/glslang/bin/glslang.exe`, `-V --target-env vulkan1.1
-O --spirv-val`), so every module is validated with SPIRV-Tools and optimised with spirv-opt. Re-running is
deterministic (same input -> same bytes); a full run takes ~30 s.

## 1. Corpus (step 1)
* `Gravite.psarc` (PSARC v1.4, zlib, 65536-byte blocks, 19,720 files, 1.47 GB) is read by `psarc.py`; every member is
  decompressed in memory and scanned. It contains **no** GXP programs (only 4 stray `GXP\0` byte patterns inside `.gfx`
  files, rejected by the header sanity check).
* The decrypted `eboot.bin.elf` contains **617 unique GXP programs** (505 fragment, 112 vertex), one blob per program in the
  read-only data segment (guest vaddr listed in `corpus/index.json`, e.g. `0x81529210`). These are the complete shader
  set: the 104 programs Vita3K logged while running the game (`reverse/shaderlog`) are all byte-identical members.
* `corpus/index.json`: per program `hash, stage, size, ver, n_instr, sec_instr, params, flags, pa, sa, temp, phases,
  sources (file@offset), vaddrs`. Identity/hash = **FNV-1a 64 over bytes [0, header.size)** (SHADER_ABI.md section 1).

## 2. GXP parsing (`gxp.py`)
Header (`SceGxmProgram`, little endian, offset fields are relative to themselves): flags (fragment, discard, depth,
native colour, frag-colour, index/instance used), PA/SA/temp register counts, primary program (`n` 64-bit words) and
secondary program, parameter table (attributes, uniforms, samplers, uniform-buffer params with names, types,
component counts, containers, resource index), containers (`container -> SA base, size`; 0..14 = uniform buffer
index, 14 = default buffer, 16 = literals, 19 = data), literals (SA offset -> raw 32-bit pattern), uniform-buffer
memory infos (`reside_buffer, SA register holding the base address, base value`), dependent samplers (texture state
SA registers), literal-buffer data, vertex-output masks (`vo1/vo2/texcoord format`), fragment output type/count and
the per-varying fragment input descriptors (`attribute_info, resource_index, size, component_info`).

## 3. USSE -> GLSL (`usse_isa.py`, `usse.py`, `translate.py`, `handlers*.py`, `program.py`)
`usse_isa.py` holds the 35 instruction encodings (bit strings) and decodes a 64-bit word into named fields.
Register model: every register bank (T temp, P primary attribute, O output, S secondary attribute) is an array of 32-bit
words, emitted as scalar `uint` locals (`T12`, `P0`, `O3`, `S40`; FPINTERNAL = `I<n>` words, vec4 per internal register).
F32 = float bits; F16 values are packed in pairs (`unpackHalf2x16/packHalf2x16`, low half = even component); U8/S8/U16/S16
are packed little-endian and read with `bitfieldExtract`; C10 (3x10 bit) supported in load/store. Operand modifiers
(neg/abs), swizzles incl. constants (0, 1, 2, 0.5), write masks, partial-word writes (read-modify-write of the
untouched half), instruction repeat (`SMLSI`/`SMBO` tables, external/internal/both/slmsi modes), instruction predicates
(P0..P3, !P0, !P1; PN never occurs) and forward branches (`BR`: executed through "skip flags", no gotos; no backward
branches exist in the corpus) are all handled in the generated code. The secondary (sample-rate) program is emitted
before the primary one and works on SA registers.

Instruction coverage (21,107 instructions in the corpus; **100 % translated, nothing skipped or approximated by a
no-op except PHAS/NOP/SPEC scheduling hints**):

| instruction | count | | instruction | count |
|---|---|---|---|---|
| V16NMAD (f16 mul/add/min/max/dp) | 5471 | | VBW (OR with immediate/register) | 714 |
| VPCK (pack/convert F32/F16/U8/S16/C10) | 2857 | | VLDST (LDR, uniform-buffer memory) | 454 |
| VMAD2 (f32/f16) | 2379 | | VTST (CMP -> predicate) | 245 |
| VMAD (3/4-component, GPI) | 1887 | | SMP (2D, gather4(+uv), lod modes) | 241 |
| VCOMP (rcp/rsq/log2/exp2) | 1314 | | I32MAD (IMAD) | 180 |
| VMOV / VMOVC | 1255 | | KILL / VTSTMSK / BR / SMLSI | 50 / 48 / 44 / 5 |
| V32NMAD (f32 mul/add/min/max/dp) | 1181 | | PHAS / SPEC / NOP | 828 / 780 / 330 |
| VDP (3/4-component) | 844 | | | |

Float semantics follow the hardware model used by public SGX543 documentation: FMA is `fma()`, F16 arithmetic is done in
fp32 and rounded to half on store, rcp = `1/x`, rsq = `inversesqrt`, log/exp are base 2 (`exp2(NaN)=1`).

## 4. Binding ABI implemented (see `runtime/gxm/SHADER_ABI.md`, v1 - authoritative)
* One SPIR-V module per GXP, entry `main`, Vulkan 1.1 / SPIR-V 1.3. Vertex and fragment modules are independent.
* `set 0 / binding 0`: `readonly buffer GxmRing { uvec4 ring[]; }`; push constants `GxmPC { uint ub_base[16]; vec4 fb; vec4 zv; }`.
  GXM uniform buffer `i` -> slot `i` (0..6) and the default buffer (14) -> slot 7; fragment slots are `ub_base[8..15]`.
  A container (SA-register-loaded buffer) is copied into S registers by the prologue
  (`S[base+k] = ring[ub_base[slot] + k/4][k%4]`); buffers read through `LDR` (skinning matrices, ...) are read with
  addresses of the form `(slot << 28) + byte_offset`, resolved through `ub_base` (the shader initialises the base-address SA
  registers itself). GXM buffers 7..13 are rejected (none used).
* `set 1`: combined image samplers, fragment unit `U` at binding `U`, vertex texture unit `U` at binding `16 + U`
  (`sampler2D`, or `samplerCube` for cube samplers). Gather4 is `textureGather`.
* Vertex inputs: `location` = rank among attribute params by ascending `resource_index` (array elements take consecutive
  locations); GLSL type = `float/vecN` for F32/F16, `uint/uvecN` for U32/U16/U8, `int/ivecN` for S32/S16/S8, `N` = component
  count (JSON `attributes[].glsl_type`). The prologue packs the values into the PA registers exactly like the hardware
  would receive them (F16 pairs via `packHalf2x16`, 16/8-bit integers bit-packed).
* Vertex outputs: `COLOR0=loc 0, COLOR1=1, FOG=2, TEXCOORDn=3+n`, all `vec4` (read from the O registers in hardware order:
  position(4), colour0(4), colour1(4), fog(2), texcoords (2/+z/+w each), point size); `gl_Position` gets the depth
  viewport transform `z' = (pc.zv.x + pc.zv.y * z/w) * w`; no Y flip. COLOR outputs are clamped to [0,1].
* Fragment inputs: same locations (declared only when read); `outColor` = `location 0 vec4` (PA0 / O0 converted from the
  program's output format to float; blending/format conversion is the runtime's job); `gl_FragCoord` is scaled by `pc.fb.y`
  for the position input; `discard` for KILL.
* Reflection `out/<hash>.json` (superset of ABI section 7): `hash, stage (vertex|fragment), entry, attributes[], samplers[]
  (unit, dim, binding, name), uniform_buffers[] (index = GXM buffer index, words, slot, memory_read, is_default),
  varyings_out[] / varyings_in[] (name, location, components), fb_fetch, discard, depth_write, uses_fragpos, flags,
  pa_regs, sa_regs, params[] (every GXP parameter incl. container/resource_index), containers, spirv_file, spirv_sha1`.

### ABI extension: programmable blending (framebuffer fetch)
327 of 505 fragment programs read the O register before writing it (GXP flag FRAGCOLOR_USED): they blend in the shader and
need the destination colour. Their module declares
`layout(input_attachment_index = 0, set = 1, binding = 32) uniform subpassInput fb_in;` (JSON `"fb_fetch": true`) and the
prologue converts `subpassLoad(fb_in)` into the O registers using the program's output format. The runtime must bind
the current colour attachment as an input attachment at `set 1 / binding 32` for those pipelines (same subpass;
VK_EXT_rasterization_order_attachment_access or a self-dependency + barrier) and turn fixed-function blending off.
Programs with `fb_fetch: false` are plain.

## 5. Cache format
`out/` (all keyed by the 16-hex-digit FNV hash):

| file | content |
|---|---|
| `<hash>.spv` | SPIR-V binary (little endian words), validated, spirv-opt -O |
| `<hash>.json` | reflection (above), `format_version` = 1 |
| `manifest.json` | `{format_version, count, translated, shaders:[{hash, stage, size, n_instr, vaddrs, sources, ok, spirv_size, error?}]}` |
| `glsl/<hash>.{vert,frag}.glsl` | generated GLSL (debug aid; not needed at runtime) |

`corpus/<hash>.gxp` are the extracted blobs (needed only to rebuild).

## 6. Validation & known limits
* 617/617 translate; 617/617 pass `--spirv-val`; `lint_rbw.py`: no program reads a T/I register before writing it.
* `cmp_dsm.py`: operand banks/numbers/swizzles/masks of 2,711 instruction instances in the 104 Vita3K-logged programs agree
  with Vita3K's own disassembly.
* Not executed on a GPU in this environment (no differential rendering test yet). Behaviour that depends on hardware
  details and follows Vita3K's reverse-engineered conventions: gather4 destination layout when the sampler has 1
  component (taken from the sampler parameter's component count), F16 rounding, `round()` ties in float->int
  conversion, texture result width = sampler component count, secondary-program/PHAS ordering.
* Unsupported (and absent from the game): indexed register banks, PN predicate, backward branches, clip distances, GXM
  uniform buffers 7..13, SMP info mode (sb_mode 2), STR, C10 vertex attributes, depth-feedback (DEPTHF is implemented
  but unused).
