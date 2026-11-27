import glob, collections, program, gxp
from usse import *
res = collections.Counter(); ex = {}
for f in sorted(glob.glob('corpus/*.gxp')):
    gb = open(f, 'rb').read(); g = gxp.parse(gb)
    program.translate(gb)
    t = program.LAST
    written = {(TEMP, i) for i in ()}
    # prologue-initialised: PA (inputs), SA (uniforms), O when fb-fetch; treat PA/SA as initialised
    bad = set()
    wr = set()
    for kind, bank, idx, sec in t.rwlog[:t.n_prog_log]:
        if kind == 'W': wr.add((bank, idx))
        else:
            if bank in (TEMP, FPINTERNAL, OUTPUT) and (bank, idx) not in wr and not (bank == OUTPUT and g.is_fragment and g.flags & 0x80):
                bad.add((BANK_NAME[bank], idx))
    if bad:
        res['bad'] += 1; ex[f] = sorted(bad)[:6]
    else: res['ok'] += 1
print(dict(res))
for f, b in list(ex.items())[:25]: print(f[7:-4], 'F' if gxp.parse(open(f,'rb').read()).is_fragment else 'V', b)
