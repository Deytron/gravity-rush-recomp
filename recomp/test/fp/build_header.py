"""Concatenate parts/*.h into port/runtime/guest_fp.h"""
import glob, os
H = os.path.dirname(os.path.abspath(__file__))
out = os.path.join(H, '..', '..', '..', 'runtime', 'guest_fp.h')
parts = sorted(glob.glob(os.path.join(H, 'parts', '*.h')))
body = ''.join(open(p, encoding='utf8').read().rstrip('\n') + '\n\n' for p in parts)
body = body.replace('#endif /* GUEST_FP_H */', '')
open(out, 'w', encoding='utf8', newline='\n').write(body + '#endif /* GUEST_FP_H */\n')
print('wrote', os.path.normpath(out), len(body))
