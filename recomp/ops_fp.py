"""ops_fp.py -- ARMv7 VFP / NEON -> C emission plugin for the static recompiler.

Contract (recomp/README.md): emit(insn, em) -> list[str] | None.  The core wraps conditions / IT.
We decode the raw instruction bits ourselves (capstone is only used for bytes/address), normalise the
Thumb-2 encoding to its ARM twin, and emit calls to the inline helpers in runtime/guest_fp.h.
VFP registers live in c->vfp (s[] u32, d[] u64).  See port/meta/fp_status.md.
"""

class _Unsup(Exception):
    pass


def _bits(w, hi, lo):
    return (w >> lo) & ((1 << (hi - lo + 1)) - 1)


def _b(w, i):
    return (w >> i) & 1


def D(n):
    return 'c->vfp.d[%d]' % n


def S(n):
    return 'c->vfp.s[%d]' % n


FZ = 'FPZ(c)'
DN = 'FPD(c)'


def _word(insn, em):
    b = bytes(insn.bytes)
    if len(b) != 4:
        return None
    if em.thumb:
        w = ((b[0] | b[1] << 8) << 16) | (b[2] | b[3] << 8)
        t = w >> 24
        if t in (0xEF, 0xFF):
            return 0xF2000000 | ((t & 0x10) << 20) | (w & 0xFFFFFF)
        if t == 0xF9:
            return 0xF4000000 | (w & 0xFFFFFF)
        if t in (0xEC, 0xED, 0xEE):
            return 0xE0000000 | (w & 0x0FFFFFFF)
        return None
    w = b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24
    if (w >> 28) != 0xF:
        w = 0xE0000000 | (w & 0x0FFFFFFF)
    return w


def _reg(em, n):
    if n == 15:
        raise _Unsup()
    return em.reg(n)


# ---------------------------------------------------------------------------------------------------
# VFP
# ---------------------------------------------------------------------------------------------------
def _vfp_expand_imm(imm8, dbl):
    s = imm8 >> 7
    b6 = (imm8 >> 6) & 1
    if dbl:
        e = ((1 - b6) << 10) | ((0xff if b6 else 0) << 2) | ((imm8 >> 4) & 3)
        return (s << 63) | (e << 52) | ((imm8 & 15) << 48)
    e = ((1 - b6) << 7) | ((0x1f if b6 else 0) << 2) | ((imm8 >> 4) & 3)
    return (s << 31) | (e << 23) | ((imm8 & 15) << 19)


def _vfp_dp(w, em):
    if _bits(w, 11, 9) != 5:
        raise _Unsup()
    sz = _b(w, 8)
    Dd, Vn, Vd, N, M, Vm = _b(w, 22), _bits(w, 19, 16), _bits(w, 15, 12), _b(w, 7), _b(w, 5), _bits(w, 3, 0)
    op = _b(w, 6)
    if sz:
        d, n, m = Dd << 4 | Vd, N << 4 | Vn, M << 4 | Vm
    else:
        d, n, m = Vd << 1 | Dd, Vn << 1 | N, Vm << 1 | M
    R = D if sz else S
    f = 'fp64_' if sz else 'fp32_'
    z = ', %s, %s' % (FZ, DN)
    sel = (_b(w, 23) << 2) | (_b(w, 21) << 1) | _b(w, 20)

    def prod():
        return '%smul(%s, %s%s)' % (f, R(n), R(m), z)

    if sel == 0:     # vmla / vmls
        p = prod() if not op else '%sneg(%s)' % (f, prod())
        return ['%s = %sadd(%s, %s%s);' % (R(d), f, R(d), p, z)]
    if sel == 1:     # vnmls (op=0) / vnmla (op=1)
        p = prod() if not op else '%sneg(%s)' % (f, prod())
        return ['%s = %sadd(%sneg(%s), %s%s);' % (R(d), f, f, R(d), p, z)]
    if sel == 2:     # vmul / vnmul
        return ['%s = %s%s;' % (R(d), f + 'neg(' if op else '', prod() + (')' if op else ''))]
    if sel == 3:     # vadd / vsub
        return ['%s = %s%s(%s, %s%s);' % (R(d), f, 'sub' if op else 'add', R(n), R(m), z)]
    if sel == 4:
        if op:
            raise _Unsup()
        return ['%s = %sdiv(%s, %s%s);' % (R(d), f, R(n), R(m), z)]
    if sel in (5, 6):  # vfnms/vfnma, vfma/vfms
        if sel == 6:
            nn = '%sneg(%s)' % (f, R(n)) if op else R(n)
            return ['%s = %sfma(%s, %s, %s%s);' % (R(d), f, nn, R(m), R(d), z)]
        nn = '%sneg(%s)' % (f, R(n)) if op else R(n)
        return ['%s = %sfma(%s, %s, %sneg(%s)%s);' % (R(d), f, nn, R(m), f, R(d), z)]
    # sel == 7
    opc2 = Vn
    opc3 = N << 1 | op
    if opc3 == 0:
        if M:
            raise _Unsup()
        imm8 = (Vn << 4) | Vm
        v = _vfp_expand_imm(imm8, sz)
        return ['%s = %s;' % (R(d), ('UINT64_C(0x%x)' % v) if sz else '0x%xu' % v)]
    if opc3 == 0 and False:
        pass
    if opc2 == 0 and opc3 == 1:
        return ['%s = %s;' % (R(d), R(m))]
    if opc2 == 0 and opc3 == 3:
        return ['%s = %sabs(%s);' % (R(d), f, R(m))]
    if opc2 == 1 and opc3 == 1:
        return ['%s = %sneg(%s);' % (R(d), f, R(m))]
    if opc2 == 1 and opc3 == 3:
        return ['%s = %ssqrt(%s%s);' % (R(d), f, R(m), z)]
    if (opc2 >> 1) == 1 and not sz and (opc3 & 1):      # vcvtb / vcvtt
        T = N
        dn = Vd << 1 | Dd
        sm = Vm << 1 | M
        if opc2 & 1:    # f32 -> f16 into half of Sd
            sh = 16 if T else 0
            keep = '0x0000ffffu' if T else '0xffff0000u'
            return ['%s = (%s & %s) | (fp_f32_to_f16(%s, %s) << %d);' % (S(dn), S(dn), keep, S(sm), DN, sh)]
        sh = 16 if T else 0
        return ['%s = fp_f16_to_f32((%s >> %d) & 0xffffu, %s);' % (S(dn), S(sm), sh, DN)]
    if opc2 in (4, 5) and (opc3 & 1):                   # vcmp / vcmpe
        if opc2 == 5:
            if Vm or M:
                raise _Unsup()
            rhs = 'UINT64_C(0)' if sz else '0u'
        else:
            rhs = R(m)
        return ['fp_set_flags(c, %scmp(%s, %s, %s));' % (f, R(d), rhs, FZ)]
    if opc2 == 7 and opc3 == 3:                         # vcvt f64<->f32
        if sz:
            return ['%s = fp_f64_to_f32(%s, %s, %s);' % (S(Vd << 1 | Dd), D(M << 4 | Vm), FZ, DN)]
        return ['%s = fp_f32_to_f64(%s, %s, %s);' % (D(Dd << 4 | Vd), S(Vm << 1 | M), FZ, DN)]
    if opc2 == 8 and (opc3 & 1):                        # int -> float
        sm = Vm << 1 | M
        sgn = 's32' if N else 'u32'
        if sz:
            return ['%s = fp64_from_%s(%s);' % (D(Dd << 4 | Vd), sgn, S(sm))]
        return ['%s = fp32_from_%s(%s);' % (S(Vd << 1 | Dd), sgn, S(sm))]
    if (opc2 >> 1) == 6 and (opc3 & 1):                 # float -> int
        sgn = 's32' if (opc2 & 1) else 'u32'
        rm = '3' if N else '((c->fpscr >> 22) & 3u)'
        src = D(M << 4 | Vm) if sz else S(Vm << 1 | M)
        return ['%s = fp%d_to_%s(%s, %s, %s);' % (S(Vd << 1 | Dd), 64 if sz else 32, sgn, src, FZ, rm)]
    if opc2 in (10, 11, 14, 15) and (opc3 & 1) and not sz:   # fixed-point
        sx = N
        if not sx:
            raise _Unsup()
        fb = 32 - ((Vm << 1) | M)
        if fb < 1 or fb > 32:
            raise _Unsup()
        uns = opc2 & 1
        r = S(Vd << 1 | Dd)
        if opc2 >> 2 & 1:   # to fixed
            return ['%s = fp32_to_%s(fp32_scale(%s, %d), %s, 3);' % (r, 'u32' if uns else 's32', r, fb, FZ)]
        return ['%s = fp32_unscale(fp32_from_%s(%s), %d);' % (r, 'u32' if uns else 's32', r, fb)]
    raise _Unsup()


FPREG_CONST = {0: '0x41033090u', 6: '0x11111111u', 7: '0x10110222u'}


def _vfp_xfer(w, em):
    top = _bits(w, 11, 8)
    Rt = _bits(w, 15, 12)
    L = _b(w, 20)
    if top == 10:
        sel = _bits(w, 23, 21)
        if sel == 0 and _bits(w, 6, 0) == 0x10:
            n = _bits(w, 19, 16) << 1 | _b(w, 7)
            r = _reg(em, Rt)
            return ['%s = %s;' % (r, S(n))] if L else ['%s = %s;' % (S(n), r)]
        if sel == 7 and _bits(w, 6, 0) == 0x10 and _b(w, 7) == 0:
            reg = _bits(w, 19, 16)
            if L:
                if Rt == 15:
                    if reg != 1:
                        raise _Unsup()
                    f = em.flags_dst()
                    return ['%s = (c->fpscr >> 31) & 1u; %s = (c->fpscr >> 30) & 1u; %s = (c->fpscr >> 29) & 1u; %s = (c->fpscr >> 28) & 1u;'
                            % (f['n'], f['z'], f['c'], f['v'])]
                r = em.reg(Rt)
                if reg == 1:
                    return ['%s = c->fpscr;' % r]
                if reg == 8:
                    return ['%s = 0x40000000u;' % r]
                if reg in FPREG_CONST:
                    return ['%s = %s;' % (r, FPREG_CONST[reg])]
                raise _Unsup()
            r = _reg(em, Rt)
            if reg == 1:
                return ['c->fpscr = %s;' % r]
            if reg == 8:
                return ['/* vmsr fpexc: ignored */']
            raise _Unsup()
        raise _Unsup()
    if top != 11:
        raise _Unsup()
    # scalar <-> core, vdup core
    if _bits(w, 3, 0) != 0 or _b(w, 4) != 1:
        raise _Unsup()
    if not L and _b(w, 23):          # vdup
        if _b(w, 6):
            raise _Unsup()
        Bb, E, Q = _b(w, 22), _b(w, 5), _b(w, 21)
        sz = {(1, 0): 0, (0, 1): 1, (0, 0): 2}.get((Bb, E))
        if sz is None:
            raise _Unsup()
        d = _b(w, 7) << 4 | _bits(w, 19, 16)
        if Q and d & 1:
            raise _Unsup()
        r = _reg(em, Rt)
        v = 'nv_dup(%d, %s)' % (sz, r)
        return ['%s = %s;' % (D(d + i), v) for i in range(1 + Q)]
    opc1, opc2 = _bits(w, 22, 21), _bits(w, 6, 5)
    if opc1 & 2:
        sz, idx = 0, (opc1 & 1) << 2 | opc2
    elif opc2 & 1:
        sz, idx = 1, (opc1 & 1) << 1 | (opc2 >> 1)
    elif opc2 == 0:
        sz, idx = 2, opc1 & 1
    else:
        raise _Unsup()
    dn = _b(w, 7) << 4 | _bits(w, 19, 16)
    r = _reg(em, Rt)
    if L:
        U = _b(w, 23)
        if sz == 2:
            U = 1
        return ['%s = (uint32_t)nv_lx(%s, %d, %d, %d);' % (r, D(dn), sz, U, idx)]
    if _b(w, 23):
        raise _Unsup()
    return ['%s = nv_set(%s, %d, %d, %s);' % (D(dn), D(dn), sz, idx, r)]


def _vfp_ldst(w, em, insn):
    if _bits(w, 11, 9) != 5:
        raise _Unsup()
    P, U, Dd, W, L = _b(w, 24), _b(w, 23), _b(w, 22), _b(w, 21), _b(w, 20)
    Rn, Vd, sz, imm8 = _bits(w, 19, 16), _bits(w, 15, 12), _b(w, 8), _bits(w, 7, 0)
    if _bits(w, 27, 21) == 0x62:      # 64-bit core <-> vfp transfers
        Rt, Rt2 = Vd, Rn
        Mm, Vm = _b(w, 5), _bits(w, 3, 0)
        if _b(w, 4) != 1 or _bits(w, 7, 6) != 0:
            raise _Unsup()
        a, b = _reg(em, Rt), _reg(em, Rt2)
        if sz:
            m = Mm << 4 | Vm
            if L:
                return ['%s = (uint32_t)%s;' % (a, D(m)), '%s = (uint32_t)(%s >> 32);' % (b, D(m))]
            return ['%s = (uint64_t)%s | ((uint64_t)%s << 32);' % (D(m), a, b)]
        m = Vm << 1 | Mm
        if m > 30:
            raise _Unsup()
        if L:
            return ['%s = %s;' % (a, S(m)), '%s = %s;' % (b, S(m + 1))]
        return ['%s = %s;' % (S(m), a), '%s = %s;' % (S(m + 1), b)]
    d = (Dd << 4 | Vd) if sz else (Vd << 1 | Dd)
    if P == 1 and W == 0:             # vldr / vstr
        off = imm8 * 4
        if Rn == 15:
            base = '0x%xu' % (((em.pc_value(insn) & ~3) + (off if U else -off)) & 0xffffffff)
            addr = base
        else:
            addr = '(%s %s %du)' % (em.reg(Rn), '+' if U else '-', off)
        if sz:
            return ['%s = LD64(%s, %s);' % (D(d), em.mem, addr)] if L else ['ST64(%s, %s, %s);' % (em.mem, addr, D(d))]
        return ['%s = LD32(%s, %s);' % (S(d), em.mem, addr)] if L else ['ST32(%s, %s, %s);' % (em.mem, addr, S(d))]
    if Rn == 15:
        raise _Unsup()
    if not ((P == 0 and U == 1) or (P == 1 and U == 0 and W == 1)):
        raise _Unsup()
    if sz:
        if imm8 & 1:
            raise _Unsup()
        cnt = imm8 >> 1
        if cnt == 0 or d + cnt > 32 or cnt > 16:
            raise _Unsup()
    else:
        cnt = imm8
        if cnt == 0 or d + cnt > 32:
            raise _Unsup()
    esz = 8 if sz else 4
    t = em.tmp()
    rn = em.reg(Rn)
    out = ['{', 'uint32_t %s = %s%s;' % (t, rn, '' if U else ' - %du' % (cnt * esz))]
    for i in range(cnt):
        a = '%s + %du' % (t, i * esz)
        if sz:
            out.append('%s = LD64(%s, %s);' % (D(d + i), em.mem, a) if L else 'ST64(%s, %s, %s);' % (em.mem, a, D(d + i)))
        else:
            out.append('%s = LD32(%s, %s);' % (S(d + i), em.mem, a) if L else 'ST32(%s, %s, %s);' % (em.mem, a, S(d + i)))
    if W:
        out.append('%s = %s%s;' % (rn, t, (' + %du' % (cnt * esz)) if U else ''))
    out.append('}')
    return out


# ---------------------------------------------------------------------------------------------------
# NEON data processing
# ---------------------------------------------------------------------------------------------------
def _regs3(w):
    d = _b(w, 22) << 4 | _bits(w, 15, 12)
    n = _b(w, 7) << 4 | _bits(w, 19, 16)
    m = _b(w, 5) << 4 | _bits(w, 3, 0)
    return d, n, m


def _lanes(Q, d, n, m, f):
    return ['%s = %s;' % (D(d + i), f(D(d + i), D(n + i), D(m + i))) for i in range(1 + Q)]


INT3 = {  # (B,o) -> (name, takes_u, takes_d, max_sz)
    (0, 0): ('vhadd', 1, 0, 2), (0, 1): ('vqadd', 1, 0, 3), (1, 0): ('vrhadd', 1, 0, 2),
    (2, 0): ('vhsub', 1, 0, 2), (2, 1): ('vqsub', 1, 0, 3), (3, 0): ('vcgt', 1, 0, 2), (3, 1): ('vcge', 1, 0, 2),
    (6, 0): ('vmax', 1, 0, 2), (6, 1): ('vmin', 1, 0, 2), (7, 0): ('vabd', 1, 0, 2), (7, 1): ('vaba', 1, 1, 2),
}
SHIFTR = {(4, 0): 'vshl_r', (4, 1): 'vqshl_r', (5, 0): 'vrshl_r', (5, 1): 'vqrshl_r'}


def _n3same(w, em):
    U, size, B, o, Q = _b(w, 24), _bits(w, 21, 20), _bits(w, 11, 8), _b(w, 4), _b(w, 6)
    d, n, m = _regs3(w)
    if Q and (d | n | m) & 1:
        raise _Unsup()
    sz = size
    key = (B, o)
    if B == 1 and o == 1:
        if not U:
            f = [lambda d_, n_, m_: '%s & %s' % (n_, m_), lambda d_, n_, m_: '%s & ~%s' % (n_, m_),
                 lambda d_, n_, m_: '%s | %s' % (n_, m_), lambda d_, n_, m_: '%s | ~%s' % (n_, m_)][size]
        else:
            f = [lambda d_, n_, m_: '%s ^ %s' % (n_, m_),
                 lambda d_, n_, m_: '(%s & %s) | (%s & ~%s)' % (d_, n_, m_, d_),
                 lambda d_, n_, m_: '(%s & ~%s) | (%s & %s)' % (d_, m_, n_, m_),
                 lambda d_, n_, m_: '(%s & %s) | (%s & ~%s)' % (d_, m_, n_, m_)][size]
        return _lanes(Q, d, n, m, f)
    if B >= 12:
        return _n3same_f(w, em, U, size, B, o, Q, d, n, m)
    if key in INT3:
        name, tu, td, mx = INT3[key]
        if sz > mx:
            raise _Unsup()
        a = '%d, %d, ' % (sz, U) if tu else '%d, ' % sz
        if td:
            return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_%s(%s%s, %s, %s)' % (name, a, d_, n_, m_))
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_%s(%s%s, %s)' % (name, a, n_, m_))
    if key in SHIFTR:
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_%s(%d, %d, %s, %s)' % (SHIFTR[key], sz, U, m_, n_))
    if B == 8 and o == 0:
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_%s(%d, %s, %s)' % ('vsub' if U else 'vadd', sz, n_, m_))
    if B == 8 and o == 1:
        if sz > 2:
            raise _Unsup()
        if U:
            return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_vceq(%d, %s, %s)' % (sz, n_, m_))
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_vtst(%d, %s, %s)' % (sz, n_, m_))
    if B == 9 and o == 0:
        if sz > 2:
            raise _Unsup()
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_%s(%d, %s, %s, %s)' % ('vmls' if U else 'vmla', sz, d_, n_, m_))
    if B == 9 and o == 1:
        if U:
            if sz != 0:
                raise _Unsup()
            return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_vmulp(%s, %s)' % (n_, m_))
        if sz > 2:
            raise _Unsup()
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_vmul(%d, %s, %s)' % (sz, n_, m_))
    if B == 10:
        if Q or sz > 2:
            raise _Unsup()
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_%s(%d, %d, %s, %s)' % ('vpmin' if o else 'vpmax', sz, U, n_, m_))
    if B == 11 and o == 0:
        if sz not in (1, 2):
            raise _Unsup()
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_%s(%d, %s, %s)' % ('vqrdmulh' if U else 'vqdmulh', sz, n_, m_))
    if B == 11 and o == 1 and not U:
        if Q or sz > 2:
            raise _Unsup()
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nv_vpadd(%d, %s, %s)' % (sz, n_, m_))
    raise _Unsup()


def _n3same_f(w, em, U, size, B, o, Q, d, n, m):
    s1 = size >> 1
    if size & 1:                      # f16 forms
        raise _Unsup()
    name = None
    pair = False
    acc = False
    if B == 12:
        if o == 1 and not U:
            name, acc = ('vfms' if s1 else 'vfma'), True
    elif B == 13:
        if o == 0:
            if not U:
                name = 'vsub' if s1 else 'vadd'
            else:
                name, pair = ('vabd' if s1 else 'vpadd'), (not s1)
        else:
            if not U:
                name, acc = ('vmls' if s1 else 'vmla'), True
            elif not s1:
                name = 'vmul'
    elif B == 14:
        if o == 0:
            name = ('vceq' if not s1 else None) if not U else ('vcgt' if s1 else 'vcge')
        elif U:
            name = 'vacgt' if s1 else 'vacge'
    elif B == 15:
        if o == 0:
            if not U:
                name = 'vmin' if s1 else 'vmax'
            else:
                name, pair = ('vpmin' if s1 else 'vpmax'), True
        elif not U:
            name = 'vrsqrts' if s1 else 'vrecps'
    if name is None:
        raise _Unsup()
    if pair and Q:
        raise _Unsup()
    if acc:
        return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nf_%s(%s, %s, %s)' % (name, d_, n_, m_))
    return _lanes(Q, d, n, m, lambda d_, n_, m_: 'nf_%s(%s, %s)' % (name, n_, m_))


def _tmps(em, k):
    return [em.tmp() for _ in range(k)]


def _n3diff(w, em):
    U, size, B = _b(w, 24), _bits(w, 21, 20), _bits(w, 11, 8)
    d, n, m = _regs3(w)
    sz = size
    if sz > 2:
        raise _Unsup()
    if B in (4, 6):                    # vaddhn/vraddhn/vsubhn/vrsubhn : Qn,Qm -> Dd
        if (n | m) & 1 or U and False:
            raise _Unsup()
        nm = {(4, 0): 'vaddhn', (4, 1): 'vraddhn', (6, 0): 'vsubhn', (6, 1): 'vrsubhn'}[(B, U)]
        return ['%s = nv_%s(%d, %s, %s, %s, %s);' % (D(d), nm, sz, D(n), D(n + 1), D(m), D(m + 1))]
    if d & 1:
        raise _Unsup()
    t0, t1 = _tmps(em, 2)
    out = ['{', 'uint64_t %s, %s;' % (t0, t1)]

    def two(fn):
        out.append('%s = %s;' % (t0, fn(0)))
        out.append('%s = %s;' % (t1, fn(1)))

    if B == 0 or B == 2:
        nm = 'vaddl' if B == 0 else 'vsubl'
        two(lambda h: 'nv_%s(%d, %d, %s, %s, %d)' % (nm, sz, U, D(n), D(m), h))
    elif B == 1 or B == 3:
        if n & 1:
            raise _Unsup()
        nm = 'vaddw' if B == 1 else 'vsubw'
        two(lambda h: 'nv_%s(%d, %d, %s, %s, %d)' % (nm, sz, U, D(n + h), D(m), h))
    elif B in (5, 8, 10):
        nm = {5: 'vabal', 8: 'vmlal', 10: 'vmlsl'}[B]
        two(lambda h: 'nv_%s(%d, %d, %s, %s, %s, %d)' % (nm, sz, U, D(d + h), D(n), D(m), h))
    elif B == 7:
        two(lambda h: 'nv_vabdl(%d, %d, %s, %s, %d)' % (sz, U, D(n), D(m), h))
    elif B in (9, 11):
        if U or sz == 0:
            raise _Unsup()
        nm = 'vqdmlal' if B == 9 else 'vqdmlsl'
        two(lambda h: 'nv_%s(%d, %s, %s, %s, %d)' % (nm, sz, D(d + h), D(n), D(m), h))
    elif B == 12:
        two(lambda h: 'nv_vmull(%d, %d, %s, %s, %d)' % (sz, U, D(n), D(m), h))
    elif B == 13:
        if U or sz == 0:
            raise _Unsup()
        two(lambda h: 'nv_vqdmull(%d, %s, %s, %d)' % (sz, D(n), D(m), h))
    elif B == 14:
        if U or sz != 0:
            raise _Unsup()
        two(lambda h: 'nv_vmullp(%s, %s, %d)' % (D(n), D(m), h))
    else:
        raise _Unsup()
    out += ['%s = %s;' % (D(d), t0), '%s = %s;' % (D(d + 1), t1), '}']
    return out


def _nscalar(w, em):
    Q = _b(w, 24)       # 'Q' for the non-long forms, 'U' for the long forms
    U = Q
    size, B = _bits(w, 21, 20), _bits(w, 11, 8)
    d = _b(w, 22) << 4 | _bits(w, 15, 12)
    n = _b(w, 7) << 4 | _bits(w, 19, 16)
    M = _b(w, 5)
    if size == 1:
        mreg, idx = _bits(w, 2, 0), (M << 1) | _b(w, 3)
    elif size == 2:
        mreg, idx = _bits(w, 3, 0), M
    else:
        raise _Unsup()
    sc = 'nv_dup(%d, nv_lu(%s, %d, %d))' % (size, D(mreg), size, idx)
    if B in (0, 4, 8, 12, 13):
        if Q and (d | n) & 1:
            raise _Unsup()
        nm = {0: 'vmla', 4: 'vmls', 8: 'vmul', 12: 'vqdmulh', 13: 'vqrdmulh'}[B]
        out = []
        t = em.tmp()
        out.append('{ uint64_t %s = %s;' % (t, sc))
        for i in range(1 + Q):
            if B in (0, 4):
                out.append('%s = nv_%s(%d, %s, %s, %s);' % (D(d + i), nm, size, D(d + i), D(n + i), t))
            else:
                out.append('%s = nv_%s(%d, %s, %s);' % (D(d + i), nm, size, D(n + i), t))
        out.append('}')
        return out
    if B in (1, 5, 9):
        if size != 2:
            raise _Unsup()
        if Q and (d | n) & 1:
            raise _Unsup()
        nm = {1: 'vmla', 5: 'vmls', 9: 'vmul'}[B]
        out = []
        t = em.tmp()
        out.append('{ uint64_t %s = %s;' % (t, sc))
        for i in range(1 + Q):
            if B == 9:
                out.append('%s = nf_vmul(%s, %s);' % (D(d + i), D(n + i), t))
            else:
                out.append('%s = nf_%s(%s, %s, %s);' % (D(d + i), nm, D(d + i), D(n + i), t))
        out.append('}')
        return out
    if B in (2, 6, 10, 3, 7, 11):
        if d & 1:
            raise _Unsup()
        if B in (3, 7, 11) and (U or size == 0):
            raise _Unsup()
        t, t0, t1 = _tmps(em, 3)
        out = ['{', 'uint64_t %s = %s, %s, %s;' % (t, sc, t0, t1)]
        for h, tt in ((0, t0), (1, t1)):
            if B == 2:
                e = 'nv_vmlal(%d, %d, %s, %s, %s, %d)' % (size, U, D(d + h), D(n), t, h)
            elif B == 6:
                e = 'nv_vmlsl(%d, %d, %s, %s, %s, %d)' % (size, U, D(d + h), D(n), t, h)
            elif B == 10:
                e = 'nv_vmull(%d, %d, %s, %s, %d)' % (size, U, D(n), t, h)
            elif B == 3:
                e = 'nv_vqdmlal(%d, %s, %s, %s, %d)' % (size, D(d + h), D(n), t, h)
            elif B == 7:
                e = 'nv_vqdmlsl(%d, %s, %s, %s, %d)' % (size, D(d + h), D(n), t, h)
            else:
                e = 'nv_vqdmull(%d, %s, %s, %d)' % (size, D(n), t, h)
            out.append('%s = %s;' % (tt, e))
        out += ['%s = %s;' % (D(d), t0), '%s = %s;' % (D(d + 1), t1), '}']
        return out
    raise _Unsup()


def _advsimd_expand_imm(op, cmode, imm8):
    c = cmode >> 1
    if c in (0, 1, 2, 3):
        v = imm8 << (8 * c)
        v = v | (v << 32)
    elif c in (4, 5):
        v = imm8 << (8 * (c - 4))
        v = v | (v << 16)
        v = v | (v << 32)
    elif c == 6:
        v = ((imm8 << 8) | 0xff) if cmode & 1 == 0 else ((imm8 << 16) | 0xffff)
        v = v | (v << 32)
    else:
        if cmode & 1 == 0:
            if op == 0:
                v = imm8 * 0x0101010101010101
            else:
                v = 0
                for i in range(8):
                    if imm8 >> i & 1:
                        v |= 0xff << (8 * i)
        else:
            if op:
                raise _Unsup()
            a, b, rest = imm8 >> 7, (imm8 >> 6) & 1, imm8 & 0x3f
            f = (a << 31) | ((1 - b) << 30) | ((0x1f if b else 0) << 25) | (rest << 19)
            v = f | (f << 32)
    return v


def _nmodimm(w, em):
    i, imm3, imm4 = _b(w, 24), _bits(w, 18, 16), _bits(w, 3, 0)
    cmode, op, Q = _bits(w, 11, 8), _b(w, 5), _b(w, 6)
    d = _b(w, 22) << 4 | _bits(w, 15, 12)
    if Q and d & 1:
        raise _Unsup()
    imm8 = (i << 7) | (imm3 << 4) | imm4
    v = _advsimd_expand_imm(op, cmode, imm8)
    logic = (cmode & 1) and cmode < 12
    nd = 1 + Q
    if logic:
        if op == 0:
            return ['%s |= UINT64_C(0x%x);' % (D(d + k), v) for k in range(nd)]
        return ['%s &= UINT64_C(0x%x);' % (D(d + k), (~v) & 0xffffffffffffffff) for k in range(nd)]
    if op and cmode < 14:
        v = (~v) & 0xffffffffffffffff
    return ['%s = UINT64_C(0x%x);' % (D(d + k), v) for k in range(nd)]


def _nshift(w, em):
    U, L, B, Q, imm6 = _b(w, 24), _b(w, 7), _bits(w, 11, 8), _b(w, 6), _bits(w, 21, 16)
    d = _b(w, 22) << 4 | _bits(w, 15, 12)
    m = _b(w, 5) << 4 | _bits(w, 3, 0)
    if L:
        sz = 3
    elif imm6 >> 5:
        sz = 2
    elif imm6 >> 4:
        sz = 1
    elif imm6 >> 3:
        sz = 0
    else:
        raise _Unsup()
    esz = 8 << sz
    right = (64 - imm6) if L else (2 * esz - imm6)
    left = imm6 if L else imm6 - esz
    if B in (14, 15):     # vcvt fixed
        if L or Q and (d | m) & 1 or (imm6 >> 5) == 0:
            raise _Unsup()
        fb = 64 - imm6
        fn = {(14, 0): 'nf_vcvt_f_s32_fx', (14, 1): 'nf_vcvt_f_u32_fx', (15, 0): 'nf_vcvt_s32_fx', (15, 1): 'nf_vcvt_u32_fx'}[(B, U)]
        return ['%s = %s(%s, %d);' % (D(d + i), fn, D(m + i), fb) for i in range(1 + Q)]
    if B in (8, 9):      # narrowing shifts, Q source
        if L or m & 1 or imm6 >> 3 == 0:
            raise _Unsup()
        op6 = Q
        if B == 8:
            nm = [['vshrn', 'vrshrn'], ['vqshrun', 'vqrshrun']][U][op6]
            if U:
                e = 'nv_%s(%d, %s, %s, %d)' % (nm, sz, D(m), D(m + 1), right)
            else:
                e = 'nv_%s(%d, %s, %s, %d)' % (nm, sz, D(m), D(m + 1), right)
        else:
            nm = 'vqrshrn' if op6 else 'vqshrn'
            e = 'nv_%s(%d, %d, %s, %s, %d)' % (nm, sz, U, D(m), D(m + 1), right)
        return ['%s = %s;' % (D(d), e)]
    if B == 10:
        if L or Q or d & 1:
            raise _Unsup()
        t0, t1 = _tmps(em, 2)
        return ['{', 'uint64_t %s = nv_vshll(%d, %d, %s, %d, 0), %s = nv_vshll(%d, %d, %s, %d, 1);' % (t0, sz, U, D(m), left, t1, sz, U, D(m), left),
                '%s = %s;' % (D(d), t0), '%s = %s;' % (D(d + 1), t1), '}']
    if Q and (d | m) & 1:
        raise _Unsup()
    nd = 1 + Q

    def L2(f):
        return ['%s = %s;' % (D(d + i), f(D(d + i), D(m + i))) for i in range(nd)]

    if B == 0:
        return L2(lambda d_, m_: 'nv_vshr(%d, %d, %s, %d)' % (sz, U, m_, right))
    if B == 1:
        return L2(lambda d_, m_: 'nv_vsra(%d, %d, %s, %s, %d)' % (sz, U, d_, m_, right))
    if B == 2:
        return L2(lambda d_, m_: 'nv_vrshr(%d, %d, %s, %d)' % (sz, U, m_, right))
    if B == 3:
        return L2(lambda d_, m_: 'nv_vrsra(%d, %d, %s, %s, %d)' % (sz, U, d_, m_, right))
    if B == 4 and U:
        return L2(lambda d_, m_: 'nv_vsri(%d, %s, %s, %d)' % (sz, d_, m_, right))
    if B == 5:
        if U:
            return L2(lambda d_, m_: 'nv_vsli(%d, %s, %s, %d)' % (sz, d_, m_, left))
        return L2(lambda d_, m_: 'nv_vshl_i(%d, %s, %d)' % (sz, m_, left))
    if B == 6 and U:
        return L2(lambda d_, m_: 'nv_vqshlu(%d, %s, %d)' % (sz, m_, left))
    if B == 7:
        return L2(lambda d_, m_: 'nv_vqshl_i(%d, %d, %s, %d)' % (sz, U, m_, left))
    raise _Unsup()


def _nmisc(w, em):
    size, op1, Q = _bits(w, 19, 18), _bits(w, 17, 16), _b(w, 6)
    d = _b(w, 22) << 4 | _bits(w, 15, 12)
    m = _b(w, 5) << 4 | _bits(w, 3, 0)
    o4 = _bits(w, 10, 7)
    sz = size
    nd = 1 + Q

    def L1(f, Qchk=True):
        if Q and (d | m) & 1:
            raise _Unsup()
        return ['%s = %s;' % (D(d + i), f(D(d + i), D(m + i))) for i in range(nd)]

    if op1 == 0:
        if sz == 3 and o4 not in (0, 1, 2) and False:
            raise _Unsup()
        if o4 in (0, 1, 2):
            grp = 3 - o4
            if sz >= grp:
                raise _Unsup()
            return L1(lambda d_, m_: 'nv_vrev(%d, %d, %s)' % (sz, grp, m_))
        if o4 in (4, 5):
            if sz > 2:
                raise _Unsup()
            return L1(lambda d_, m_: 'nv_vpaddl(%d, %d, %s)' % (sz, o4 & 1, m_))
        if o4 in (12, 13):
            if sz > 2:
                raise _Unsup()
            return L1(lambda d_, m_: 'nv_vpadal(%d, %d, %s, %s)' % (sz, o4 & 1, d_, m_))
        if sz > 2:
            raise _Unsup()
        if o4 == 8:
            return L1(lambda d_, m_: 'nv_vcls(%d, %s)' % (sz, m_))
        if o4 == 9:
            return L1(lambda d_, m_: 'nv_vclz(%d, %s)' % (sz, m_))
        if o4 == 10:
            if sz != 0:
                raise _Unsup()
            return L1(lambda d_, m_: 'nv_vcnt(%s)' % m_)
        if o4 == 11:
            if sz != 0:
                raise _Unsup()
            return L1(lambda d_, m_: '~%s' % m_)
        if o4 == 14:
            return L1(lambda d_, m_: 'nv_vqabs(%d, %s)' % (sz, m_))
        if o4 == 15:
            return L1(lambda d_, m_: 'nv_vqneg(%d, %s)' % (sz, m_))
        raise _Unsup()
    if op1 == 1:
        F = (o4 >> 3) & 1
        sub = o4 & 7
        if F:
            if sz != 2:
                raise _Unsup()
            nm = {0: 'vcgt0', 1: 'vcge0', 2: 'vceq0', 3: 'vcle0', 4: 'vclt0', 6: 'vabs', 7: 'vneg'}.get(sub)
            if nm is None:
                raise _Unsup()
            return L1(lambda d_, m_: 'nf_%s(%s)' % (nm, m_))
        if sz > 2:
            raise _Unsup()
        nm = {0: 'vcgt0', 1: 'vcge0', 2: 'vceq0', 3: 'vcle0', 4: 'vclt0', 6: 'vabs', 7: 'vneg'}.get(sub)
        if nm is None:
            raise _Unsup()
        return L1(lambda d_, m_: 'nv_%s(%d, %s)' % (nm, sz, m_))
    if op1 == 2:
        if o4 <= 3:
            if o4 == 0:       # vswp
                if sz != 0:
                    raise _Unsup()
                if Q and (d | m) & 1:
                    raise _Unsup()
                t = em.tmp()
                out = ['{', 'uint64_t %s;' % t]
                for i in range(nd):
                    out += ['%s = %s;' % (t, D(d + i)), '%s = %s;' % (D(d + i), D(m + i)), '%s = %s;' % (D(m + i), t)]
                return out + ['}']
            if sz > 2 or (Q and (d | m) & 1) or (not Q and sz == 2 and o4 != 1 and False):
                raise _Unsup()
            if o4 in (2, 3) and not Q and sz == 2:
                raise _Unsup()
            nm = {1: 'vtrn', 2: 'vuzp', 3: 'vzip'}[o4]
            if d == m:
                raise _Unsup()
            return ['nv_%s(%d, %d, &%s, &%s);' % (nm, sz, nd, D(d), D(m))]
        if o4 in (4, 5):
            if sz > 2 or m & 1:
                raise _Unsup()
            opx = (o4 & 1) << 1 | Q      # bits 7:6
            if opx == 0:
                e = 'nv_vmovn(%d, %s, %s)' % (sz, D(m), D(m + 1))
            elif opx == 1:
                e = 'nv_vqmovun(%d, %s, %s)' % (sz, D(m), D(m + 1))
            else:
                e = 'nv_vqmovn(%d, %d, %s, %s)' % (sz, opx & 1, D(m), D(m + 1))
            return ['%s = %s;' % (D(d), e)]
        if o4 == 6 and not Q:
            if sz > 2 or d & 1:
                raise _Unsup()
            t0, t1 = _tmps(em, 2)
            es = 8 << sz
            return ['{', 'uint64_t %s = nv_vshll(%d, 1, %s, %d, 0), %s = nv_vshll(%d, 1, %s, %d, 1);' % (t0, sz, D(m), es, t1, sz, D(m), es),
                    '%s = %s;' % (D(d), t0), '%s = %s;' % (D(d + 1), t1), '}']
        if (o4 >> 2) == 3 and not Q and (o4 & 1) == 0:      # vcvt f16 <-> f32 (bit 8 = op)
            if sz != 1:
                raise _Unsup()
            if (o4 >> 1) & 1:    # f16 -> f32 : Dm -> Qd
                if d & 1:
                    raise _Unsup()
                t0, t1 = _tmps(em, 2)
                return ['{', 'uint64_t %s = nf_vcvt_f32_f16(%s, 0), %s = nf_vcvt_f32_f16(%s, 1);' % (t0, D(m), t1, D(m)),
                        '%s = %s;' % (D(d), t0), '%s = %s;' % (D(d + 1), t1), '}']
            if m & 1:
                raise _Unsup()
            return ['%s = nf_vcvt_f16_f32(%s, %s);' % (D(d), D(m), D(m + 1))]
        raise _Unsup()
    # op1 == 3
    if sz != 2:
        raise _Unsup()
    if (o4 >> 2) == 2:      # 10 F x : recpe/rsqrte  (bits 10:9 = 10)
        F = (o4 >> 1) & 1
        if not F:
            raise _Unsup()
        nm = 'vrsqrte' if o4 & 1 else 'vrecpe'
        return L1(lambda d_, m_: 'nf_%s(%s)' % (nm, m_))
    if (o4 >> 2) == 3:
        nm = ['nf_vcvt_f_s32', 'nf_vcvt_f_u32', 'nf_vcvt_s32', 'nf_vcvt_u32'][o4 & 3]
        return L1(lambda d_, m_: '%s(%s)' % (nm, m_))
    raise _Unsup()


def _nvext(w, em):
    imm4, Q = _bits(w, 11, 8), _b(w, 6)
    d, n, m = _regs3(w)
    if not Q:
        if imm4 > 7:
            raise _Unsup()
        return ['%s = nv_vext(%s, %s, %d);' % (D(d), D(n), D(m), imm4)]
    if (d | n | m) & 1:
        raise _Unsup()
    t0, t1 = _tmps(em, 2)
    return ['{', 'uint64_t %s, %s;' % (t0, t1),
            'nv_vext_q(%s, %s, %s, %s, %d, &%s, &%s);' % (D(n), D(n + 1), D(m), D(m + 1), imm4, t0, t1),
            '%s = %s; %s = %s;' % (D(d), t0, D(d + 1), t1), '}']


def _nvtbl(w, em):
    d, n, m = _regs3(w)
    ln = _bits(w, 9, 8) + 1
    ext = _b(w, 6)
    if n + ln > 32:
        raise _Unsup()
    return ['%s = nv_vtbl(&%s, %d, %s, %s);' % (D(d), D(n), ln, D(m), D(d) if ext else '0')]


def _nvdup(w, em):
    imm4, Q = _bits(w, 19, 16), _b(w, 6)
    d = _b(w, 22) << 4 | _bits(w, 15, 12)
    m = _b(w, 5) << 4 | _bits(w, 3, 0)
    if imm4 & 1:
        sz, idx = 0, imm4 >> 1
    elif imm4 & 2:
        sz, idx = 1, imm4 >> 2
    elif imm4 & 4:
        sz, idx = 2, imm4 >> 3
    else:
        raise _Unsup()
    if Q and d & 1:
        raise _Unsup()
    t = em.tmp()
    return ['{ uint64_t %s = nv_dup(%d, nv_lu(%s, %d, %d));' % (t, sz, D(m), sz, idx)] + \
           ['%s = %s;' % (D(d + i), t) for i in range(1 + Q)] + ['}']


def _neon_dp(w, em):
    if not _b(w, 23):
        return _n3same(w, em)
    size = _bits(w, 21, 20)
    if _b(w, 4):
        if _bits(w, 21, 19) == 0 and not _b(w, 7):
            return _nmodimm(w, em)
        return _nshift(w, em)
    if size == 3:
        if not _b(w, 24):
            return _nvext(w, em)
        B = _bits(w, 11, 8)
        if B < 8:
            return _nmisc(w, em)
        if B in (8, 9, 10, 11):
            return _nvtbl(w, em)
        if B == 12:
            return _nvdup(w, em)
        raise _Unsup()
    if _b(w, 6):
        return _nscalar(w, em)
    return _n3diff(w, em)


# ---------------------------------------------------------------------------------------------------
# NEON load / store
# ---------------------------------------------------------------------------------------------------
def _ld(em, sz, addr):
    return {0: 'LD8', 1: 'LD16', 2: 'LD32', 3: 'LD64'}[sz] + '(%s, %s)' % (em.mem, addr)


def _st(em, sz, addr, v):
    return {0: 'ST8', 1: 'ST16', 2: 'ST32', 3: 'ST64'}[sz] + '(%s, %s, %s);' % (em.mem, addr, v)


def _nldst(w, em):
    L = _b(w, 21)
    Rn, Rm = _bits(w, 19, 16), _bits(w, 3, 0)
    if Rn == 15:
        raise _Unsup()
    d0 = _b(w, 22) << 4 | _bits(w, 15, 12)
    rn = em.reg(Rn)
    t = em.tmp()
    out = ['{', 'uint32_t %s = %s;' % (t, rn)]
    if not _b(w, 23):
        typ, size = _bits(w, 11, 8), _bits(w, 7, 6)
        spec = {7: (1, 1, 1), 10: (1, 2, 1), 6: (1, 3, 1), 2: (1, 4, 1), 8: (2, 1, 1), 9: (2, 1, 2), 3: (2, 2, 2),
                4: (3, 1, 1), 5: (3, 1, 2), 0: (4, 1, 1), 1: (4, 1, 2)}.get(typ)
        if spec is None:
            raise _Unsup()
        N, regs, inc = spec
        if typ == 3 and False:
            pass
        if N == 1:
            if d0 + regs > 32:
                raise _Unsup()
            for r in range(regs):
                a = '%s + %du' % (t, 8 * r)
                out.append('%s = LD64(%s, %s);' % (D(d0 + r), em.mem, a) if L else 'ST64(%s, %s, %s);' % (em.mem, a, D(d0 + r)))
            total = 8 * regs
        else:
            if size == 3:
                raise _Unsup()
            eb = 1 << size
            ne = 8 // eb
            off = 0
            if N == 2 and typ == 3:
                regs = 2
            else:
                regs = 1
            for r in range(regs):
                if d0 + (N - 1) * inc + r > 31:
                    raise _Unsup()
                for e in range(ne):
                    for i in range(N):
                        reg = D(d0 + i * inc + r)
                        a = '%s + %du' % (t, off)
                        if L:
                            out.append('%s = nv_set(%s, %d, %d, %s);' % (reg, reg, size, e, _ld(em, size, a)))
                        else:
                            out.append(_st(em, size, a, 'nv_lu(%s, %d, %d)' % (reg, size, e)))
                        off += eb
            total = off
    else:
        size_bits = _bits(w, 11, 10)
        N = _bits(w, 9, 8) + 1
        if size_bits == 3:         # all lanes
            if not L:
                raise _Unsup()
            size, T, a_ = _bits(w, 7, 6), _b(w, 5), _b(w, 4)
            if N == 1:
                if size == 3 or (size == 0 and a_):
                    raise _Unsup()
                regs = T + 1
                inc = 1
                if d0 + regs > 32:
                    raise _Unsup()
            else:
                if size == 3 and N != 4:
                    raise _Unsup()
                if size == 3:
                    size = 2
                regs = 1
                inc = T + 1
            eb = 1 << size
            off = 0
            for i in range(N if N > 1 else 1):
                pass
            if N == 1:
                lt = em.tmp()
                out.append('{ uint64_t %s = nv_dup(%d, %s);' % (lt, size, _ld(em, size, t)))
                for r in range(regs):
                    out.append('%s = %s;' % (D(d0 + r), lt))
                out.append('}')
                total = eb
            else:
                for i in range(N):
                    reg = d0 + i * inc
                    if reg > 31:
                        raise _Unsup()
                    out.append('%s = nv_dup(%d, %s);' % (D(reg), size, _ld(em, size, '%s + %du' % (t, i * eb))))
                total = N * eb
        else:                      # single lane
            size = size_bits
            ia = _bits(w, 7, 4)
            if size == 0:
                idx, inc = ia >> 1, 1
            elif size == 1:
                idx, inc = ia >> 2, 2 if (ia >> 1) & 1 else 1
            else:
                idx, inc = ia >> 3, 2 if (ia >> 2) & 1 else 1
            eb = 1 << size
            for i in range(N):
                reg = d0 + i * inc
                if reg > 31:
                    raise _Unsup()
                a = '%s + %du' % (t, i * eb)
                if L:
                    out.append('%s = nv_set(%s, %d, %d, %s);' % (D(reg), D(reg), size, idx, _ld(em, size, a)))
                else:
                    out.append(_st(em, size, a, 'nv_lu(%s, %d, %d)' % (D(reg), size, idx)))
            total = N * eb
    if Rm == 13:
        out.append('%s = %s + %du;' % (rn, t, total))
    elif Rm != 15:
        out.append('%s = %s + %s;' % (rn, t, _reg(em, Rm)))
    out.append('}')
    return out


# ---------------------------------------------------------------------------------------------------
def emit(insn, em):
    try:
        w = _word(insn, em)
        if w is None:
            return None
        top = w >> 24
        if top in (0xF2, 0xF3):
            return _neon_dp(w, em)
        if top == 0xF4:
            return _nldst(w, em)
        if top == 0xEE:
            if _b(w, 4):
                return _vfp_xfer(w, em)
            return _vfp_dp(w, em)
        if top in (0xEC, 0xED):
            return _vfp_ldst(w, em, insn)
        return None
    except _Unsup:
        return None
    except (KeyError, IndexError):
        return None


def writes_flags(insn):
    """vmrs APSR_nzcv, fpscr"""
    b = bytes(insn.bytes)
    if insn.mnemonic.startswith('vmrs'):
        return 'apsr_nzcv' in insn.op_str.lower()
    return False


def reads_flags(insn):
    return False
