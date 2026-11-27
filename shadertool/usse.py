"""USSE register/operand model + GLSL codegen primitives.

Own implementation; semantics learned from Vita3K (reference) and public SGX543 reversing docs.

Register model: every register bank is an array of 32-bit words (uint).  F32 = bit pattern of float,
F16 pairs are packed (low half = even component), U8x4 / S16x2 etc. packed little endian.
Internal registers (FPINTERNAL) are 3 x vec4 F32 (stored as words, index num*4).
"""
import consts

# swizzle channel codes
CX, CY, CZ, CW, C0, C1, C2, CH, CUNDEF = range(9)
SW_DEF = (CX, CY, CZ, CW)

# banks
TEMP, PRIMATTR, OUTPUT, SECATTR, FPINTERNAL, SPECIAL, GLOBAL, FPCONSTANT, IMMEDIATE, INDEX, INDEXED1, INDEXED2, PREDICATE = range(13)
BANK_NAME = ['T', 'P', 'O', 'S', 'I', 'SPECIAL', 'G', 'K', 'IMM', 'IDX', 'IX1', 'IX2', 'PR']

# data types
F32, F16, C10, I8, I16, I32, U8, U16, U32, O8 = 'F32', 'F16', 'C10', 'I8', 'I16', 'I32', 'U8', 'U16', 'U32', 'O8'
FLOATS = (F32, F16, C10)
SIGNED = (I8, I16, I32)
UNSIGNED = (U8, U16, U32, O8)
SIZE = {F32: 4, F16: 2, C10: 1, I8: 1, I16: 2, I32: 4, U8: 1, U16: 2, U32: 4, O8: 1}


def is_float(t): return t in FLOATS
def is_int(t): return t in SIGNED or t in UNSIGNED


def per_word(t):
    """number of components of type t packed in a 32-bit word"""
    if t == C10: return 3
    return 4 // SIZE[t]


class Op:
    __slots__ = ('num', 'bank', 'abs', 'neg', 'gpi', 'swz', 'type', 'index')

    def __init__(self, index=0):
        self.num = 0xFFFF; self.bank = None; self.abs = False; self.neg = False; self.gpi = False
        self.swz = SW_DEF; self.type = F32; self.index = index

    def copy(self):
        o = Op(self.index)
        for s in self.__slots__: setattr(o, s, getattr(self, s))
        return o

    def __repr__(self):
        return f'{BANK_NAME[self.bank] if self.bank is not None else "?"}{self.num}.{"".join("xyzw01 2h?"[c] for c in self.swz)}:{self.type}'


# ---------------------------------------------------------------- operand decode
def _double(num, bank):
    if bank in (SPECIAL, IMMEDIATE): return num
    return (num << 1) & 0xFF


def _check_internal(op, dbl, bits):
    temps = 8 if dbl else 4
    limit = (1 << bits) - temps
    if op.bank == TEMP and op.num >= limit:
        op.num -= limit
        if dbl: op.num >>= 1
        op.bank = FPINTERNAL


def _finalize(op, dbl, bits, second):
    _check_internal(op, dbl, bits)
    if op.bank == SPECIAL:
        if op.num & 0x40:
            op.num &= ~0x40; op.bank = GLOBAL
        else:
            op.bank = FPCONSTANT
    if second and op.bank not in (FPINTERNAL, FPCONSTANT, IMMEDIATE):
        op.bank = SECATTR


def dest_bank(sel, ext):
    if ext: return (SECATTR, SPECIAL, INDEX, INDEXED2)[sel]
    return (TEMP, OUTPUT, PRIMATTR, INDEXED1)[sel]


def src0_bank(sel, ext):
    if ext: return (OUTPUT, SECATTR)[sel]
    return (TEMP, PRIMATTR)[sel]


def src12_bank(sel, ext):
    if ext: return (INDEXED1, SPECIAL, IMMEDIATE, INDEXED2)[sel]
    return (TEMP, OUTPUT, PRIMATTR, SECATTR)[sel]


def dec_dest(n, sel, ext, dbl, bits, second, op=None):
    op = op or Op(3)
    op.num = n; op.bank = dest_bank(sel, ext); op.swz = SW_DEF
    if dbl: op.num = _double(op.num, op.bank)
    _finalize(op, dbl, bits, second)
    return op


def dec_src0(n, sel, ext, dbl, bits, second, op=None):
    op = op or Op(0)
    op.num = n; op.bank = src0_bank(sel, ext); op.swz = SW_DEF
    if dbl: op.num = _double(op.num, op.bank)
    _finalize(op, dbl, bits, second)
    return op


def dec_src12(n, sel, ext, dbl, bits, second, op=None, index=1):
    op = op or Op(index)
    op.num = n; op.bank = src12_bank(sel, ext); op.swz = SW_DEF
    if dbl: op.num = _double(op.num, op.bank)
    _finalize(op, dbl, bits, second)
    return op


def write_mask(bank, mask, f16):
    can_normal = bank not in (PRIMATTR, SECATTR, OUTPUT, FPINTERNAL, TEMP)
    if bank == FPINTERNAL or (f16 and can_normal): return mask
    if f16:
        m = 0
        if mask & 1: m |= 3
        if mask & 4: m |= 12
        return m
    return mask & 3


def modifier(mod, op):
    if mod == 1: op.neg = True
    elif mod == 2: op.abs = True
    elif mod == 3: op.abs = True; op.neg = True


V4_STD = [(CX,)*4, (CY,)*4, (CZ,)*4, (CW,)*4, (CX, CY, CZ, CW), (CY, CZ, CW, CW), (CX, CY, CZ, CZ), (CX, CX, CY, CZ),
          (CX, CY, CX, CY), (CX, CY, CW, CZ), (CZ, CX, CY, CW), (CZ, CW, CZ, CW), (CY, CZ, CX, CZ), (CX, CX, CY, CY),
          (CX, CZ, CW, CW), (CX, CY, CZ, C1)]
V4_EXT = [(CY, CZ, CX, CW), (CZ, CW, CX, CY), (CX, CZ, CW, CY), (CY, CY, CW, CW), (CW, CY, CZ, CW), (CW, CZ, CW, CZ),
          (CX, CY, CZ, CX), (CZ, CZ, CW, CW), (CX, CW, CZ, CX), (CY, CY, CY, CX), (CY, CY, CY, CZ), (CX, CZ, CY, CW),
          (CX, CX, CX, CY), (CZ, CY, CX, CW), (CY, CY, CZ, CZ), (CZ, CZ, CZ, CY)]
V3_STD = [(CX,)*3, (CY,)*3, (CZ,)*3, (CW,)*3, (CX, CY, CZ), (CY, CZ, CW), (CX, CX, CY), (CX, CY, CX),
          (CY, CY, CX), (CY, CY, CZ), (CZ, CX, CY), (CX, CZ, CY), (CY, CZ, CX), (CZ, CY, CX), (CZ, CZ, CY), (CX, CY, C1)]
V3_EXT = [(CX, CY, CY), (CY, CX, CY), (CX, CX, CZ), (CY, CX, CX), (CX, CY, C0), (CX, C1, C0), (C0, C0, C0), (C1, C1, C1),
          (CH, CH, CH), (C2, C2, C2), (CX, C0, C0)] + [(CUNDEF,)*3] * 5
SC_STD = [(CX,)*4, (CY,)*4, (CZ,)*4, (CW,)*4, (C0,)*4, (C1,)*4, (C2,)*4, (CH,)*4] + [(CUNDEF,)*4] * 8


def vec34_swizzle(sw, ext, typ):
    if typ == 0: return (CUNDEF,)*4 if ext else SC_STD[sw]
    if typ == 1:
        t = (V3_EXT if ext else V3_STD)[sw]
        return t + (CX,)
    return (V4_EXT if ext else V4_STD)[sw]


DUAL_V4_STD = [(CX,)*4, (CY,)*4, (CZ,)*4, (CW,)*4, (CX, CY, CZ, CW), (CY, CZ, CW, CW), (CX, CY, CZ, CZ), (CX, CX, CY, CZ),
               (CX, CY, CX, CY), (CX, CY, CW, CZ), (CZ, CX, CY, CW), (CZ, CW, CZ, CW), (C0,)*4, (CH,)*4, (C1,)*4, (C2,)*4]


def swizzle4_from_enc(e):
    return tuple((e >> (3 * i)) & 7 for i in range(4))


# ---------------------------------------------------------------- codegen
class RegFile:
    """tracks which register words are used per bank, emits GLSL accessors"""
    def __init__(self):
        self.used = {b: set() for b in (TEMP, PRIMATTR, OUTPUT, SECATTR, FPINTERNAL)}
        self.dynamic = set()
        self.max_idx = {}

    def word(self, bank, idx):
        self.used[bank].add(idx)
        return f'{BANK_NAME[bank]}{idx}'


def f32c(v):
    import struct
    if v != v: return 'uintBitsToFloat(0x7fffffffu)'
    s = repr(float(v))
    if s in ('inf', '-inf'): return f'uintBitsToFloat({0x7f800000 if v > 0 else 0xff800000}u)'
    return s if ('.' in s or 'e' in s) else s + '.0'


def f16_to_f32(h):
    import struct
    return struct.unpack('<e', struct.pack('<H', h))[0]
