"""print generated C for raw instruction bytes: python recomp/test/showc.py arm|thumb HEX"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from difftest import SynthImage, SYNTH
from elfload import Image
from cfg import Decoder, CFGBuilder
from translate import Translator
mode, hx = sys.argv[1], sys.argv[2]
code = bytes.fromhex(hx) + (b'\x1e\xff\x2f\xe1' if mode == 'arm' else b'\x70\x47')
sim = SynthImage(Image(), SYNTH, code)
th = mode != 'arm'
cb = CFGBuilder(sim, Decoder(sim), {}, {})
cb.strong = {SYNTH: th}
tr = Translator(sim, {SYNTH: th}, {}, cb, test_mode=True)
lines, f, em = tr.translate(SYNTH, th)
for a in sorted(f.insns): print('//', f.insns[a], f.insns[a].setflags)
print('\n'.join(lines))
