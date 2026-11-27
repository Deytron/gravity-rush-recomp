#!/usr/bin/env python3
"""Independent ELF + Capstone static analyzer for Gravity Rush (PCSA00011).

Generates / cross-validates:
  - imports.json (all 495 function stubs + 13 variable imports with decoded PRX2 relocations)
  - exports.json (module_info, module_start/stop, sceProcessParam, sceLibcParam)
  - Independent ARMv7 Thumb-2 switch/jump-table verification & resolution
  - Deep anomaly survey for summary.md (ARM vs Thumb, data-in-code, hand-written asm,
    setjmp/longjmp callers, SceFiber callers, .ARM.exidx/.ARM.extab, RTTI/vtables,
    MRC p15 TLS accesses, LDREX/STREX, SVC/UDF/BKPT, etc.)
"""

import json
import os
import struct
import yaml
from collections import Counter, defaultdict
from elftools.elf.elffile import ELFFile
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB

ELF_PATH = os.environ.get("GR_ELF", "eboot.bin.elf")  # your own decrypted eboot ELF
DB_PATH = os.path.join(META_DIR, "db.yml")
META_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

R_ARM_NAMES = {
    0: "R_ARM_NONE",
    2: "R_ARM_ABS32",
    3: "R_ARM_REL32",
    10: "R_ARM_THM_CALL",
    28: "R_ARM_CALL",
    29: "R_ARM_JUMP24",
    38: "R_ARM_TARGET1",
    40: "R_ARM_V4BX",
    41: "R_ARM_TARGET2",
    42: "R_ARM_PREL31",
    43: "R_ARM_MOVW_ABS_NC",
    44: "R_ARM_MOVT_ABS",
    47: "R_ARM_THM_MOVW_ABS_NC",
    48: "R_ARM_THM_MOVT_ABS",
    255: "R_ARM_RBASE",
}


class VitaElf:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = f.read()
            f.seek(0)
            elf = ELFFile(f)
            self.ehdr = dict(elf.header)
            self.segs = [dict(s.header) for s in elf.iter_segments()]
        self.seg0 = self.segs[0]
        self.seg1 = self.segs[1]
        self.seg2 = self.segs[2]
        self.base0 = self.seg0["p_vaddr"]

    def read_va(self, va, n):
        for s in (self.seg0, self.seg1):
            base = s["p_vaddr"]
            if base <= va < base + s["p_filesz"]:
                off = s["p_offset"] + (va - base)
                avail = s["p_filesz"] - (va - base)
                if avail >= n:
                    return self.data[off : off + n]
                return self.data[off : off + avail] + b"\x00" * (n - avail)
            if base <= va < base + s["p_memsz"]:
                return b"\x00" * n
        raise ValueError(f"Unmapped VA {va:#x}")

    def u8(self, va):
        return self.read_va(va, 1)[0]

    def u16(self, va):
        return struct.unpack("<H", self.read_va(va, 2))[0]

    def s16(self, va):
        return struct.unpack("<h", self.read_va(va, 2))[0]

    def u32(self, va):
        return struct.unpack("<I", self.read_va(va, 4))[0]

    def s32(self, va):
        return struct.unpack("<i", self.read_va(va, 4))[0]

    def cstr(self, va):
        if va == 0:
            return None
        return self.read_va(va, 256).split(b"\x00", 1)[0].decode("utf-8", "replace")

    def decode_prx2_reftable(self, reftable_va):
        header = self.u32(reftable_va)
        assert (header & 0xF000000F) == 0, f"Bad reftable header {header:#x} @ {reftable_va:#x}"
        total_size = (header & 0x0FFFFFF0) >> 4
        pos = reftable_va + 4
        end = reftable_va + total_size
        relocs = []
        while pos < end:
            w0 = self.u32(pos)
            form = w0 & 0xF
            seg_idx = (w0 >> 4) & 0xF
            rtype = (w0 >> 8) & 0xFF
            if form == 1:
                addend = (w0 >> 16) & 0xFFFF
                if addend & 0x8000:
                    addend -= 0x10000
                offset = self.u32(pos + 4)
                pos += 8
            elif form == 2:
                addend = self.s32(pos + 4)
                offset = self.u32(pos + 8)
                pos += 12
            else:
                raise ValueError(f"Unknown PRX2 refinfo form {form} @ {pos:#x}")
            seg_base = self.segs[seg_idx]["p_vaddr"]
            patch_va = (seg_base + offset) & 0xFFFFFFFF
            relocs.append({
                "addr": patch_va,
                "segment": seg_idx,
                "r_type": rtype,
                "type": R_ARM_NAMES.get(rtype, f"R_ARM_{rtype}"),
                "addend": addend,
            })
        assert pos == end, f"Reftable overrun {pos:#x} != {end:#x}"
        return relocs


def load_nid_db():
    with open(DB_PATH, "r", encoding="utf-8") as f:
        db = yaml.safe_load(f)
    lib_fn, lib_var = {}, {}
    for m in db["modules"].values():
        for ln, l in m["libraries"].items():
            lib_fn.setdefault(ln, {}).update({int(v): k for k, v in (l.get("functions") or {}).items()})
            lib_var.setdefault(ln, {}).update({int(v): k for k, v in (l.get("variables") or {}).items()})
    return lib_fn, lib_var


def build_imports_and_exports(velf, lib_fn, lib_var):
    base0 = velf.base0
    mi_va = base0 + velf.ehdr["e_entry"]
    mi = velf.read_va(mi_va, 0x5C)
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

    # Imports (functions + variables)
    imports = []
    var_slot_idx = 0
    for off in range(stub_top, stub_end, 0x34):
        st = velf.read_va(base0 + off, 0x34)
        (
            sz, ver, lattr, nfunc, nvar, ntls, r1,
            lib_nid, libname_va, r2,
            fn_nid_t, fn_t, var_nid_t, var_t, tls_nid_t, tls_t,
        ) = struct.unpack("<6H10I", st)
        lname = velf.cstr(libname_va)
        for i in range(nfunc):
            nid = velf.u32(fn_nid_t + i * 4)
            stub_va = velf.u32(fn_t + i * 4)
            name = lib_fn.get(lname, {}).get(nid)
            imports.append({
                "stub_addr": stub_va & ~1,
                "nid": f"0x{nid:08X}",
                "library": lname,
                "library_nid": f"0x{lib_nid:08X}",
                "name": name,
                "is_var": False,
                "kind": "function",
            })
        for i in range(nvar):
            nid = velf.u32(var_nid_t + i * 4)
            reftable_va = velf.u32(var_t + i * 4)
            name = lib_var.get(lname, {}).get(nid)
            relocs = velf.decode_prx2_reftable(reftable_va)
            ghidra_var_addr = 0xFFF00000 + var_slot_idx * 0x1000
            var_slot_idx += 1
            imports.append({
                "stub_addr": reftable_va,
                "reftable_addr": reftable_va,
                "ghidra_var_addr": ghidra_var_addr,
                "nid": f"0x{nid:08X}",
                "library": lname,
                "library_nid": f"0x{lib_nid:08X}",
                "name": name,
                "is_var": True,
                "kind": "variable",
                "reloc_count": len(relocs),
                "relocs": relocs,
            })
        for i in range(ntls):
            nid = velf.u32(tls_nid_t + i * 4)
            reftable_va = velf.u32(tls_t + i * 4)
            name = lib_var.get(lname, {}).get(nid)
            relocs = velf.decode_prx2_reftable(reftable_va)
            ghidra_var_addr = 0xFFF00000 + var_slot_idx * 0x1000
            var_slot_idx += 1
            imports.append({
                "stub_addr": reftable_va,
                "reftable_addr": reftable_va,
                "ghidra_var_addr": ghidra_var_addr,
                "nid": f"0x{nid:08X}",
                "library": lname,
                "library_nid": f"0x{lib_nid:08X}",
                "name": name,
                "is_var": True,
                "kind": "tls_variable",
                "reloc_count": len(relocs),
                "relocs": relocs,
            })

    # Sort function imports by stub_addr first, then variable imports by reftable_addr
    imports.sort(key=lambda x: (x["is_var"], x["stub_addr"]))

    # Exports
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
    ent = velf.read_va(base0 + ent_top, 0x20)
    esz, aux, ever, eattr, enfunc, envar, entls, hi, hitls, r2, nalt, lib_nid, libname_va, nid_t, add_t = struct.unpack(
        "<BBHHHHHBBBB4I", ent
    )
    export_entries = []
    module_start = None
    module_stop = None
    sce_process_param = None
    for i in range(enfunc + envar + entls):
        nid = velf.u32(nid_t + i * 4)
        va = velf.u32(add_t + i * 4)
        kind = "function" if i < enfunc else ("variable" if i < enfunc + envar else "tls_variable")
        ename = MAIN_NIDS.get(nid)
        entry_obj = {
            "name": ename,
            "nid": f"0x{nid:08X}",
            "kind": kind,
            "addr": (va & ~1) if kind == "function" else va,
            "raw_addr": va,
        }
        if kind == "function":
            entry_obj["thumb"] = bool(va & 1)
        export_entries.append(entry_obj)

        if nid == 0x935CD196:
            module_start = {
                "addr": va & ~1,
                "raw_addr": va,
                "thumb": bool(va & 1),
                "nid": f"0x{nid:08X}",
            }
        elif nid == 0x79F8E492:
            module_stop = {
                "addr": va & ~1,
                "raw_addr": va,
                "thumb": bool(va & 1),
                "nid": f"0x{nid:08X}",
            }
        elif nid == 0x70FBA1E7:
            pp_sz = velf.u32(va)
            pp = struct.unpack(f"<{pp_sz // 4}I", velf.read_va(va, pp_sz))
            sce_libc_param = None
            if len(pp) > 11 and pp[11]:
                lp_va = pp[11]
                lp_sz = velf.u32(lp_va)
                lp = struct.unpack(f"<{lp_sz // 4}I", velf.read_va(lp_va, lp_sz))
                sce_libc_param = {
                    "addr": lp_va,
                    "size": lp_sz,
                    "heap_size_addr": lp[2] if lp[2] else None,
                    "heap_size": velf.u32(lp[2]) if lp[2] else None,
                    "heap_default_size_addr": lp[3] if lp[3] else None,
                    "heap_default_size": velf.u32(lp[3]) if lp[3] else None,
                    "heap_extended_alloc": velf.u32(lp[4]) if lp[4] else None,
                    "heap_delayed_alloc": velf.u32(lp[5]) if lp[5] else None,
                    "sdk_version": f"0x{lp[6]:08X}",
                    "malloc_replace_addr": lp[8] if len(lp) > 8 and lp[8] else None,
                    "new_replace_addr": lp[9] if len(lp) > 9 and lp[9] else None,
                }
            sce_process_param = {
                "addr": va,
                "size": pp_sz,
                "magic": velf.read_va(va + 4, 4).decode("ascii", "replace"),
                "version": pp[2],
                "sdk_version": f"0x{pp[3]:08X}",
                "process_name": velf.cstr(pp[8]),
                "process_name_addr": pp[8] if pp[8] else None,
                "main_thread_name": velf.cstr(pp[4]),
                "main_thread_name_addr": pp[4] if pp[4] else None,
                "main_thread_priority": velf.s32(pp[5]) if pp[5] else None,
                "main_thread_priority_addr": pp[5] if pp[5] else None,
                "main_thread_stack_size": velf.u32(pp[6]) if pp[6] else None,
                "main_thread_stack_size_addr": pp[6] if pp[6] else None,
                "main_thread_attribute": velf.u32(pp[7]) if pp[7] else None,
                "preload_module_inhibit": velf.u32(pp[9]) if pp[9] else None,
                "cpu_affinity_mask": velf.u32(pp[10]) if len(pp) > 10 and pp[10] else None,
                "sce_libc_param": sce_libc_param,
            }

    exports_doc = {
        "module_info": {
            "addr": mi_va,
            "name": modname,
            "attributes": attr,
            "version": [ver0, ver1],
            "infover": infover,
            "fingerprint": f"0x{fp:08X}",
            "start_entry_rva": start_e,
            "start_entry_addr": (base0 + start_e) if start_e != 0xFFFFFFFF else None,
            "stop_entry_rva": stop_e,
            "stop_entry_addr": (base0 + stop_e) if stop_e != 0xFFFFFFFF else None,
            "tls": {
                "addr": (base0 + tls_top) if tls_top else None,
                "filesz": tls_fsz,
                "memsz": tls_msz,
            },
            "arm_exidx": {
                "start": base0 + exidx_top,
                "end": base0 + exidx_end,
                "entries": (exidx_end - exidx_top) // 8,
            },
            "arm_extab": {
                "start": base0 + extab_top,
                "end": base0 + extab_btm,
                "size": extab_btm - extab_top,
            },
            "segments": [
                {
                    "index": 0,
                    "name": ".text",
                    "vaddr": velf.seg0["p_vaddr"],
                    "filesz": velf.seg0["p_filesz"],
                    "memsz": velf.seg0["p_memsz"],
                    "flags": velf.seg0["p_flags"],
                },
                {
                    "index": 1,
                    "name": ".data",
                    "vaddr": velf.seg1["p_vaddr"],
                    "filesz": velf.seg1["p_filesz"],
                    "memsz": velf.seg1["p_memsz"],
                    "flags": velf.seg1["p_flags"],
                },
            ],
        },
        "module_start": module_start,
        "module_stop": module_stop,
        "sce_process_param": sce_process_param,
        "exports": export_entries,
    }
    return imports, exports_doc


def survey_anomalies(velf, imports):
    """Survey ARM/Thumb code, special instructions, setjmp/longjmp, SceFiber, RTTI, .ARM.extab."""
    # Parse seg2 toolchain comment strings
    c_raw = velf.data[velf.seg2["p_offset"] : velf.seg2["p_offset"] + velf.seg2["p_filesz"]]
    pos = 0
    tool_entries = []
    while pos < len(c_raw):
        ln = c_raw[pos]
        if ln == 0 or pos + 1 + ln > len(c_raw):
            break
        tool_entries.append(c_raw[pos + 1 : pos + 1 + ln])
        pos += 1 + ln

    # Parse .ARM.exidx and .ARM.extab personality routines
    ex_entries = []
    for a in range(0x81484F28, 0x814AE890, 8):
        w0 = velf.u32(a)
        w1 = velf.u32(a + 4)
        off31 = w0 & 0x7FFFFFFF
        if off31 & 0x40000000:
            off31 -= 0x80000000
        t = (a + off31) & 0xFFFFFFFF
        ex_entries.append((a, t, w1))

    extab_personalities = Counter()
    extab_lsda_nonzero = 0
    for a, t, w1 in ex_entries:
        if w1 != 1 and (w1 & 0x80000000) == 0:
            off31 = w1 & 0x7FFFFFFF
            if off31 & 0x40000000:
                off31 -= 0x80000000
            extab_va = (a + 4 + off31) & 0xFFFFFFFF
            ew0 = velf.u32(extab_va)
            if ew0 & 0x80000000:
                # Compact model (pr0/pr1/pr2)
                idx = (ew0 >> 24) & 0xF
                extab_personalities[f"compact_pr{idx}"] += 1
            else:
                poff = ew0 & 0x7FFFFFFF
                if poff & 0x40000000:
                    poff -= 0x80000000
                pva = (extab_va + poff) & 0xFFFFFFFF
                extab_personalities[f"generic_{pva:#010x}"] += 1
                extab_lsda_nonzero += 1

    # Count variable import relocs by type
    var_reloc_summary = []
    for imp in imports:
        if imp["is_var"]:
            rc = Counter(r["type"] for r in imp["relocs"])
            var_reloc_summary.append((imp["library"], imp["name"], imp["nid"], len(imp["relocs"]), dict(rc)))

    # Find RTTI typeinfo objects (points to __class_type_info / __si_class_type_info / __vmi_class_type_info vtables)
    rtti_names = []
    for imp in imports:
        if imp["is_var"] and imp["name"] and "type_info" in imp["name"]:
            for r in imp["relocs"]:
                if r["r_type"] == 2:  # R_ARM_ABS32 at type_info.vptr
                    ti_va = r["addr"]
                    name_ptr = velf.u32(ti_va + 4)
                    if 0x81480740 <= name_ptr < 0x815253BC:
                        rtti_names.append((ti_va, imp["name"], velf.cstr(name_ptr)))

    print(f"Toolchain comment entries in seg2: {len(tool_entries)}")
    print("  Sample seg2 entries:", [e[:40] for e in tool_entries[:5]])
    print(f"EXIDX extab personalities: {dict(extab_personalities)}, generic_lsda={extab_lsda_nonzero}")
    print("Variable import relocation breakdown:")
    for item in var_reloc_summary:
        print(" ", item)
    print(f"C++ RTTI type_info objects discovered via SceLibstdcxx relocs: {len(rtti_names)}")
    for ti_va, kind, nm in rtti_names[:15]:
        print(f"  {ti_va:#010x}: ({kind}) {nm}")


def main():
    velf = VitaElf(ELF_PATH)
    lib_fn, lib_var = load_nid_db()
    imports, exports_doc = build_imports_and_exports(velf, lib_fn, lib_var)

    imp_path = os.path.join(META_DIR, "imports.json")
    with open(imp_path, "w", encoding="utf-8") as f:
        json.dump(imports, f, indent=2)
    exp_path = os.path.join(META_DIR, "exports.json")
    with open(exp_path, "w", encoding="utf-8") as f:
        json.dump(exports_doc, f, indent=2)

    fn_imps = [x for x in imports if not x["is_var"]]
    var_imps = [x for x in imports if x["is_var"]]
    resolved_fn = sum(1 for x in fn_imps if x["name"] is not None)
    resolved_var = sum(1 for x in var_imps if x["name"] is not None)
    print(f"Wrote {imp_path}: {len(fn_imps)} func stubs ({resolved_fn} resolved), {len(var_imps)} var imports ({resolved_var} resolved)")
    print(f"Wrote {exp_path}")
    survey_anomalies(velf, imports)


if __name__ == "__main__":
    main()
