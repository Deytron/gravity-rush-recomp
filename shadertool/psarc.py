"""PSARC reader (tools only; never commit game files). Usage: psarc.py list|extract <archive> [outdir]"""
import struct, zlib, sys, os

class Psarc:
    def __init__(self, path):
        self.f = open(path, 'rb')
        h = self.f.read(32)
        (magic, vmaj, vmin, comp, toclen, entsz, nent, bsz, flags) = struct.unpack('>4sHH4sIIIII', h)
        assert magic == b'PSAR'
        self.comp, self.bsz, self.flags = comp, bsz, flags
        toc = self.f.read(toclen - 32)
        self.ents = []
        for i in range(nent):
            e = toc[i*entsz:(i+1)*entsz]
            idx = struct.unpack('>I', e[16:20])[0]
            size = int.from_bytes(e[20:25], 'big')
            off = int.from_bytes(e[25:30], 'big')
            self.ents.append((idx, size, off))
        bs = 2 if bsz <= 0x10000 else 3 if bsz <= 0x1000000 else 4
        raw = toc[nent*entsz:]
        self.bsizes = [int.from_bytes(raw[i:i+bs], 'big') for i in range(0, len(raw) - bs + 1, bs)]
        names = self.read(0).decode('utf8', 'replace').split('\n')
        self.names = names

    def read(self, i):
        idx, size, off = self.ents[i]
        self.f.seek(off)
        out = bytearray()
        b = idx
        while len(out) < size:
            csz = self.bsizes[b]; b += 1
            if csz == 0: csz = self.bsz
            blk = self.f.read(csz)
            want = min(self.bsz, size - len(out))
            if csz == want:      # stored uncompressed
                out += blk
            else:
                try: out += zlib.decompress(blk)
                except zlib.error: out += blk
        return bytes(out[:size])

if __name__ == '__main__':
    p = Psarc(sys.argv[2])
    if sys.argv[1] == 'list':
        for i, n in enumerate(p.names, 1): print(i, p.ents[i][1], n)
    else:
        out = sys.argv[3]
        for i, n in enumerate(p.names, 1):
            fn = os.path.join(out, n.lstrip('/')); os.makedirs(os.path.dirname(fn), exist_ok=True)
            open(fn, 'wb').write(p.read(i))
