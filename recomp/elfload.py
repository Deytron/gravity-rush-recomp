"""ELF + SCE module_info parsing for the Vita eboot (ET_SCE_EXEC, fixed address)."""
import struct, os

PORT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
DEFAULT_ELF = os.path.normpath(os.path.join(PORT, '..', 'reverse', 'PCSA00011', 'eboot.bin.elf'))


class Segment:
    def __init__(self, vaddr, data, memsz, flags):
        self.vaddr, self.data, self.memsz, self.flags = vaddr, data, memsz, flags

    @property
    def end(self):
        return self.vaddr + self.memsz


class Image:
    def __init__(self, path=DEFAULT_ELF):
        self.path = path
        d = open(path, 'rb').read()
        self.raw = d
        assert d[:4] == b'\x7fELF'
        self.e_type = struct.unpack_from('<H', d, 16)[0]
        self.entry = struct.unpack_from('<I', d, 24)[0]
        phoff = struct.unpack_from('<I', d, 28)[0]
        phnum = struct.unpack_from('<H', d, 44)[0]
        self.segs = []
        for i in range(phnum):
            p_type, off, vaddr, paddr, filesz, memsz, flags, align = struct.unpack_from('<8I', d, phoff + 32 * i)
            if p_type == 1:
                self.segs.append(Segment(vaddr, d[off:off + filesz], memsz, flags))
        self.text = self.segs[0]
        self.text_start = self.text.vaddr
        self.text_end = self.text.vaddr + len(self.text.data)
        self._parse_modinfo()

    # ---- memory access ----
    def seg_of(self, a):
        for s in self.segs:
            if s.vaddr <= a < s.vaddr + len(s.data):
                return s
        return None

    def read(self, a, n):
        s = self.seg_of(a)
        if s is None or a + n > s.vaddr + len(s.data):
            return None
        o = a - s.vaddr
        return s.data[o:o + n]

    def u32(self, a):
        b = self.read(a, 4)
        return None if b is None else struct.unpack('<I', b)[0]

    def u16(self, a):
        b = self.read(a, 2)
        return None if b is None else struct.unpack('<H', b)[0]

    def u8(self, a):
        b = self.read(a, 1)
        return None if b is None else b[0]

    def cstr(self, a):
        s = self.seg_of(a)
        if not s:
            return None
        o = a - s.vaddr
        e = s.data.find(b'\0', o)
        return s.data[o:e].decode('latin1')

    def is_text(self, a):
        return self.text_start <= a < self.text_end

    def is_ro(self, a):
        """address in read-only (code/rodata) segment -> literal loads can be constant-folded"""
        return self.text_start <= a < self.text_end

    # ---- module info ----
    def _parse_modinfo(self):
        base = self.text.vaddr
        # module_info offset: ELF e_entry low bits? For ET_SCE_EXEC paddr of seg0 holds it; we know 0x480740.
        mi_off = None
        d = self.raw
        phoff = struct.unpack_from('<I', d, 28)[0]
        paddr0 = struct.unpack_from('<I', d, phoff + 12)[0]
        cand = [paddr0 & 0x3fffffff, self.entry - base if self.entry >= base else self.entry, 0x480740]
        for c in cand:
            if 0 < c < len(self.text.data) - 0x5c:
                attr, ver = struct.unpack_from('<HH', self.text.data, c)
                imp_top, imp_end = struct.unpack_from('<II', self.text.data, c + 44)
                if imp_top < imp_end < len(self.text.data):
                    mi_off = c
                    break
        assert mi_off is not None, 'module_info not found'
        t = self.text.data
        self.modinfo_addr = base + mi_off
        self.module_name = t[mi_off + 4:mi_off + 31].split(b'\0')[0].decode()
        (gp, exp_top, exp_end, imp_top, imp_end, nid, tls_start, tls_filesz, tls_memsz,
         mstart, mstop, exidx_top, exidx_end, extab_top, extab_end) = struct.unpack_from('<15I', t, mi_off + 32)
        self.module_start = base + mstart if mstart != 0xffffffff else None
        self.module_stop = base + mstop if mstop != 0xffffffff else None
        self.exidx = (base + exidx_top, base + exidx_end)
        self.extab = (base + extab_top, base + extab_end)
        self.tls = (tls_start, tls_filesz, tls_memsz)
        self.imports = []   # dicts: stub_addr, nid, library, library_nid, var
        o = imp_top
        while o < imp_end:
            size = struct.unpack_from('<H', t, o)[0]
            if size == 0x24:
                (sz, ver, attr, nfunc, nvar, unk, libnid, libname, fnids, fents, vnids, vents) = \
                    struct.unpack_from('<6H6I', t, o)
            elif size == 0x34:
                (sz, ver, attr, nfunc, nvar, ntls, r1, libnid, libname, r2, fnids, fents, vnids, vents, tnids, tents) = \
                    struct.unpack_from('<6H10I', t, o)
            else:
                raise ValueError('bad import entry size %#x at %#x' % (size, o))
            lib = self.cstr(libname) if libname else None
            for i in range(nfunc):
                self.imports.append(dict(stub_addr=self.u32(fents + 4 * i), nid=self.u32(fnids + 4 * i),
                                         library=lib, library_nid=libnid, var=False, name=None))
            for i in range(nvar):
                self.imports.append(dict(stub_addr=self.u32(vents + 4 * i), nid=self.u32(vnids + 4 * i),
                                         library=lib, library_nid=libnid, var=True, name=None))
            o += size
        self.exports = []
        o = exp_top
        while o < exp_end:
            (sz, ver, attr, nfunc, nvar, ntls, hi, hit, res, alt, libnid, libname, nids, ents) = \
                struct.unpack_from('<6H4B4I', t, o)
            for i in range(nfunc + nvar):
                self.exports.append(dict(nid=self.u32(nids + 4 * i), addr=self.u32(ents + 4 * i),
                                         var=i >= nfunc, library_nid=libnid,
                                         library=self.cstr(libname) if libname else None))
            o += sz

    def exidx_functions(self):
        """function start addresses (with no thumb info) from .ARM.exidx (prel31)."""
        out = []
        a, e = self.exidx
        while a + 8 <= e:
            w = self.u32(a)
            off = w & 0x7fffffff
            if off & 0x40000000:
                off -= 0x80000000
            out.append((a + off) & 0xffffffff)
            a += 8
        return out


if __name__ == '__main__':
    im = Image()
    print(im.module_name, hex(im.modinfo_addr), 'start', im.module_start and hex(im.module_start))
    print('imports', len(im.imports), 'exports', len(im.exports))
    for e in im.exports:
        print('  export', hex(e['nid']), hex(e['addr']), e['var'])
    ex = im.exidx_functions()
    print('exidx', len(ex), [hex(x) for x in ex[:5]])
    print([hex(x['stub_addr']) for x in im.imports[:4]])
