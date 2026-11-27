"""Collect distinct Thumb VFP/NEON encodings from the eboot -> encodings.json (hex, mnemonic, op_str, form, count)."""
import json, os, sys, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import inventory as inv
from capstone import CS_MODE_THUMB
text = inv.load_text()
insns, total = inv.sweep(text, CS_MODE_THUMB)
cnt = collections.Counter()
info = {}
for a, sz, mn, op, b in insns:
    h = b.hex()
    cnt[h] += 1
    info.setdefault(h, (mn, op, mn + ' ' + inv.norm_ops(op), a))
out = [{'hex': h, 'mn': v[0], 'op': v[1], 'form': v[2], 'addr': v[3], 'count': cnt[h]} for h, v in info.items()]
json.dump(out, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'encodings.json'), 'w'))
print(len(out), 'distinct encodings,', len(set(o['form'] for o in out)), 'forms')
