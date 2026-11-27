"""Differential tester: unicorn (reference) vs recompiled C, identical random initial state.

  python recomp/test/difftest.py insn  [--n-funcs 400] [--per 8] [--arm] [--seed S]
  python recomp/test/difftest.py func  [--leaf-only] [--limit N] [--per 4] [--seed S]   (needs gen/ built with main.py)

insn: random valid integer instruction encodings (Thumb-2 16/32-bit, IT blocks, ARM) are packed into
      synthetic functions (+ bx lr), translated with the real translator (test mode: flags live at exit),
      compiled with gcc together with driver.c + runtime/rt_stub.c, and compared (r0-r14, NZCVQ, GE, memory).
func: real eboot functions; compares r0-r14 and memory (flags are dead at return)."""
import argparse, collections, json, os, random, struct, subprocess, sys, time, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
RECOMP = os.path.dirname(HERE)
PORT = os.path.dirname(RECOMP)
sys.path.insert(0, RECOMP)
from elfload import Image, DEFAULT_ELF  # noqa: E402
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_ARM  # noqa: E402
from capstone import arm as CA  # noqa: E402
from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_INTR, UC_PROT_ALL  # noqa: E402
from unicorn import arm_const as U  # noqa: E402

BUILD = os.path.join(HERE, 'build')
GEN = os.environ.get('GR_GEN_DIR', os.path.join(PORT, 'gen'))
SCRATCH = 0x60000000
SCRATCH_SZ = 0x10000
STACK = 0x70000000
STACK_SZ = 0x10000
MAGIC = 0x7fff0000
SYNTH = 0x80000000
TLS = 0x60000100
LOW = 0x0
LOW_SZ = 0x10000
SEG1_HASH = None

UREGS = [U.UC_ARM_REG_R0, U.UC_ARM_REG_R1, U.UC_ARM_REG_R2, U.UC_ARM_REG_R3, U.UC_ARM_REG_R4, U.UC_ARM_REG_R5,
         U.UC_ARM_REG_R6, U.UC_ARM_REG_R7, U.UC_ARM_REG_R8, U.UC_ARM_REG_R9, U.UC_ARM_REG_R10, U.UC_ARM_REG_R11,
         U.UC_ARM_REG_R12, U.UC_ARM_REG_SP, U.UC_ARM_REG_LR]


def find_gcc():
    for p in [os.environ.get('GR_CC')]:
        if p and os.path.exists(p):
            return p
    from shutil import which
    w = which('gcc')
    if w:
        return w
    base = os.path.expandvars(r'%LOCALAPPDATA%\Microsoft\WinGet\Packages')
    for root, dirs, files in os.walk(base):
        if 'gcc.exe' in files and root.endswith(os.path.join('mingw64', 'bin')):
            return os.path.join(root, 'gcc.exe')
    raise SystemExit('gcc not found (install WinLibs or set GR_CC)')


# ---------------------------------------------------------------- unicorn
class UcRunner:
    def __init__(self, im, synth=None, imports=None):
        self.im = im
        self.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        try:
            from unicorn.arm_const import UC_CPU_ARM_CORTEX_A15
            uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A15)
        except Exception:
            pass
        self.segs = []
        for s in im.segs[:2]:
            lo = s.vaddr & ~0xfff
            hi = (s.vaddr + s.memsz + 0xfff) & ~0xfff
            uc.mem_map(lo, hi - lo, UC_PROT_ALL)
            uc.mem_write(s.vaddr, s.data)
            self.segs.append((s.vaddr, s.memsz, s.data))
        self.seg1 = im.segs[1]
        self.seg1_init = self.seg1.data + b'\0' * (self.seg1.memsz - len(self.seg1.data))
        uc.mem_map(SCRATCH, SCRATCH_SZ, UC_PROT_ALL)
        uc.mem_map(LOW, LOW_SZ, UC_PROT_ALL)
        uc.mem_map(STACK, STACK_SZ, UC_PROT_ALL)
        uc.mem_map(MAGIC, 0x1000, UC_PROT_ALL)
        self.synth = synth
        if synth:
            sa, sb = synth
            uc.mem_map(sa, (len(sb) + 0xfff) & ~0xfff, UC_PROT_ALL)
            uc.mem_write(sa, sb)
        # VFP on
        try:
            cp = uc.reg_read(U.UC_ARM_REG_C1_C0_2)
            uc.reg_write(U.UC_ARM_REG_C1_C0_2, cp | (0xf << 20))
            uc.reg_write(U.UC_ARM_REG_FPEXC, 0x40000000)
        except Exception:
            pass
        self.imports = imports or {}
        if self.imports:
            lo = min(self.imports)
            hi = max(self.imports) + 16
            uc.hook_add(UC_HOOK_CODE, self._imp_hook, begin=lo, end=hi)
        uc.hook_add(UC_HOOK_INTR, self._intr)
        self.trap = None

    def _imp_hook(self, uc, addr, size, ud):
        e = self.imports.get(addr)
        if e is None:
            return
        nid = e['nid']
        if nid == 0x50b326ce:      # setjmp -> RT_GUEST_SETJMP: r0 = 0
            uc.reg_write(U.UC_ARM_REG_R0, 0)
            uc.reg_write(U.UC_ARM_REG_PC, uc.reg_read(U.UC_ARM_REG_LR))
            return
        r0 = uc.reg_read(U.UC_ARM_REG_R0)
        r1 = uc.reg_read(U.UC_ARM_REG_R1)
        uc.reg_write(U.UC_ARM_REG_R0, ((nid ^ 0xA5A5A5A5) + r0) & 0xffffffff)
        uc.reg_write(U.UC_ARM_REG_R1, r1 ^ nid)
        uc.reg_write(U.UC_ARM_REG_PC, uc.reg_read(U.UC_ARM_REG_LR))

    def _intr(self, uc, intno, ud):
        self.trap = (intno, uc.reg_read(U.UC_ARM_REG_PC))
        uc.emu_stop()

    def run(self, case, limit=2000000):
        uc = self.uc
        uc.mem_write(self.seg1.vaddr, self.seg1_init)
        for a, data in case['regions']:
            uc.mem_write(a, data)
        for i, r in enumerate(UREGS):
            uc.reg_write(r, case['regs'][i])
        n, z, c, v, q, ge = case['flags']
        cpsr = uc.reg_read(U.UC_ARM_REG_CPSR)
        cpsr = (cpsr & 0x1ff) | (n << 31) | (z << 30) | (c << 29) | (v << 28) | (q << 27) | (ge << 16)
        cpsr &= ~(1 << 5)     # ARM state; emu_start entry bit selects thumb
        uc.reg_write(U.UC_ARM_REG_CPSR, cpsr)
        try:
            uc.reg_write(U.UC_ARM_REG_C13_C0_3, TLS)
        except Exception:
            pass
        vf = case.get('vfp') or [0] * 32
        for i in range(0, 64, 2):
            lo = vf[i] if i < len(vf) else 0
            hi = vf[i + 1] if i + 1 < len(vf) else 0
            uc.reg_write(U.UC_ARM_REG_D0 + i // 2, lo | (hi << 32))
        try:
            uc.reg_write(U.UC_ARM_REG_FPSCR, 0)
        except Exception:
            pass
        self.trap = None
        try:
            uc.emu_start(case['entry'], MAGIC, count=limit)
        except UcError as e:
            return dict(status='UCERR', err=str(e), pc=uc.reg_read(U.UC_ARM_REG_PC))
        pc = uc.reg_read(U.UC_ARM_REG_PC)
        if self.trap:
            return dict(status='TRAP', pc=self.trap[1])
        if pc & ~1 != MAGIC:
            return dict(status='LIMIT', pc=pc)
        regs = [uc.reg_read(r) for r in UREGS]
        cpsr = uc.reg_read(U.UC_ARM_REG_CPSR)
        fl = [(cpsr >> 31) & 1, (cpsr >> 30) & 1, (cpsr >> 29) & 1, (cpsr >> 28) & 1, (cpsr >> 27) & 1, (cpsr >> 16) & 15]
        hashes = []
        for a, sz in case['hash']:
            data = uc.mem_read(a, sz)
            for p in range(0, sz, 4096):
                hashes.append(zlib.crc32(data[p:p + 4096]) & 0xffffffff)
        vfp = []
        if case.get('vfp'):
            for i in range(32):
                d = uc.reg_read(U.UC_ARM_REG_D0 + i)
                vfp += [d & 0xffffffff, d >> 32]
            vfp = vfp[:len(case['vfp'])]
        return dict(status='OK', regs=regs, flags=fl, hashes=hashes, vfp=vfp)


# ---------------------------------------------------------------- state generation
_MEMPOOL = {}


def rand_mem(rng, size):
    """random pointer-rich memory; images are drawn from a small cached pool for speed"""
    pool = _MEMPOOL.setdefault(size, [])
    if len(pool) < 12:
        pool.append(_rand_mem(random.Random(rng.getrandbits(32)), size))
        return pool[-1]
    return pool[rng.randrange(len(pool))]


def _rand_mem(rng, size):
    out = bytearray(size)
    for o in range(0, size, 4):
        k = rng.random()
        if k < 0.45:
            w = SCRATCH + 0x2000 + (rng.randrange(0, SCRATCH_SZ - 0x4000) & ~3)
        elif k < 0.7:
            w = rng.randrange(0, 64)
        else:
            w = rng.getrandbits(32)
        struct.pack_into('<I', out, o, w)
    return bytes(out)


def rand_reg(rng, k=None):
    k = rng.random() if k is None else k
    if k < 0.65:
        return SCRATCH + 0x8000 + rng.randrange(-0x800, 0x800) * 4 + rng.choice((0, 0, 0, 1, 2, 3))
    if k < 0.75:
        return rng.randrange(0, 40)
    if k < 0.85:
        return rng.choice((0, 1, 0xffffffff, 0x80000000, 0x7fffffff, 31, 32, 33, 0xff, 0x100, 0xffff, 0x8000))
    return rng.getrandbits(32)


def make_case(rng, entry, synth=None, vfp_n=0, sp_off=None):
    regs = [rand_reg(rng) for _ in range(13)]
    sp = STACK + STACK_SZ // 2 + (rng.randrange(0, 64) * 8 if sp_off is None else sp_off)
    regs += [sp, MAGIC | 1]
    flags = [rng.getrandbits(1) for _ in range(5)] + [rng.getrandbits(4)]
    regions = [(SCRATCH, rand_mem(rng, SCRATCH_SZ)), (STACK, rand_mem(rng, STACK_SZ)), (LOW, rand_mem(rng, LOW_SZ))]
    if synth:
        regions.append(synth)
    hashes = [(SCRATCH, SCRATCH_SZ), (STACK, STACK_SZ), (LOW, LOW_SZ)]
    vfp = [rng.getrandbits(32) for _ in range(vfp_n)] if vfp_n else None
    return dict(entry=entry, regs=regs, flags=flags, regions=regions, hash=hashes, vfp=vfp)


def write_cases(path, cases, seg1_hash):
    with open(path, 'wb') as fh:
        fh.write(struct.pack('<II', 0x31545247, len(cases)))
        for c in cases:
            fh.write(struct.pack('<I', c['entry']))
            fh.write(struct.pack('<16I', *(c['regs'] + [0])))
            fh.write(struct.pack('<6I', *c['flags']))
            fh.write(struct.pack('<I', TLS))
            fh.write(struct.pack('<I', len(c['regions'])))
            for a, d in c['regions']:
                fh.write(struct.pack('<II', a, len(d)))
                fh.write(d)
            hs = c['hash'] + ([seg1_hash] if seg1_hash else [])
            fh.write(struct.pack('<I', len(hs)))
            for a, sz in hs:
                fh.write(struct.pack('<II', a, sz))
            v = c.get('vfp') or []
            fh.write(struct.pack('<I', len(v)))
            fh.write(struct.pack('<%dI' % len(v), *v))


def run_driver(exe, elf, casefile, ncases, timeout=600):
    """returns dict idx -> parsed result (handles crashes by restarting after the crashing case)"""
    res = {}
    start = 0
    while start < ncases:
        try:
            p = subprocess.run([exe, elf, casefile, str(start)], capture_output=True, text=True, timeout=timeout)
            out = p.stdout
        except subprocess.TimeoutExpired as e:
            out = e.stdout.decode() if isinstance(e.stdout, bytes) else (e.stdout or '')
            last = max([int(l.split()[0]) for l in out.splitlines() if l.strip()] + [start - 1])
            res[last + 1] = dict(status='TIMEOUT')
            start = last + 2
            continue
        last = start - 1
        crashed = False
        for line in out.splitlines():
            t = line.split()
            if not t:
                continue
            idx = int(t[0])
            last = idx
            if t[1] in ('CRASH', 'HANG'):
                res[idx] = dict(status=t[1], code=t[2])
                crashed = True
                break
            regs = [int(x, 16) for x in t[3:18]]
            fl = [int(x) for x in t[18:23]] + [int(t[23], 16)]
            bar = t.index('|')
            hashes = [int(x, 16) for x in t[24:bar]]
            vf = [int(x, 16) for x in t[bar + 1:]]
            res[idx] = dict(status=t[1], addr=int(t[2], 16), regs=regs, flags=fl, hashes=hashes, vfp=vf[:-1])
        if not crashed:
            if last < ncases - 1:
                res[last + 1] = dict(status='DIED', err=p.stderr[-300:])
                start = last + 2
            else:
                break
        else:
            start = last + 1 if last + 1 > start else start + 1
            if last + 1 <= start - 1:
                start += 1
    return res


def compare(u, cres, cmp_flags, nregs=15):
    if cres.get('status') != 'OK':
        return 'C:%s %s' % (cres.get('status'), '%08x' % cres['addr'] if 'addr' in cres else cres.get('code', ''))
    diffs = []
    for i in range(nregs):
        if u['regs'][i] != cres['regs'][i]:
            diffs.append('r%d u=%08x c=%08x' % (i, u['regs'][i], cres['regs'][i]))
    if cmp_flags:
        names = 'NZCVQ'
        for i in range(5):
            if u['flags'][i] != cres['flags'][i]:
                diffs.append('%s u=%d c=%d' % (names[i], u['flags'][i], cres['flags'][i]))
        if u['flags'][5] != cres['flags'][5]:
            diffs.append('GE u=%x c=%x' % (u['flags'][5], cres['flags'][5]))
    if u['hashes'] != cres['hashes']:
        bad = [i for i, (a, b) in enumerate(zip(u['hashes'], cres['hashes'])) if a != b]
        diffs.append('mem pages %s' % bad[:6])
    if u.get('vfp') and cres.get('vfp') and u['vfp'] != cres['vfp'][:len(u['vfp'])]:
        bad = [i for i, (a, b) in enumerate(zip(u['vfp'], cres['vfp'])) if a != b]
        diffs.append('vfp s%s' % bad[:6])
    return '; '.join(diffs)


def compile_exe(gcc, sources, exe, extra=(), opt='-O1', jobs=16):
    """compile sources into objects in parallel (cached by mtime) and link"""
    os.makedirs(BUILD, exist_ok=True)
    objs = []
    procs = []
    inc = ['-I', os.path.join(PORT, 'runtime'), '-I', GEN]
    flags = [opt, '-w', '-fwrapv', '-fno-strict-aliasing'] + list(extra) + inc
    errors = []
    for src in sources:
        obj = os.path.join(BUILD, os.path.basename(os.path.dirname(src)) + '_' +
                           os.path.splitext(os.path.basename(src))[0] + opt.replace('-', '_') + '.o')
        objs.append(obj)
        if os.path.exists(obj) and os.path.getmtime(obj) > os.path.getmtime(src) and \
                os.path.getmtime(obj) > os.path.getmtime(os.path.join(PORT, 'runtime', 'guest.h')):
            continue
        while len([p for p in procs if p[0].poll() is None]) >= jobs:
            time.sleep(0.05)
        procs.append((subprocess.Popen([gcc, '-c', src, '-o', obj] + flags, stdout=subprocess.PIPE,
                                       stderr=subprocess.STDOUT, text=True), src))
    for p, src in procs:
        out, _ = p.communicate()
        if p.returncode != 0:
            errors.append((src, out[-3000:]))
    if errors:
        return errors
    r = subprocess.run([gcc, '-o', exe] + objs, capture_output=True, text=True)
    if r.returncode != 0:
        return [('link', r.stdout + r.stderr)]
    return []


# ---------------------------------------------------------------- insn fuzz
FUZZ_OK = set()


def fuzz_supported(ins, thumb):
    """filter random encodings: integer, no pc/sp operands, no branches/system/exclusive/unpredictable."""
    import ops_int
    n = ins.insn_name()
    if n.startswith('v') or n.startswith('f') or n in ('it', 'b', 'bl', 'blx', 'bx', 'cbz', 'cbnz', 'tbb', 'tbh', 'svc', 'udf', 'bkpt',
                                  'mrc', 'mcr', 'mrc2', 'mcr2', 'mrrc', 'mcrr', 'mrrc2', 'mcrr2', 'cdp', 'cdp2',
                                  'ldc', 'stc', 'ldc2', 'stc2', 'ldc2l', 'stc2l', 'ldcl', 'stcl', 'msr', 'mrs', 'cps',
                                  'setend', 'srsda', 'srsdb', 'srsia', 'srsib', 'rfeda', 'rfedb', 'rfeia', 'rfeib',
                                  'hvc', 'smc', 'eret', 'clrex', 'dmb', 'dsb', 'isb', 'sev', 'wfe', 'wfi', 'yield',
                                  'hint', 'dbg', 'nop', 'pld', 'pldw', 'pli', 'subs', 'ldm', 'stm', 'ldmda', 'ldmdb',
                                  'ldmib', 'stmda', 'stmdb', 'stmib', 'push', 'pop', 'ldrt', 'strt', 'ldrbt', 'strbt',
                                  'ldrht', 'strht', 'ldrsbt', 'ldrsht', 'crc32b', 'crc32h', 'crc32w', 'crc32cb',
                                  'crc32ch', 'crc32cw', 'sha1c', 'aese', 'swp', 'swpb', 'bxj', 'blxns', 'bxns', 'sg',
                                  'tt', 'ttt', 'tta', 'ttat', 'lda', 'ldab', 'ldah', 'stl', 'stlb', 'stlh', 'hlt'):
        return False
    if n.startswith('ldrex') or n.startswith('strex') or n.startswith('ldaex') or n.startswith('stlex'):
        return False
    try:
        rr, ww = ins.regs_access()
    except Exception:
        return False
    for r in list(rr) + list(ww):
        if r in (CA.ARM_REG_PC, CA.ARM_REG_SP):
            return False
        if r not in range(CA.ARM_REG_R0, CA.ARM_REG_R12 + 1) and r not in (CA.ARM_REG_R0,) and \
                r not in (CA.ARM_REG_APSR, CA.ARM_REG_APSR_NZCV, CA.ARM_REG_CPSR, CA.ARM_REG_ITSTATE):
            if r not in (CA.ARM_REG_LR,):
                return False
    for o in ins.operands:
        if o.type == CA.ARM_OP_REG and o.reg in (CA.ARM_REG_PC, CA.ARM_REG_SP, CA.ARM_REG_LR):
            return False
        if o.type == CA.ARM_OP_MEM and (o.mem.base in (CA.ARM_REG_PC, CA.ARM_REG_SP, CA.ARM_REG_LR) or
                                        o.mem.index in (CA.ARM_REG_PC, CA.ARM_REG_SP, CA.ARM_REG_LR)):
            return False
        if o.type not in (CA.ARM_OP_REG, CA.ARM_OP_IMM, CA.ARM_OP_MEM):
            return False
    # unpredictable: writeback with Rt == Rn, ldrd/strd odd/overlap, long multiply RdLo==RdHi
    regs = [o.reg for o in ins.operands if o.type == CA.ARM_OP_REG]
    mems = [o for o in ins.operands if o.type == CA.ARM_OP_MEM]
    if mems and (ins.writeback or ins.post_index):
        if mems[0].mem.base in regs:
            return False
        if mems[0].mem.index and mems[0].mem.index == mems[0].mem.base:
            return False
    if n in ('ldrd', 'strd') and not thumb:
        r0 = regs[0] - CA.ARM_REG_R0
        if r0 & 1 or r0 == 14:
            return False
    if n == 'ldrd' and regs[0] == regs[1]:
        return False
    if n in ('umull', 'smull', 'umlal', 'smlal', 'umaal', 'smlalbb', 'smlalbt', 'smlaltb', 'smlaltt', 'smlald',
             'smlaldx', 'smlsld', 'smlsldx') and regs[0] == regs[1]:
        return False
    if mems and not thumb and mems[0].mem.index and mems[0].mem.index == mems[0].mem.base and ins.writeback:
        return False
    # ARM register-shifted register forms with pc are excluded already
    return True


def gen_fuzz_funcs(rng, nfuncs, per_func_insns, arm=False):
    mt = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    mt.detail = True
    ma = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    ma.detail = True
    code = bytearray()
    funcs = []
    names = collections.Counter()
    base = SYNTH
    while len(funcs) < nfuncs:
        start = base + len(code)
        if arm:
            while len(code) % 4:
                code += b'\0'
            start = base + len(code)
        body = bytearray()
        k = 0
        tries = 0
        while k < per_func_insns and tries < 20000:
            tries += 1
            if arm:
                w = rng.getrandbits(32)
                if rng.random() < 0.8:
                    w = (w & 0x0fffffff) | (14 << 28)
                if (w >> 28) == 15:
                    continue
                b = struct.pack('<I', w)
                lst = list(ma.disasm(b, start + len(body), 1))
                if not lst or not fuzz_supported(lst[0], False):
                    continue
                body += b
                names[lst[0].insn_name()] += 1
                k += 1
                continue
            # thumb: occasionally an IT block
            if rng.random() < 0.12:
                firstcond = rng.randrange(0, 14)
                cnt = rng.randrange(1, 5)
                mask_bits = [rng.getrandbits(1) for _ in range(cnt - 1)]
                fc0 = firstcond & 1
                mask = 0
                for i, bt in enumerate(mask_bits):
                    mask |= ((fc0 if bt else fc0 ^ 1) << (3 - i))
                mask |= 1 << (4 - cnt)
                it = 0xbf00 | (firstcond << 4) | mask
                seq = bytearray(struct.pack('<H', it))
                ok = True
                for j in range(cnt):
                    for _t in range(2000):
                        cand = rand_thumb(rng)
                        trial = seq + cand + b'\x70\x47' * 4
                        lst = list(mt.disasm(bytes(trial), start + len(body), 2 + j))
                        if len(lst) < 2 + j:
                            continue
                        last = lst[1 + j]
                        if last.size != len(cand) or not fuzz_supported(last, True):
                            continue
                        seq += cand
                        break
                    else:
                        ok = False
                        break
                if not ok:
                    continue
                lst = list(mt.disasm(bytes(seq), start + len(body)))
                if len(lst) != cnt + 1:
                    continue
                body += seq
                names['IT'] += 1
                for x in lst[1:]:
                    names[x.insn_name()] += 1
                k += cnt
                continue
            cand = rand_thumb(rng)
            lst = list(mt.disasm(bytes(cand), start + len(body), 1))
            if not lst or lst[0].size != len(cand) or not fuzz_supported(lst[0], True):
                continue
            body += cand
            names[lst[0].insn_name()] += 1
            k += 1
        body += (b'\x1e\xff\x2f\xe1' if arm else b'\x70\x47')
        code += body
        funcs.append(start | (0 if arm else 1))
    return funcs, bytes(code), names


def rand_thumb(rng):
    if rng.random() < 0.35:
        while True:
            h = rng.getrandbits(16)
            if (h >> 11) not in (0x1d, 0x1e, 0x1f) and (h >> 12) != 0xd and (h >> 11) != 0x1c:
                return struct.pack('<H', h)
    while True:
        h1 = rng.getrandbits(16)
        if (h1 >> 11) in (0x1d, 0x1e, 0x1f):
            # bias away from coprocessor space (0xEC00-0xEFFF, 0xFC00-0xFFFF)
            if (h1 & 0xEC00) == 0xEC00 and rng.random() < 0.9:
                continue
            return struct.pack('<HH', h1, rng.getrandbits(16))


class SynthImage(Image):
    """eboot image with an extra synthetic code segment"""

    def __init__(self, base_im, addr, code):
        self.__dict__.update(base_im.__dict__)
        from elfload import Segment
        self.segs = list(base_im.segs) + [Segment(addr, code, len(code), 5)]
        self.syn = (addr, addr + len(code))

    def is_ro(self, a):
        return Image.is_ro(self, a) or self.syn[0] <= a < self.syn[1]

    def is_text(self, a):
        return Image.is_text(self, a) or self.syn[0] <= a < self.syn[1]


def cmd_insn(args):
    from cfg import Decoder, CFGBuilder
    from translate import Translator
    import main as recomp_main
    gcc = find_gcc()
    rng = random.Random(args.seed)
    im = Image()
    results = collections.Counter()
    fails = []
    per_name = collections.defaultdict(lambda: [0, 0])
    modes = ['thumb', 'arm'] if args.arm else ['thumb']
    if args.arm_only:
        modes = ['arm']
    for mode in modes:
        funcs, code, names = gen_fuzz_funcs(rng, args.n_funcs, args.insns, arm=(mode == 'arm'))
        sim = SynthImage(im, SYNTH, code)
        dec = Decoder(sim)
        cb = CFGBuilder(sim, dec, {}, {})
        fmap = {f & ~1: bool(f & 1) for f in funcs}
        cb.strong = dict(fmap)
        tr = Translator(sim, fmap, {}, cb, test_mode=True)
        out = os.path.join(BUILD, 'insn_' + mode)
        os.makedirs(out, exist_ok=True)
        chunks = []
        fobjs = {}
        for f in funcs:
            lines, fo, em = tr.translate(f & ~1, bool(f & 1))
            chunks.append('\n'.join(lines))
            fobjs[f] = (fo, em)
        src = os.path.join(out, 'synth.c')
        with open(src, 'w') as fh:
            fh.write('#include "gen.h"\n' + '\n\n'.join(chunks) + '\n')
        recomp_main.emit_support(out, fmap, {})
        # gen.h includes funcs.h from out dir: compile with -I out first
        exe = os.path.join(out, 'insn_test.exe')
        errs = compile_exe(gcc, [src, os.path.join(out, 'func_table.c'), os.path.join(HERE, 'driver.c'),
                                 os.path.join(PORT, 'runtime', 'rt_stub.c')], exe,
                           extra=['-I', out], opt='-O1')
        if errs:
            for s, e in errs:
                print('COMPILE ERROR', s, e[:3000])
            return
        cases = []
        for f in funcs:
            for _ in range(args.per):
                cases.append(make_case(rng, f, synth=(SYNTH, code)))
        cf = os.path.join(out, 'cases.bin')
        write_cases(cf, cases, None)
        cres = run_driver(exe, im.path, cf, len(cases))
        ur = UcRunner(sim, synth=(SYNTH, code))
        for i, cs in enumerate(cases):
            u = ur.run(cs)
            fo, em = fobjs[cs['entry']]
            insn_names = sorted(set(x.name for x in fo.insns.values() if x))
            if u['status'] != 'OK':
                results['skip_' + u['status']] += 1
                continue
            d = compare(u, cres.get(i, dict(status='NORESULT')), True, nregs=13)
            if d:
                results['fail'] += 1
                if len(fails) < args.show:
                    fails.append((mode, cs, d, [repr(fo.insns[a]) for a in sorted(fo.insns)]))
                for nm in insn_names:
                    per_name[nm][1] += 1
            else:
                results['pass'] += 1
                for nm in insn_names:
                    per_name[nm][0] += 1
        print('[%s] encodings: %d distinct mnemonics; results %s' % (mode, len(names), dict(results)))
    for mode, cs, d, listing in fails:
        print('---- FAIL (%s) entry %08x: %s' % (mode, cs['entry'], d))
        print('     regs in: %s flags %s' % (' '.join('%08x' % r for r in cs['regs'][:13]), cs['flags']))
        for l in listing:
            print('     ', l)
    suspicious = sorted(((v[1] / (v[0] + v[1]), k, v) for k, v in per_name.items() if v[1]), reverse=True)
    print('mnemonics most associated with failures:', [(k, v) for r, k, v in suspicious[:25]])
    summary = dict(results)
    summary['per_mnemonic'] = {k: v for k, v in per_name.items()}
    with open(os.path.join(BUILD, 'insn_results_%s.json' % ('arm' if args.arm_only else 'thumb' if not args.arm else 'both')), 'w') as fh:
        json.dump(summary, fh)
    return results


# ---------------------------------------------------------------- real functions
_UC = None
_UC_LIMIT = 0


def _uc_init(limit):
    global _UC, _UC_LIMIT
    from discover import load_imports
    im = Image()
    _UC = UcRunner(im, imports=load_imports(im))
    _UC_LIMIT = limit


def _uc_run(cs):
    return _UC.run(cs, limit=_UC_LIMIT)

def cmd_func(args):
    from discover import load_imports
    gcc = find_gcc()
    gen = GEN
    st = json.load(open(os.path.join(gen, 'recomp_stats.json')))
    im = Image()
    imports = load_imports(im)
    srcs = sorted(os.path.join(gen, f) for f in os.listdir(gen) if f.endswith('.c'))
    exe = os.path.join(BUILD, 'func_test_%s.exe' % os.path.basename(os.path.normpath(gen)))
    t = time.time()
    errs = compile_exe(gcc, srcs + [os.path.join(HERE, 'driver.c'), os.path.join(PORT, 'runtime', 'rt_stub.c')], exe,
                       opt=args.opt)
    if errs:
        for s, e in errs[:5]:
            print('COMPILE ERROR', s, e[:2000])
        return
    print('compiled in %.1fs' % (time.time() - t))
    rng = random.Random(args.seed)
    fl = st['funcs']
    cand = sorted(int(a, 16) for a, v in fl.items() if (v['leaf'] or not args.leaf_only) and v['unsup'] == 0 and
                  v['bad'] == 0)
    if args.addrs:
        cand = [int(x, 16) for x in args.addrs.split(',')]
    if args.range:
        lo, hi = [int(x, 16) for x in args.range.split('-')]
        cand = sorted(int(a, 16) for a, v in fl.items() if lo <= int(a, 16) < hi and v['unsup'] == 0)
    rng.shuffle(cand)
    cand = cand[:args.limit]
    cases = []
    for a in cand:
        th = fl['%08x' % a]['thumb']
        for _ in range(args.per):
            cases.append(make_case(rng, a | (1 if th else 0), vfp_n=64))
    seg1 = im.segs[1]
    seg1_hash = (seg1.vaddr, (seg1.memsz + 0xfff) & ~0xfff)
    for c in cases:
        c['hash'] = c['hash'] + [seg1_hash]
    # 1) reference run in unicorn (parallel); only terminating cases go to the C side
    t = time.time()
    import multiprocessing as mp
    with mp.Pool(args.jobs, initializer=_uc_init, initargs=(args.max_insns,)) as pool:
        ures = pool.map(_uc_run, cases, chunksize=8)
    print('unicorn %.1fs' % (time.time() - t))
    res = collections.Counter()
    keep = []
    for cs, u in zip(cases, ures):
        if u['status'] == 'OK' or u['status'] == 'TRAP':
            keep.append((cs, u))
        else:
            res['skip_' + u['status']] += 1
    cf = os.path.join(BUILD, 'func_cases.bin')
    write_cases(cf, [cs for cs, u in keep], None)
    t = time.time()
    cres = run_driver(exe, im.path, cf, len(keep), timeout=120)
    print('C side %.1fs' % (time.time() - t))
    fpass = collections.defaultdict(lambda: [0, 0])
    fails = []
    for i, (cs, u) in enumerate(keep):
        c = cres.get(i, dict(status='NORESULT'))
        a = cs['entry'] & ~1
        if u['status'] == 'TRAP':
            if c.get('status') == 'TRAP':
                res['both_trap'] += 1
            else:
                res['skip_uc_trap'] += 1
            continue
        if c.get('status') in ('MISSING',):
            res['skip_C_MISSING'] += 1
            continue
        d = compare(u, c, False)
        if d:
            res['fail'] += 1
            fpass[a][1] += 1
            if len(fails) < args.show:
                fails.append((a, d, cs))
        else:
            res['pass'] += 1
            fpass[a][0] += 1
    nf_tested = len(fpass)
    nf_pass = sum(1 for v in fpass.values() if v[1] == 0)
    print('cases:', dict(res))
    print('functions with >=1 comparable case: %d, all-pass: %d (%.1f%%)' % (
        nf_tested, nf_pass, 100.0 * nf_pass / max(1, nf_tested)))
    for a, d, cs in fails:
        print('FAIL f_%08x: %s' % (a, d))
    out = dict(cases=dict(res), functions_tested=nf_tested, functions_all_pass=nf_pass,
               failing=sorted('%08x' % a for a, v in fpass.items() if v[1]))
    with open(os.path.join(BUILD, 'func_results_%s.json' % ('leaf' if args.leaf_only else 'all')), 'w') as fh:
        json.dump(out, fh)


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest='cmd')
    a = sp.add_parser('insn')
    a.add_argument('--n-funcs', type=int, default=300)
    a.add_argument('--insns', type=int, default=6)
    a.add_argument('--per', type=int, default=6)
    a.add_argument('--arm', action='store_true', help='also ARM mode')
    a.add_argument('--arm-only', action='store_true')
    a.add_argument('--seed', type=int, default=1)
    a.add_argument('--show', type=int, default=15)
    b = sp.add_parser('func')
    b.add_argument('--leaf-only', action='store_true')
    b.add_argument('--limit', type=int, default=2000)
    b.add_argument('--per', type=int, default=3)
    b.add_argument('--seed', type=int, default=1)
    b.add_argument('--show', type=int, default=30)
    b.add_argument('--addrs', default=None)
    b.add_argument('--vfp', action='store_true')
    b.add_argument('--range', default=None, help='hexlo-hexhi: all functions in this address range')
    b.add_argument('--opt', default='-O1')
    b.add_argument('--max-insns', type=int, default=2000000)
    b.add_argument('--jobs', type=int, default=12)
    args = ap.parse_args()
    if args.cmd == 'insn':
        cmd_insn(args)
    elif args.cmd == 'func':
        cmd_func(args)
    else:
        ap.print_help()


if __name__ == '__main__':
    main()
