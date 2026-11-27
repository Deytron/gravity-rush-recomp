# VFP/NEON status (ops_fp.py + runtime/guest_fp.h)

State: READY. ops_fp.emit handles every VFP/NEON form in meta/fp_inventory.md that is real code; recompiler can regenerate gen/ now
(gen.h already defines GUEST_HAVE_FP; guest.h includes guest_fp.h). Integration checked on 0x81007d6a (vpush/vmov/vcmp/vmrs/vmul/vcvt/vldr).

## Tests (bit exact vs unicorn, Thumb encodings from the eboot)
- `python recomp/test/fp/fptest.py --iters 150 --per-form 8 --seed 7` : 302 forms, 214050/214050 cases pass (random state incl. NaN/inf/denormals/FZ/DN).
- Unsupported (junk from data islands, not real code): fstmiax, vcvt.*.f16 fixed, *.f16 arithmetic, vsdot/vudot, vtbl with bogus regs, vldmdb {s1..s31}, vst4 with pc base.
- Synthetic sweep: `python recomp/test/fp/synth.py 150000 2` then `python recomp/test/fp/fptest.py --synth synth.json --iters 25` (coverage gaps listed by synth.py:
  double/16-bit fixed vcvt, vrecpe/vrsqrte.u32, vld3/4 with regs >d31, vzip d,d same reg, f16/dot). Result of that sweep: see bottom.
- Regenerate header from parts: `python recomp/test/fp/build_header.py` (parts/00_base, 10/11 int ops (LLM-drafted, fixed vext_q), 20_float, 30_vfp).

## Deviations (ponytail)
- No cumulative exception flags (IXC etc) and no NEON QC. FPSCR.RMode honoured only by vcvtr; VFP arithmetic is always round-to-nearest.
- Alignment hints ignored. Host must not run with FTZ/DAZ set. vrecps/vrsqrts non-fused (A9), match unicorn.
- NEON: FZ+DN always; VFP: FPSCR.FZ/DN. vmrs/vmsr supports FPSCR (+const FPSID/MVFR0/1/FPEXC).


## Results
- Real eboot encodings: 302 forms, 214050/214050 bit-exact vs unicorn (before the final vld/vst guards; re-run 8 iters x 4/form passes).
- Synthetic sweep (random valid Thumb VFP/NEON, 1357 forms, 76390 cases): 100% pass (fixed: vld2/vst2 4-reg type, out-of-range d-reg guards, vext Q).
- Remaining unsupported = UNPREDICTABLE register wraps, f16/dot-product (ARMv8), double/16-bit fixed vcvt, vrecpe/vrsqrte.u32.
- fptest needs mingw dll dir (handled via os.add_dll_directory).
