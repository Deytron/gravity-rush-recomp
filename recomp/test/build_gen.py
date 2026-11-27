"""Compile every port/gen/*.c (+ rt_stub + driver) with gcc; writes test/build/compile_status.txt.
python recomp/test/build_gen.py [--opt -O1] [--cc path]"""
import argparse, os, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import difftest  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--opt', default='-O1')
    ap.add_argument('--cc', default=None)
    a = ap.parse_args()
    gcc = a.cc or difftest.find_gcc()
    gen = difftest.GEN
    srcs = sorted(os.path.join(gen, f) for f in os.listdir(gen) if f.endswith('.c'))
    t = time.time()
    tag = os.path.basename(os.path.normpath(gen))
    exe = os.path.join(difftest.BUILD, 'func_test_%s.exe' % tag)
    errs = difftest.compile_exe(gcc, srcs + [os.path.join(HERE, 'driver.c'),
                                             os.path.join(difftest.PORT, 'runtime', 'rt_stub.c')], exe, opt=a.opt)
    dt = time.time() - t
    os.makedirs(difftest.BUILD, exist_ok=True)
    stf = 'compile_status.txt' if tag == 'gen' else 'compile_status_%s.txt' % tag
    with open(os.path.join(difftest.BUILD, stf), 'w') as fh:
        if errs:
            fh.write('FAILED (%s, %s): %d units with errors\n' % (os.path.basename(gcc), a.opt, len(errs)))
            for s, e in errs[:10]:
                fh.write('%s:\n%s\n' % (s, e[:1500]))
        else:
            fh.write('OK: %d C files compiled + linked with %s %s -fwrapv in %.0fs (16 jobs); exe %s (%.1f MB)\n' % (
                len(srcs), gcc, a.opt, dt, exe, os.path.getsize(exe) / 1e6))
    print(open(os.path.join(difftest.BUILD, stf)).read())


if __name__ == '__main__':
    main()
