# Portions derived from Vita3K (https://github.com/Vita3K/Vita3K)
# Copyright (C) Vita3K team, licensed GPL-2.0-or-later. The GXP header layout and field names follow Vita3K (vita3k/gxm/include/gxm/types.h, SceGxmProgram).
# This file is distributed under GPL-2.0-or-later (see LICENSE and THIRD_PARTY_NOTICES.md).
"""GXP (SceGxmProgram) parser. Written from public format docs / Vita3K as reference only."""
import struct
from dataclasses import dataclass, field

CAT = ['attribute', 'uniform', 'sampler', 'aux', 'ubuf']
PTYPE = ['F32', 'F16', 'C10', 'U32', 'S32', 'U16', 'S16', 'U8', 'S8', 'AGG']
SEM = ['NONE','ATTR','BCOL','BINORMAL','BLENDINDICES','BLENDWEIGHT','COLOR','DIFFUSE','FOGCOORD','NORMAL',
       'POINTSIZE','POSITION','SPECULAR','TANGENT','TEXCOORD','INDEX','INSTANCE']
F_FRAGMENT=1; F_DISCARD=1<<3; F_DEPTH=1<<4; F_SPRITE=1<<5; F_NATIVECOLOR=1<<6; F_FRAGCOLOR=1<<7
F_INDEX=1<<17; F_INSTANCE=1<<18

@dataclass
class Param:
    name: str; category: str; ptype: str; ncomp: int; container: int; semantic: str; sem_index: int
    array_size: int; res_index: int; raw_sem: int = 0

@dataclass
class Gxp:
    data: bytes
    is_fragment: bool = False
    flags: int = 0
    params: list = field(default_factory=list)
    containers: dict = field(default_factory=dict)   # index -> (base_sa, size_in_f32)
    literals: list = field(default_factory=list)     # (offset, float)
    ubufs: list = field(default_factory=list)        # (reside, ldst_base_offset, ldst_base_value)
    dep_samplers: list = field(default_factory=list) # (resource_index_layout_offset, sa_offset)
    tb_dep_samplers: list = field(default_factory=list)
    code: bytes = b''
    sec_code: bytes = b''
    h: dict = field(default_factory=dict)
    vary: dict = field(default_factory=dict)
    literal_data: bytes = b''

def parse(d: bytes) -> Gxp:
    assert d[:4] == b'GXP\0'
    u32 = lambda o: struct.unpack_from('<I', d, o)[0]
    u16 = lambda o: struct.unpack_from('<H', d, o)[0]
    rel = lambda o: o + u32(o)          # offset fields are relative to themselves
    g = Gxp(d)
    h = g.h
    h['ver'] = (d[4], d[5], u16(6)); h['size'] = u32(8)
    g.flags = u32(0x14); g.is_fragment = bool(g.flags & 1)
    h['buffer_flags'] = u32(0x18); h['texunit_flags'] = (u32(0x1c), u32(0x20))
    pc = u32(0x24); h['param_count'] = pc
    h['pa_regs'] = u16(0x30); h['sa_regs'] = u16(0x32); h['temp1'] = u32(0x34); h['temp2'] = u16(0x38)
    h['phases'] = u16(0x3a); h['n_instr'] = u32(0x3c)
    h['scratch'] = u32(0x50); h['thread'] = u32(0x54); h['lit_buf'] = u32(0x58); h['data_buf'] = u32(0x5c)
    h['tex_buf'] = u32(0x60); h['default_ub'] = u32(0x64)
    code_off = rel(0x40); n = h['n_instr']
    g.code = d[code_off:code_off + n * 8]
    sec_n = u32(0x44); h['sec_n'] = sec_n
    if sec_n:
        so, se = rel(0x48), rel(0x4c)
        g.sec_code = d[so:so + sec_n * 8]
    # parameters
    po = rel(0x28) if u32(0x28) else 0
    for i in range(pc):
        p = po + 16 * i
        no = struct.unpack_from('<i', d, p)[0]
        nm = d[p + no:d.index(b'\0', p + no)].decode('latin1')
        b = d[p + 4]; cat = b & 15; ty = b >> 4
        b2 = d[p + 5]; nc = b2 & 15; ci = b2 >> 4
        sem = d[p + 6]; si = d[p + 7]
        g.params.append(Param(nm, CAT[cat] if cat < 5 else str(cat), PTYPE[ty] if ty < 10 else str(ty), nc, ci,
                              SEM[sem] if sem < len(SEM) else str(sem), si, u32(p + 8), u32(p + 12), sem))
    # containers
    co = rel(0x94)
    for i in range(u32(0x90)):
        ci, _, base, sz = struct.unpack_from('<HHHH', d, co + 8 * i)
        g.containers[ci] = (base, sz)
    lo = rel(0x74)
    for i in range(u32(0x70)):
        off, raw = struct.unpack_from('<II', d, lo + 8 * i)
        g.literals.append((off, raw))   # raw 32-bit pattern (may be non-float data)
    g.literal_data = d[rel(0x68):rel(0x68) + u32(0x58)] if u32(0x58) else b''
    uo = rel(0x7c)
    for i in range(u32(0x78)):
        g.ubufs.append(struct.unpack_from('<HHi', d, uo + 8 * i))
    do = rel(0x84)
    for i in range(u32(0x80)):
        g.dep_samplers.append(struct.unpack_from('<HH', d, do + 4 * i))
    to = rel(0x8c)
    for i in range(u32(0x88)):
        g.tb_dep_samplers.append(struct.unpack_from('<HH', d, to + 4 * i))
    vo = rel(0x2c) if u32(0x2c) else 0
    if vo:
        v = g.vary
        if g.is_fragment:
            v['out_type'] = PTYPE[d[vo + 10]] if d[vo+10] < 10 else d[vo+10]; v['out_ncomp'] = d[vo + 11]
            v['frag_out_start'] = d[vo + 8]
            v['count'] = u16(vo + 12)
        else:
            v['attrib_pa'] = struct.unpack_from('<Q', d, vo)[0]; v['untyped_pa'] = struct.unpack_from('<Q', d, vo + 8)[0]
        v['vo1'] = u32(vo + 16); v['vo2'] = u32(vo + 20); v['tc_fmt'] = u32(vo + 24)
        v['sem_index_off'] = u16(vo + 28); v['sem_inst_off'] = u16(vo + 30)
        v['off'] = vo
        # per-varying descriptors (frag inputs) follow the 32-byte block: vita3k frag_attribute_descriptor at vertex_outputs1
    return g

if __name__ == '__main__':
    import sys, glob, collections
    c = collections.Counter()
    for f in sorted(glob.glob('corpus/*.gxp')):
        g = parse(open(f, 'rb').read())
        c[('F' if g.is_fragment else 'V')] += 1
    print(c)

def frag_descriptors(g):
    """Fragment varying descriptors: list of dict(attribute_info, resource_index, size, component_info)"""
    d = g.data
    out = []
    if not g.is_fragment or 'off' not in g.vary: return out
    vo = g.vary['off']
    base = vo + 16   # address of vertex_outputs1 field; offset relative to it
    desc = base + struct.unpack_from('<I', d, base)[0]
    for i in range(g.vary['count']):
        a, r, s, c = struct.unpack_from('<IIII', d, desc + 16 * i)
        out.append(dict(attribute_info=a, resource_index=r, size=s, component_info=c))
    return out
