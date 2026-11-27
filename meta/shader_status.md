# Shader translator (shadertool) - status

Owner: shader-translator agent. Code: `port/shadertool/` (Python 3.11, no third-party deps). Docs: `shadertool/README.md`.
ABI followed: `port/runtime/gxm/SHADER_ABI.md` (v1). One documented extension (programmable blending, see below).

## Result (all numbers measured on the real game)
- Corpus: **617 unique GXP programs** (505 fragment, 112 vertex), all found in the decrypted `eboot.bin.elf`
  (guest vaddr recorded in `corpus/index.json`). The PSARC `Gravite.psarc` (19,720 files, zlib) was fully extracted in
  memory and scanned: it contains **no** GXP blobs (4 `GXP\0` byte patterns are false positives inside .gfx files).
- **617/617 translate to GLSL 450 -> SPIR-V (Vulkan 1.1, SPIR-V 1.3) and pass `glslang --spirv-val`** (spirv-opt -O).
- Opcode histogram (20,6xx instructions): see README "instruction coverage"; every instruction class that occurs in
  the corpus is implemented (v16nmad/v32nmad/vmad/vmad2/vdp/vcomp/vmov/vpck/vbw/vtst/vtstmsk/vldst(LDR)/smp (+gather4)/
  limm/i32mad/kill/depthf/br/phas/nop/spec/smlsi/smbo). No fallbacks, nothing skipped.
- Cross-check vs Vita3K decode: for all 104 shaders Vita3K logged at runtime (`reverse/shaderlog/.../*.dsm`) the
  register banks/numbers/swizzles/masks of 2,711 instruction instances match Vita3K's disassembly (`cmp_dsm.py`;
  the only diffs are Vita3K's logging of LDR/SMP/IMAD2 dest masks).
- Not verified by execution (no GPU differential test yet): numerical equivalence on real hardware.

## Resume / commands
```
cd shadertool
python scan.py <Gravite.psarc> <eboot.bin.elf>    # collect GXP blobs -> corpus/ + corpus/index.json
python build_all.py                               # translate + glslang -O + --spirv-val -> out/<fnv>.spv/.json/manifest.json
python cmp_dsm.py                                 # operand-level comparison with Vita3K .dsm logs (reference only)
python lint_rbw.py                                # read-before-write lint over all translated programs
```
glslang: `port/third_party/glslang/bin/glslang.exe` (KhronosGroup main-tot 16.6.0 prebuilt). Output hash =
FNV-1a-64 of bytes [0, header.size) as required by SHADER_ABI.md section 1.

## ABI extension needed from runtime/gxm (programmable blending)
327 of the 505 fragment programs (flag FRAGCOLOR_USED and read the O register before writing it) implement blending in
the shader: they need the destination colour. These modules declare
`layout(input_attachment_index = 0, set = 1, binding = 32) uniform subpassInput fb_in;` (JSON `"fb_fetch": true`).
The runtime must bind the colour attachment as an input attachment at set 1 / binding 32 for those pipelines (same
subpass, needs VK_EXT_rasterization_order_attachment_access or a self-dependency barrier) and disable fixed-function
blending for them.

## Update (ABI final)
SHADER_ABI.md (final, 12:27) re-checked: hash FNV-1a64, set0 ring + push-constant slots, set1 samplers (frag 0..15 / vert 16..31),
location rank, COLOR0/COLOR1/FOG/TEXCOORDn=0/1/2/3+n, zv depth transform in gl_Position: all implemented as specified.
Rebuilt: 617/617 .spv + .json in shadertool/out. Only open item: the programmable-blend extension (fb_in at set 1 / binding 32,
327 fragment programs) is not yet in the runtime. After real runs, compare `<data_root>/missing_shaders.txt` against out/manifest.json.
