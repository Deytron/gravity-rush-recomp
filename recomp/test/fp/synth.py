"""Synthetic encoding sweep: random Thumb-2 VFP/NEON encodings that unicorn accepts -> synth.json (same schema as encodings.json).
usage: python synth.py [N=60000] [seed=1]   then   python fptest.py --synth synth.json
Also prints coverage gaps (valid in unicorn, but ops_fp.emit returns None)."""
import json, os, random, sys, collections
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fptest, inventory as inv
from fptest import *
N = int(sys.argv[1]) if len(sys.argv) > 1 else 60000
rnd = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
run = Runner()
cs = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
st = rand_state(rnd)
seen = collections.defaultdict(list)
for i in range(N):
    hi = rnd.choice([0xef, 0xff, 0xf9, 0xee, 0xed, 0xec, 0xef, 0xff, 0xff, 0xef])
    b = bytes([rnd.getrandbits(8), hi, rnd.getrandbits(8), rnd.getrandbits(8)])
    if hi in (0xf9,) and (b[0] & 0xf) == 15:
        continue
    try:
        run.run(b, st)
    except UcError:
        continue
    ins = list(cs.disasm(b, 0x1000))
    if not ins:
        mn, op = '?', ''
    else:
        mn, op = ins[0].mnemonic, ins[0].op_str
    if not mn.startswith('v'):
        continue
    form = mn + ' ' + inv.norm_ops(op)
    if len(seen[form]) < 8:
        seen[form].append({'hex': b.hex(), 'mn': mn, 'op': op, 'form': form, 'count': 1, 'addr': 0})
out = [e for v in seen.values() for e in v]
json.dump(out, open(os.path.join(HERE, 'synth.json'), 'w'))
gaps = collections.Counter()
for e in out:
    if ops_fp.emit(Insn(bytes.fromhex(e['hex']), 0x1000, e['mn'], e['op']), Em()) is None:
        gaps[e['form']] += 1
print(len(out), 'valid encodings in', len(seen), 'forms; coverage gaps:', len(gaps))
for f, c in sorted(gaps.items()):
    print('  GAP', f, c)
