"""LDR/STR (memory) and SMP (texture sample) handlers."""
import struct
from usse import *


def install2(T):
    from translate import Unsupported, gtype, kind_of

    TYPES_LDST = [F32, I16, I8, None]

    def i_vldst(self, f):
        sec = self.second
        op1 = f['op1']
        if op1 == 2: raise Unsupported('STR')
        if op1 != 1: raise Unsupported('vldst op')
        dt = TYPES_LDST[f['data_type']]
        if dt is None: raise Unsupported('ldst data type')
        count = f['mask_count'] + 1
        s0 = dec_src0(f['src0_n'], f['src0_bank'], f['src0_bank_ext'], False, 7, sec)
        s1 = dec_src12(f['src1_n'], f['src1_bank'], f['src1_bank_ext'], False, 7, sec, index=1)
        s2 = dec_src12(f['src2_n'], f['src2_bank'], f['src2_bank_ext'], False, 7, sec, index=2)
        s0.type = s1.type = s2.type = I32
        dest = Op(3)
        if sec: dest.bank = SECATTR
        else: dest.bank = PRIMATTR if f['dest_bank_primattr'] else TEMP
        dest.num = f['dest_n']
        dest.type = F32
        if s1.bank == IMMEDIATE:
            s1.num *= SIZE[dt]
        g = self.g
        # literal buffer read
        lit_sa = self.buf_sa.get(16)
        if s0.bank == SECATTR and lit_sa is not None and s0.num == lit_sa[0]:
            if count > 1: raise Unsupported('literal buffer repeat')
            if s1.bank != IMMEDIATE or s2.bank != IMMEDIATE: raise Unsupported('non-imm literal read')
            off = lit_sa[1] + s1.num + s2.num
            data = g.literal_data
            if off + 4 > len(data): raise Unsupported(f'literal OOR {off}')
            v = struct.unpack_from('<f', data, off)[0]
            raw = struct.unpack_from('<I', data, off)[0]
            self.store(dest, (f'uintBitsToFloat({raw}u)', 'f', 1), 1)
            return
        for b in (15, 18):
            if b in self.buf_sa and s0.bank == SECATTR and s0.num == self.buf_sa[b][0]:
                raise Unsupported(f'buffer type {b}')
        a0 = self.load(s0, 1)
        a1 = self.load(s1, 1)
        a = a1[0]
        if s1.bank != IMMEDIATE:
            a = f'({a} - 65536)'
        if not f['moe_expand']:
            a = f'({a} + 4)'
        a2 = self.load(s2, 1)
        a = f'({a} + {a2[0]})'
        base = self.tmp('i', 1, f'{a0[0]} + {a}')
        self.need.add('ubload')
        for j in range(count):
            d = dest.copy(); d.num = dest.num + j
            e = f'ubload({base} + {4 * j})'
            self.store(d, (f'uintBitsToFloat({e})', 'f', 1), 1)

    T.i_vldst = i_vldst

    # ------------------------------------------------------------ SMP
    def i_smp(self, f):
        sec = self.second
        s0 = dec_src0(f['src0_n'], f['src0_bank'], f['src0_ext'], True, 8, sec)
        s0.type = F32 if f['src0_type'] == 0 else (F16 if f['src0_type'] == 1 else C10)
        s1 = dec_src12(f['src1_n'], f['src1_bank'], f['src1_ext'], True, 8, sec, index=1)
        samp = self.dep_sampler.get(s1.num)
        if samp is None: raise Unsupported(f'smp sampler sa{s1.num} unknown')
        unit, is_cube = samp
        fconv = f['fconv_type']
        dest = Op(3)
        dest.bank = PRIMATTR if f['dest_use_pa'] else TEMP
        if f['dest_use_pa'] and sec: dest.bank = SECATTR
        dest.num = f['dest_n']
        dest.type = {0: U8, 1: U8, 2: F16, 3: F32}[fconv]
        dim = f['dim'] + 1
        cmask = {1: 1, 2: 3, 3: 7}[dim]
        sb = f['sb_mode']
        if sb == 2: raise Unsupported('smp info mode')
        coords = self.load(s0, cmask)
        lod = f['lod_mode']
        extra = None
        if lod != 0:
            s2 = dec_src12(f['src2_n'], f['src2_bank'], f['src2_ext'], True, 8, sec, index=2)
            s2.type = s0.type
            if lod in (1, 2): extra = [self.load(s2, 1)]
            else:
                if dim == 2: extra = [self.load(s2, 3), self.load(s2, 12)]
                elif dim == 3: extra = [self.load(s2, 7), self.load(s2, 7, 1)]
                else: raise Unsupported('grad dim1')
        self.sampler_uses[unit] = is_cube
        sname = f'tex{unit}'
        if is_cube:
            if dim != 3: raise Unsupported('cube dim')
            c = coords[0]
        elif dim == 1:
            c = f'vec2({coords[0]}, 0.0)'
        else:
            c = coords[0]
        ncomp = self.samp_ncomp.get(unit, 4)
        if sb in (1, 3):
            if is_cube or dim != 2 or lod != 0: raise Unsupported('gather variant')
            cv = self.tmp('f', 2, c)
            g4 = [self.tmp('f', 4, f'textureGather({sname}, {cv}, {ci})') for ci in range(ncomp)]
            d = dest.copy()
            sz = SIZE[d.type]
            if ncomp == 1:
                self.store(d, (g4[0], 'f', 4), 15); d.num += sz
            else:
                alone = [f'{g4[ci]}.{"xyzw"[px]}' for px in range(4) for ci in range(ncomp)]
                for idx in range(0, len(alone), 4):
                    self.store(d, self.vec('f', alone[idx:idx + 4]), 15); d.num += sz
            if sb == 3:
                lodv = self.tmp('f', 1, f'textureQueryLod({sname}, {cv}).x')
                sizev = self.tmp('f', 2, f'vec2(textureSize({sname}, int({lodv})))')
                uv = self.tmp('f', 2, f'fract({cv} * {sizev} - 0.5)')
                u, v = f'{uv}.x', f'{uv}.y'
                c1 = self.tmp('f', 2, f'vec2(1.0 - {u}, {u}) * {v}')
                c2 = self.tmp('f', 2, f'vec2(1.0 - {u}, {u}) * (1.0 - {v})')
                d.type = F16
                self.store(d, (f'vec4({c2}.x, {c2}.y, {c1}.y, {c1}.x)', 'f', 4), 15)
            return
        if lod == 0: e = f'texture({sname}, {c})'
        elif lod == 1: e = f'texture({sname}, {c}, {extra[0][0]})'
        elif lod == 2: e = f'textureLod({sname}, {c}, {extra[0][0]})'
        else: e = f'textureGrad({sname}, {c}, {extra[0][0]}, {extra[1][0]})'
        tv = self.tmp('f', 4, e)
        val = (tv, 'f', 4)
        if dest.type == U8:
            val = self.to_int_norm(val, U8, True)
        self.smp_log.append((fconv, f['mask_count'], dim, lod, f['minpack'], f['dest_use_pa'], ncomp))
        self.store(dest, val, (1 << ncomp) - 1)

    T.i_smp = i_smp
