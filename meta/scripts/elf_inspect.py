#!/usr/bin/env python3
"""Deep static inspection of eboot.bin.elf (PCSA00011) for metadata cross-verification."""

import os
import struct
import json
import yaml
from elftools.elf.elffile import ELFFile
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB

ELF_PATH = os.environ.get("GR_ELF", "eboot.bin.elf")  # your own decrypted eboot ELF
META_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
DB_PATH = os.path.join(META_DIR, "db.yml")


def main():
    with open(ELF_PATH, "rb") as f:
        data = f.read()
        f.seek(0)
        elf = ELFFile(f)
        seg0, seg1, seg2 = elf.get_segment(0), elf.get_segment(1), elf.get_segment(2)

    base0 = seg0["p_vaddr"]
    seg0_filesz = seg0["p_filesz"]
    seg0_memsz = seg0["p_memsz"]
    base1 = seg1["p_vaddr"]
    seg1_filesz = seg1["p_filesz"]
    seg1_memsz = seg1["p_memsz"]

    def read_va(va, n):
        for s in (seg0, seg1):
            base = s["p_vaddr"]
            if base <= va < base + s["p_filesz"]:
                off = s["p_offset"] + (va - base)
                avail = s["p_filesz"] - (va - base)
                if avail >= n:
                    return data[off : off + n]
                return data[off : off + avail] + b"\x00" * (n - avail)
            if base <= va < base + s["p_memsz"]:
                return b"\x00" * n
        raise ValueError(f"Unmapped VA {va:#x}")

    def read_u32(va):
        return struct.unpack("<I", read_va(va, 4))[0]

    def read_s32(va):
        return struct.unpack("<i", read_va(va, 4))[0]

    def read_cstr(va):
        if va == 0:
            return None
        b = read_va(va, 256)
        return b.split(b"\x00", 1)[0].decode("utf-8", "replace")

    print(f"seg0: {base0:#010x}..{base0+seg0_filesz:#010x} (memsz {seg0_memsz:#x}, end {base0+seg0_memsz:#010x})")
    print(f"seg1: {base1:#010x}..{base1+seg1_filesz:#010x} (memsz {seg1_memsz:#x}, end {base1+seg1_memsz:#010x})")

    mi_va = base0 + elf.header["e_entry"]
    mi = read_va(mi_va, 0x5C)
    attr, ver0, ver1, name_b, infover = struct.unpack_from("<HBB27sB", mi, 0)
    (
        res,
        ent_top,
        ent_end,
        stub_top,
        stub_end,
        fp,
        tls_top,
        tls_fsz,
        tls_msz,
        start_e,
        stop_e,
        exidx_top,
        exidx_end,
        extab_top,
        extab_btm,
    ) = struct.unpack_from("<15I", mi, 0x20)

    modname = name_b.split(b"\x00", 1)[0].decode("ascii", "replace")
    print(f"\n=== SceModuleInfo @ {mi_va:#010x} ===")
    print(f"  modname={modname!r} attr={attr:#x} ver={ver0}.{ver1} infover={infover} fp={fp:#010x}")
    print(f"  start_entry={start_e:#x} -> VA={base0+start_e:#010x}")
    print(f"  stop_entry={stop_e:#x}")
    print(f"  tls: VA={base0+tls_top:#010x} filesz={tls_fsz:#x} memsz={tls_msz:#x}")
    print(f"  ent: {base0+ent_top:#010x}..{base0+ent_end:#010x}")
    print(f"  stub: {base0+stub_top:#010x}..{base0+stub_end:#010x}")
    print(f"  exidx: {base0+exidx_top:#010x}..{base0+exidx_end:#010x} ({(exidx_end-exidx_top)//8} entries)")
    print(f"  extab: {base0+extab_top:#010x}..{base0+extab_btm:#010x} ({extab_btm-extab_top:#x} bytes)")

    # Exports
    print("\n=== Exports ===")
    ent = read_va(base0 + ent_top, 0x20)
    esz, aux, ever, eattr, enfunc, envar, entls, hi, hitls, r2, nalt, lib_nid, libname_va, nid_t, add_t = struct.unpack(
        "<BBHHHHHBBBB4I", ent
    )
    print(f"  libent size={esz:#x} attr={eattr:#x} nfunc={enfunc} nvar={envar} ntls={entls} libname={read_cstr(libname_va)}")
    MAIN_NIDS = {
        0x935CD196: "module_start",
        0x79F8E492: "module_stop",
        0x913482A9: "module_exit",
        0x6C2224BA: "module_info",
        0x70FBA1E7: "sceProcessParam",
        0x936C8A78: "module_sdk_version",
        0x1A9822A4: "sce_module_start_thread_parameter",
        0xD20886EB: "sce_module_stop_thread_parameter",
    }
    nexp = enfunc + envar + entls
    for i in range(nexp):
        nid = read_u32(nid_t + i * 4)
        va = read_u32(add_t + i * 4)
        kind = "function" if i < enfunc else ("variable" if i < enfunc + envar else "tls_variable")
        print(f"  [{i}] {kind:10s} nid={nid:#010x} ({MAIN_NIDS.get(nid, 'unknown')}) va={va:#010x}")
        if nid == 0x70FBA1E7:
            pp_sz = read_u32(va)
            pp = struct.unpack(f"<{pp_sz//4}I", read_va(va, pp_sz))
            print(f"      SceProcessParam size={pp_sz:#x} magic={read_va(va+4,4)!r} ver={pp[2]:#x} sdk={pp[3]:#010x}")
            print(f"      main_thread_name @ {pp[4]:#x} = {read_cstr(pp[4])!r}")
            print(f"      main_thread_priority @ {pp[5]:#x} = {read_s32(pp[5]) if pp[5] else None}")
            print(f"      main_thread_stack_size @ {pp[6]:#x} = {read_u32(pp[6]):#x} ({read_u32(pp[6])})" if pp[6] else "      stack=None")
            print(f"      main_thread_attribute @ {pp[7]:#x} = {read_u32(pp[7]):#x}" if pp[7] else "      attr=None")
            print(f"      process_name @ {pp[8]:#x} = {read_cstr(pp[8])!r}")
            print(f"      preload_module_inhibit @ {pp[9]:#x} = {read_u32(pp[9]):#x}" if pp[9] else "      inhibit=None")
            if len(pp) > 10:
                print(f"      cpu_affinity_mask @ {pp[10]:#x} = {read_u32(pp[10]):#x}" if pp[10] else "      affinity=None")
            if len(pp) > 11 and pp[11]:
                lp_va = pp[11]
                lp_sz = read_u32(lp_va)
                lp = struct.unpack(f"<{lp_sz//4}I", read_va(lp_va, lp_sz))
                print(f"      SceLibcParam @ {lp_va:#x} size={lp_sz:#x}: {[hex(x) for x in lp]}")
                # SceLibcParam fields: size, unk04, pHeapSize, pHeapDefaultSize, pHeapExtendedAlloc, pHeapDelayedAlloc, sdk_version, ...
                for idx_l, lname in [
                    (2, "heap_size"),
                    (3, "heap_default_size"),
                    (4, "heap_extended_alloc"),
                    (5, "heap_delayed_alloc"),
                ]:
                    if idx_l < len(lp) and lp[idx_l]:
                        print(f"        {lname} @ {lp[idx_l]:#x} = {read_u32(lp[idx_l]):#x}")
                if len(lp) > 8 and lp[8]:
                    mr_sz = read_u32(lp[8])
                    print(f"        malloc_replace @ {lp[8]:#x} size={mr_sz:#x}: {[hex(x) for x in struct.unpack(f'<{mr_sz//4}I', read_va(lp[8], mr_sz))]}")
                if len(lp) > 9 and lp[9]:
                    nr_sz = read_u32(lp[9])
                    print(f"        new_replace @ {lp[9]:#x} size={nr_sz:#x}: {[hex(x) for x in struct.unpack(f'<{nr_sz//4}I', read_va(lp[9], nr_sz))]}")
        elif nid == 0x936C8A78:
            print(f"      module_sdk_version = {read_u32(va):#010x}")

    # Inspect import stub range & variable import format
    print("\n=== Import Stubs & Variable Imports ===")
    func_stub_vas = []
    var_imports = []
    for off in range(stub_top, stub_end, 0x34):
        st = read_va(base0 + off, 0x34)
        sz, ver, attr, nfunc, nvar, ntls, r1, lib_nid, libname_va, r2, fn_nid_t, fn_t, var_nid_t, var_t, tls_nid_t, tls_t = struct.unpack(
            "<6H10I", st
        )
        lname = read_cstr(libname_va)
        for i in range(nfunc):
            va = read_u32(fn_t + i * 4)
            nid = read_u32(fn_nid_t + i * 4)
            func_stub_vas.append((va, lname, nid))
        for i in range(nvar):
            va = read_u32(var_t + i * 4)
            nid = read_u32(var_nid_t + i * 4)
            var_imports.append((va, lname, nid))
    func_stub_vas.sort()
    print(f"  Function stubs: {len(func_stub_vas)}, VA range {func_stub_vas[0][0]:#010x}..{func_stub_vas[-1][0]:#010x}")
    # Inspect first 3 stub contents (16 bytes each)
    md_arm = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    md_thumb = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    for va, lname, nid in func_stub_vas[:3]:
        raw = read_va(va & ~1, 16)
        insns = [(i.mnemonic, i.op_str) for i in md_arm.disasm(raw, va & ~1)]
        print(f"    stub {va:#010x} ({lname}_{nid:08X}): {raw.hex()} -> ARM: {insns}")
    print(f"  Variable imports: {len(var_imports)}")
    for va, lname, nid in var_imports:
        words = struct.unpack("<4I", read_va(va, 16))
        print(f"    var {va:#010x} ({lname}_{nid:08X}): {[hex(w) for w in words]}")

    # Inspect .ARM.exidx
    print("\n=== .ARM.exidx Analysis ===")
    ex_start = base0 + exidx_top
    ex_end = base0 + exidx_end
    ex_entries = []
    cantunwind = inline_ex = extab_ref = 0
    for addr in range(ex_start, ex_end, 8):
        w0, w1 = struct.unpack("<II", read_va(addr, 8))
        off31 = w0 & 0x7FFFFFFF
        if off31 & 0x40000000:
            off31 -= 0x80000000
        target = (addr + off31) & 0xFFFFFFFF
        ex_entries.append((target, w1))
        if w1 == 1:
            cantunwind += 1
        elif w1 & 0x80000000:
            inline_ex += 1
        else:
            extab_ref += 1
    print(f"  Entries: {len(ex_entries)} (cantunwind={cantunwind}, inline={inline_ex}, extab_ref={extab_ref})")
    print(f"  Target range: {ex_entries[0][0]:#010x}..{ex_entries[-1][0]:#010x}")
    print(f"  First 10: {[hex(a) for a,_ in ex_entries[:10]]}")
    print(f"  Last 10:  {[hex(a) for a,_ in ex_entries[-10:]]}")
    # Check code region end vs stubs start
    print(f"  Stub region starts at: {func_stub_vas[0][0]:#010x}, ends at: {func_stub_vas[-1][0]+16:#010x}")
    print(f"  ModuleInfo starts at:  {mi_va:#010x}")
    # Check first few bytes at 0x81000000 and start_entry
    print("\n=== Entry / Start of .text ===")
    for test_va in [base0, base0 + start_e]:
        raw = read_va(test_va & ~1, 32)
        mode = "THUMB" if (test_va & 1) else "ARM"
        md = md_thumb if (test_va & 1) else md_arm
        print(f"  @ {test_va:#010x} ({mode}):")
        for ins in list(md.disasm(raw, test_va & ~1))[:8]:
            print(f"    {ins.address:#010x}: {ins.mnemonic} {ins.op_str}")


if __name__ == "__main__":
    main()
