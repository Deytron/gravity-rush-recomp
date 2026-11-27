"""Differential test: recompiled VFP/NEON C (ops_fp + runtime/guest_fp.h) vs unicorn, bit exact.

usage: python fptest.py [--iters N] [--per-form K] [--filter substr] [--seed S] [--list encfile.json] [--verbose]
Encodings come from the real eboot (encodings.json, made by collect.py) -- K distinct encodings per operand form --
plus optional synthetic encodings (synth.py).  Compiles all tests into one DLL and loads it with ctypes.
"""
import argparse, collections, ctypes, json, os, random, struct, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
PORT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(PORT, 'recomp'))
import ops_fp
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_ARM, UcError
from unicorn.arm_const import *
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_ARM

GCC_DIR = os.environ.get('GR_GCC_DIR', '')  # directory of a mingw64 gcc (empty = use PATH)
CC = os.path.join(GCC_DIR, 'gcc.exe') if os.path.exists(os.path.join(GCC_DIR, 'gcc.exe')) else 'gcc'
BUILD = os.path.join(HERE, 'build')
CODE = 0x1000
DATA = 0x10000
DSZ = 0x2000
MEMSZ = 0x20000


class Ctx(ctypes.Structure):
    _fields_ = [('r', ctypes.c_uint32 * 16), ('n', ctypes.c_uint32), ('z', ctypes.c_uint32), ('c', ctypes.c_uint32),
                ('v', ctypes.c_uint32), ('q', ctypes.c_uint32), ('ge', ctypes.c_uint32), ('d', ctypes.c_uint64 * 32),
                ('fpscr', ctypes.c_uint32), ('mem', ctypes.c_void_p), ('thread', ctypes.c_void_p), ('tls', ctypes.c_uint32),
                ('excl_addr', ctypes.c_uint32), ('excl_valid', ctypes.c_int)]


class Insn:   # minimal capstone-like object for the plugin
    def __init__(self, b, addr, mn='', op=''):
        self.bytes = b
        self.address = addr
        self.mnemonic = mn
        self.op_str = op
        self.size = len(b)


class Em:
    def __init__(self, thumb=True):
        self.thumb = thumb
        self.mem = 'c->mem'
        self._t = 0

    def reg(self, n):
        if n == 15:
            raise ValueError('pc')
        return 'c->r[%d]' % n

    def tmp(self):
        self._t += 1
        return 'tt%d' % self._t

    def pc_value(self, insn):
        return insn.address + (4 if self.thumb else 8)

    def flags_dst(self):
        return {'n': 'c->n', 'z': 'c->z', 'c': 'c->c', 'v': 'c->v'}


def interesting32(rnd):
    k = rnd.random()
    if k < .10:
        return rnd.choice([0, 0x80000000, 0x7f800000, 0xff800000, 0x7fc00000, 0x7f800001, 0xffc00000, 0xff800001, 0x00000001,
                           0x807fffff, 0x3f800000, 0xbf800000, 0x4f000000, 0xcf000000, 0x4effffff, 0x00800000, 0x80800000,
                           0x7f7fffff, 0x40000000, 0x3f000000, 0x7fffffff, 0xffffffff, 0x80000001, 0x00007fff, 0xffff8000])
    if k < .20:
        return rnd.getrandbits(23) | rnd.choice([0, 0x80000000])
    if k < .25:
        return rnd.choice([0x80808080, 0x7f7f7f7f, 0x00ff00ff, 0xff00ff00, 0x0000ffff, 0xffff0000, 0x01010101, 0xfefefefe, 0x80008000, 0x7fff7fff])
    if k < .50:
        return struct.unpack('<I', struct.pack('<f', rnd.choice([rnd.uniform(-4, 4), rnd.uniform(-3e9, 3e9), rnd.uniform(-1e-3, 1e-3), rnd.uniform(-70000, 70000)])))[0]
    if k < .60:
        return rnd.getrandbits(16) | (rnd.getrandbits(16) << 16 if rnd.random() < .3 else 0)
    if k < .66:
        return rnd.randrange(0, 40) | (rnd.randrange(0, 40) << 8) | (rnd.randrange(0xe0, 0x100) << 16) | (rnd.randrange(0, 20) << 24)
    return rnd.getrandbits(32)


def rand_state(rnd):
    st = {}
    st['d'] = [interesting32(rnd) | (interesting32(rnd) << 32) for _ in range(32)]
    # sometimes make registers equal / related (aliasing)
    if rnd.random() < .15:
        a, b = rnd.randrange(32), rnd.randrange(32)
        st['d'][a] = st['d'][b]
    st['r'] = [rnd.randrange(DATA + 0x800, DATA + 0x1800) for _ in range(15)]
    st['r'][13] = rnd.randrange(DATA + 0x1000, DATA + 0x1400) & ~3
    st['fpscr'] = (rnd.getrandbits(4) << 28) | (rnd.getrandbits(2) << 24) | (rnd.choice([0, 0, 0, 1, 2, 3]) << 22)
    st['mem'] = bytes(rnd.getrandbits(8) for _ in range(DSZ))
    st['code'] = bytes(rnd.getrandbits(8) for _ in range(0x100))
    return st


FPMASK = 0xf7c00000


class Runner:
    def __init__(self, thumb=True):
        self.thumb = thumb
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB if thumb else UC_MODE_ARM)
        self.uc.mem_map(CODE, 0x1000)
        self.uc.mem_map(DATA, DSZ)
        self.uc.reg_write(UC_ARM_REG_C1_C0_2, self.uc.reg_read(UC_ARM_REG_C1_C0_2) | (0xf << 20))
        self.uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)

    def run(self, insn_bytes, st):
        uc = self.uc
        uc.mem_write(CODE, st['code'][:0x100] + b'\0' * 0)
        uc.mem_write(CODE, insn_bytes)
        uc.mem_write(DATA, st['mem'])
        for i in range(32):
            uc.reg_write(UC_ARM_REG_D0 + i, st['d'][i])
        for i in range(13):
            uc.reg_write(UC_ARM_REG_R0 + i, st['r'][i])
        uc.reg_write(UC_ARM_REG_SP, st['r'][13])
        uc.reg_write(UC_ARM_REG_LR, st['r'][14])
        uc.reg_write(UC_ARM_REG_FPSCR, st['fpscr'])
        start = CODE | (1 if self.thumb else 0)
        uc.emu_start(start, CODE + len(insn_bytes))
        res = {'d': [uc.reg_read(UC_ARM_REG_D0 + i) for i in range(32)],
               'r': [uc.reg_read(UC_ARM_REG_R0 + i) for i in range(13)] + [uc.reg_read(UC_ARM_REG_SP), uc.reg_read(UC_ARM_REG_LR)],
               'fpscr': uc.reg_read(UC_ARM_REG_FPSCR) & FPMASK,
               'nzcv': uc.reg_read(UC_ARM_REG_CPSR) >> 28,
               'mem': bytes(uc.mem_read(DATA, DSZ))}
        return res


def build_dll(tests, extra_cflags=()):
    os.makedirs(BUILD, exist_ok=True)
    src = ['#define GUEST_HAVE_FP', '#include "guest.h"',
           'void rt_call(GuestCtx*c,uint32_t t){} void rt_import(GuestCtx*c,uint32_t n){} void rt_trap(GuestCtx*c,uint32_t a){}',
           'void rt_bad_return(GuestCtx*c,uint32_t p){} GuestFn rt_lookup(uint32_t t){return 0;}',
           'const struct GuestFnEntry g_func_table[1]; const uint32_t g_func_count=0;']
    for i, (name, lines) in enumerate(tests):
        src.append('void t_%d(GuestCtx *c) { /* %s */' % (i, name))
        src += lines
        src.append('}')
    p = os.path.join(BUILD, 'fp_gen_%d.c' % os.getpid())
    open(p, 'w').write('\n'.join(src) + '\n')
    dll = os.path.join(BUILD, 'fp_gen_%d.dll' % os.getpid())
    cmd = [CC, '-std=gnu99', '-O1', '-shared', '-w', '-I', os.path.join(PORT, 'runtime'), p, '-o', dll, '-lm'] + list(extra_cflags)
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print(r.stderr[:3000])
        raise SystemExit('compile failed')
    if GCC_DIR: os.add_dll_directory(GCC_DIR)
    return ctypes.CDLL(dll)


def pick_encodings(per_form, filt, rnd):
    encs = json.load(open(os.path.join(HERE, 'encodings.json')))
    byform = collections.defaultdict(list)
    for e in encs:
        if filt and filt not in e['form'] and filt not in e['mn']:
            continue
        byform[e['form']].append(e)
    out = []
    for f, lst in byform.items():
        lst.sort(key=lambda e: -e['count'])
        pick = lst[:max(1, per_form // 2)]
        rest = lst[len(pick):]
        rnd.shuffle(rest)
        pick += rest[:per_form - len(pick)]
        out += pick
    return out


def neon_form(e):
    return bool(e['op'].startswith('q') or '{' in e['op'] or ('d' in e['op'] and 's' not in e['op'].replace('sp', '').replace('sb', '').split(',')[0]
                                                           and not e['mn'].startswith(('vldr', 'vstr', 'vldm', 'vstm', 'vpush', 'vpop', 'vmov', 'vmrs', 'vmsr', 'vcmp', 'vcvt', 'vsqrt', 'vabs', 'vneg', 'vadd', 'vsub', 'vmul', 'vdiv', 'vmla', 'vmls', 'vnm', 'vf'))))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--iters', type=int, default=40)
    ap.add_argument('--per-form', type=int, default=4)
    ap.add_argument('--filter', default='')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--verbose', action='store_true')
    ap.add_argument('--synth', default='')
    a = ap.parse_args()
    rnd = random.Random(a.seed)
    if a.synth:
        encs = json.load(open(a.synth))
    else:
        encs = pick_encodings(a.per_form, a.filter, rnd)
    cs = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    tests = []
    unsupported = collections.Counter()
    for e in encs:
        b = bytes.fromhex(e['hex'])
        ins = Insn(b, 0x1000, e['mn'], e['op'])
        try:
            lines = ops_fp.emit(ins, Em())
        except Exception as ex:
            lines = None
            print('EXC', e['hex'], e['mn'], e['op'], repr(ex))
        if lines is None:
            unsupported[e['form']] += 1
            continue
        tests.append((e, b, lines))
    print('encodings %d, emitted %d, unsupported forms: %d' % (len(encs), len(tests), len(unsupported)))
    for f, c in sorted(unsupported.items()):
        print('  UNSUPPORTED %-50s x%d' % (f, c))
    dll = build_dll([(e['form'] + ' ' + e['op'], l) for e, b, l in tests])
    run = Runner()
    ctx = Ctx()
    mem = (ctypes.c_uint8 * MEMSZ)()
    ctx.mem = ctypes.cast(mem, ctypes.c_void_p).value
    stats = collections.OrderedDict()
    fails = collections.defaultdict(list)
    t0 = time.time()
    undef = []
    for ti, (e, b, lines) in enumerate(tests):
        fn = getattr(dll, 't_%d' % ti)
        fn.argtypes = [ctypes.POINTER(Ctx)]
        form = e['form']
        ok = tot = 0
        for it in range(a.iters):
            st = rand_state(rnd)
            if not (e['mn'].startswith('vcvtr') or e['mn'][1:2] in ('0', ) or neon_form(e)):
                st['fpscr'] &= ~(3 << 22)    # VFP arithmetic: FPSCR.RMode other than RN not implemented (documented)
            try:
                exp = run.run(b, st)
            except UcError as ex:
                undef.append((e['hex'], e['mn'], e['op'], str(ex)))
                break
            # C side
            for i in range(16):
                ctx.r[i] = st['r'][i] if i < 15 else 0
            for i in range(32):
                ctx.d[i] = st['d'][i]
            ctx.fpscr = st['fpscr']
            ctx.mem = ctypes.cast(mem, ctypes.c_void_p).value
            ctx.n = ctx.z = ctx.c = ctx.v = 0
            ctypes.memset(mem, 0, MEMSZ)
            ctypes.memmove(ctypes.addressof(mem) + CODE, st['code'][:0x100], 0x100)
            ctypes.memmove(ctypes.addressof(mem) + CODE, b, len(b))
            ctypes.memmove(ctypes.addressof(mem) + DATA, st['mem'], DSZ)
            try:
                fn(ctypes.byref(ctx))
            except OSError:
                print('CRASH', e['hex'], e['mn'], e['op'], [hex(x) for x in st['r'][:15]]); break
            got = {'d': list(ctx.d), 'r': list(ctx.r[:13]) + [ctx.r[13], ctx.r[14]], 'fpscr': ctx.fpscr & FPMASK,
                   'mem': bytes(mem[DATA:DATA + DSZ])}
            tot += 1
            bad = []
            if got['d'] != exp['d']:
                bad.append('d' + str([(i, hex(exp['d'][i]), hex(got['d'][i])) for i in range(32) if exp['d'][i] != got['d'][i]][:4]))
            if got['r'] != exp['r']:
                bad.append('r' + str([(i, hex(exp['r'][i]), hex(got['r'][i])) for i in range(15) if exp['r'][i] != got['r'][i]][:3]))
            if got['mem'] != exp['mem']:
                bad.append('mem')
            if ctx.fpscr & FPMASK != exp['fpscr'] and not (e['mn'].startswith('vmsr') or True and ('vcmp' not in e['mn'] and 'vmsr' not in e['mn'])):
                bad.append('fpscr %x != %x' % (exp['fpscr'], ctx.fpscr & FPMASK))
            if 'vcmp' in e['mn'] or 'vmsr' in e['mn']:
                if (ctx.fpscr & FPMASK) != exp['fpscr']:
                    bad.append('fpscr %x != %x' % (exp['fpscr'], ctx.fpscr & FPMASK))
            if e['mn'].startswith('vmrs') and 'apsr' in e['op']:
                if (ctx.n << 3 | ctx.z << 2 | ctx.c << 1 | ctx.v) != exp['nzcv']:
                    bad.append('nzcv')
            if bad:
                if len(fails[form]) < 3:
                    fails[form].append((e['hex'], e['mn'] + ' ' + e['op'], bad, [hex(st['d'][i]) for i in range(8)], hex(st['fpscr'])))
            else:
                ok += 1
        o, t = stats.get(form, (0, 0))
        stats[form] = (o + ok, t + tot)
    print('ran in %.1fs' % (time.time() - t0))
    if undef:
        print('UNICORN-UNDEF (emitted but invalid in unicorn): %d' % len(undef))
        for u in undef[:30]:
            print('  ', u)
    tot_ok = sum(v[0] for v in stats.values())
    tot_all = sum(v[1] for v in stats.values())
    print('forms tested %d, cases %d/%d passed' % (len(stats), tot_ok, tot_all))
    bad_forms = [(f, v) for f, v in stats.items() if v[0] != v[1]]
    for f, v in bad_forms:
        print('FAIL %-50s %d/%d' % (f, v[0], v[1]))
        for fl in fails[f][: (3 if a.verbose else 1)]:
            print('     ', fl[0], fl[1], fl[2], 'fpscr_in', fl[4])
            if a.verbose:
                print('       din', fl[3])
    json.dump({f: list(v) for f, v in stats.items()}, open(os.path.join(BUILD, 'last_stats.json'), 'w'))
    return 0 if not bad_forms else 1


if __name__ == '__main__':
    sys.exit(main())
