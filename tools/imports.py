import struct, sys, re, json, collections, os
P = os.environ.get('GR_ELF', 'eboot.bin.elf')
d = open(P, 'rb').read()
BASE, OFF = 0x81000000, 0x1000
def rd(fmt, va): return struct.unpack_from(fmt, d, OFF + va - BASE)
def cstr(va):
    o = OFF + va - BASE; return d[o:d.index(b'\0', o)].decode()
# names from db.yml (flat nid->name)
names = {}
for line in open(os.environ.get('VITA_HEADERS_DB', 'vita-headers/db.yml'), encoding='utf8'):
    m = re.match(r'\s+(\w+):\s*(0x[0-9A-Fa-f]{8})', line)
    if m: names[int(m.group(2), 16)] = m.group(1)
mi = BASE + 0x480740
name = d[OFF+0x480740+4:OFF+0x480740+31].split(b'\0')[0].decode()
gp, exp_top, exp_end, imp_top, imp_end = rd('<5I', mi + 0x20)
print('module', name, hex(imp_top), hex(imp_end))
out, va, stats = [], BASE + imp_top, collections.Counter()
while va < BASE + imp_end:
    size, = rd('<H', va)
    if size == 0x34:
        _, ver, flags, nf, nv, nt, _, lnid, lname, _, fn, fe, vn, ve, tn, te = rd('<6H10I', va)
    else:
        _, ver, flags, nf, nv, lnid, lname, fn, fe, vn, ve = rd('<4H7I', va)
    lib = cstr(lname)
    for i in range(nf):
        nid, = rd('<I', fn + 4*i); stub, = rd('<I', fe + 4*i)
        out.append(dict(lib=lib, lib_nid=hex(lnid), nid=hex(nid), stub=hex(stub), name=names.get(nid), var=False))
    for i in range(nv):
        nid, = rd('<I', vn + 4*i); ent, = rd('<I', ve + 4*i)
        out.append(dict(lib=lib, lib_nid=hex(lnid), nid=hex(nid), stub=hex(ent), name=names.get(nid), var=True))
    stats[lib] += nf + nv
    va += size
json.dump(out, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'meta', 'imports_raw.json'), 'w'), indent=1)
for lib, n in sorted(stats.items()): print(f'{lib:28s}{n:4d}  named {sum(1 for o in out if o["lib"]==lib and o["name"])}')
print('total', len(out), 'unnamed', sum(1 for o in out if not o['name']))
