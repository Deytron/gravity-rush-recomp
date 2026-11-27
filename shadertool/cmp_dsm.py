"""Compare operand decode against Vita3K .dsm disassembly logs (reference only)."""
import glob, os, re, struct, collections, sys
import gxp as G, program
from translate import T, Unsupported
REF = '../../reverse/shaderlog/PCSA00011/eboot.bin/'
bank_pref = {'T': 'r', 'P': 'pa', 'O': 'o', 'S': 'sa', 'I': 'i', 'PR': 'p', 'K': 'c', 'IMM': '#'}
tok = re.compile('(?<![A-Za-z0-9_.])(r|pa|sa|o|i)([0-9]+)(?![0-9A-Za-z])')
tot = collections.Counter(); bad = collections.Counter(); examples = {}
for gf in sorted(glob.glob(REF + '*.gxp')):
    gb = open(gf, 'rb').read()
    dsm = open(gf[:-4] + '.dsm', encoding='utf8', errors='replace').read().splitlines()
    ref = collections.defaultdict(list)
    for ln in dsm:
        m = re.match(r'([0-9a-f]{16}): (.*)$', ln)
        if m: ref[int(m.group(1), 16)].append(m.group(2))
    g, t, stage = program.build(gb)
    C19 = g.containers.get(19)
    # run translate but capture per-instruction traces
    mine = collections.defaultdict(list)
    orig = T.do_inst
    def hook(self, w, orig=orig):
        self.trace = []
        try:
            orig(self, w)
        except Unsupported as e:
            mine[w].append(('ERR', str(e)))
            return
        mine[w].append(list(self.trace))
    T.do_inst = hook
    try:
        program.translate(gb)
    except Exception as e:
        print('translate fail', gf, e)
    T.do_inst = orig
    SW = 'xyzw012h?'
    def render(swz, mask):
        top = max([i for i in range(4) if mask & (1 << i)] or [0])
        out = ''
        for i in range(top + 1):
            out += (SW[swz[i]] if swz is not None else 'xyzw'[i]) if mask & (1 << i) else '-'
        return out
    full = re.compile('(?<![A-Za-z0-9_.])(r|pa|sa|o|i)([0-9]+)\.([xyzw012h?-]+)')
    for w, texts in ref.items():
        name = texts[0].split()[0] if texts[0] else ''
        if name in ('PHAS', 'NOP', 'SPEC', 'p0', 'p1', '', '!p0') or w not in mine: continue
        tot[name] += 1
        tr = mine[w][0]
        if tr and tr[0] == 'ERR':
            bad[name + ':ERR'] += 1; continue
        rset = set()
        for tx in texts:
            for pm in full.finditer(tx.split(' ', 1)[1] if ' ' in tx else ''):
                rset.add((pm.group(1), int(pm.group(2)), pm.group(3)))
        mset = set()
        for ent in tr:
            b = ent[1]
            if b in ('K', 'IMM', 'SPECIAL', 'G', 'PR'): continue
            if b == 'IDX': continue
            mset.add((bank_pref[b], ent[2], render(ent[3], ent[5])))
        missing = rset - mset
        if name.startswith('SMP'): missing = {m for m in missing if m[0] != 'sa'}
        if missing:
            bad[name] += 1
            examples.setdefault(name, []).append((gf[-20:-4], f'{w:016x}', texts[0], sorted(missing), sorted(mset)[:8]))
print('checked', sum(tot.values()), 'mismatch', sum(bad.values()))
for k in sorted(tot, key=lambda x: -tot[x]): print(k, tot[k], bad.get(k, 0), bad.get(k + ':ERR', 0))
for k, v in examples.items():
    for e in v[:4]: print(k, e)
