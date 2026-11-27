#!/usr/bin/env python3
"""Independent Capstone ARMv7 Thumb-2 code & jump-table analyzer for Gravity Rush (PCSA00011).

Performs two jobs:
  1. Finalizes and cross-validates functions.json and jumptables.json from Ghidra's
     functions_ghidra.json + jumptables_ghidra.json + .ARM.exidx + Capstone switch recovery.
  2. Computes detailed code statistics & anomaly diagnostics (ARM vs Thumb, data in code,
     hand-written asm, setjmp/longjmp callers, SceFiber callers, .ARM.exidx/.ARM.extab,
     MRC p15 TLS, LDREX/STREX, SVC/UDF/BKPT, VFP/NEON usage, RTTI/vtables) into
     analysis_stats.json for summary.md.
"""

import bisect
import json
import os
import re
import struct
from collections import Counter, defaultdict
from elftools.elf.elffile import ELFFile
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB

ELF_PATH = os.environ.get("GR_ELF", "eboot.bin.elf")  # your own decrypted eboot ELF
META_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
CODE_START = 0x81000000
CODE_END = 0x8147E850
STUB_END = 0x81480740


def load_elf():
    with open(ELF_PATH, "rb") as f:
        data = f.read()
        f.seek(0)
        elf = ELFFile(f)
        seg0 = dict(elf.get_segment(0).header)
        seg1 = dict(elf.get_segment(1).header)
    return data, seg0, seg1


def read_va(data, seg0, seg1, va, n):
    for s in (seg0, seg1):
        b = s["p_vaddr"]
        if b <= va < b + s["p_filesz"]:
            o = s["p_offset"] + (va - b)
            return data[o : o + n]
    raise ValueError(f"Unmapped VA {va:#x}")


def parse_exidx(data, seg0, seg1):
    entries = []
    for a in range(0x81484F28, 0x814AE890, 8):
        w0, w1 = struct.unpack("<II", read_va(data, seg0, seg1, a, 8))
        off31 = w0 & 0x7FFFFFFF
        if off31 & 0x40000000:
            off31 -= 0x80000000
        t = (a + off31) & 0xFFFFFFFF
        if t < CODE_END:
            entries.append((t & ~1, bool(t & 1), w1))
    return entries


def try_resolve_tbb_tbh_or_ldr_pc(data, seg0, seg1, func_start, func_end, insns, idx):
    """Attempt independent recovery of TBB/TBH/LDR-PC/ADD-PC jump table targets."""
    ins = insns[idx]
    mnem = ins.mnemonic.lower()
    op = ins.op_str.lower()
    ia = ins.address

    # Helper: search backwards up to 20 instructions for cmp <idx_reg>, #<N> followed by bhi/bcs/bgt/bls/ble
    # Note: Sony SNC compiler often schedules non-flag-setting instructions (ldr/str/vmov) between cmp and bhi!
    def find_bound(idx_reg):
        bound = None
        for k in range(idx - 1, max(-1, idx - 24), -1):
            p = insns[k]
            pm = p.mnemonic.lower()
            po = p.op_str.lower()
            if pm.startswith("cmp"):
                m = re.match(rf"^{re.escape(idx_reg)}\s*,\s*#(0x[0-9a-f]+|\d+)$", po)
                if m:
                    val = int(m.group(1), 0)
                    # Search forward from k+1..idx-1 for the conditional branch using the cmp flags
                    for j in range(k + 1, idx):
                        bm = insns[j].mnemonic.lower()
                        if bm.startswith(("bhi", "bgt")):
                            bound = val + 1  # 0..val inclusive
                            break
                        elif bm.startswith(("bhs", "bcs", "bge")):
                            bound = val      # 0..val-1
                            break
                        elif bm.startswith(("bls", "ble")):
                            bound = val + 1
                            break
                        elif bm.startswith(("blo", "bcc", "blt")):
                            bound = val
                            break
                    break
        return bound

    if mnem.startswith("tbh"):
        # tbh [pc, rX, lsl #1]
        m = re.match(r"^\[pc\s*,\s*(r\d+|sb|sl|fp|ip|lr)\s*,\s*lsl\s*#1\]$", op)
        if m:
            idx_reg = m.group(1)
            table_base = ia + 4
            bound = find_bound(idx_reg)
            targets = []
            max_entries = bound if (bound and 1 <= bound <= 2048) else 2048
            min_target = func_end
            for n in range(max_entries):
                entry_addr = table_base + n * 2
                if entry_addr + 2 > min_target or entry_addr + 2 > func_end:
                    break
                half = struct.unpack("<H", read_va(data, seg0, seg1, entry_addr, 2))[0]
                tgt = table_base + half * 2
                if not (table_base < tgt < func_end):
                    if bound is None:
                        break
                    else:
                        return None
                if tgt < min_target:
                    min_target = tgt
                targets.append(tgt)
            if bound is not None and len(targets) == bound:
                return sorted(set(targets))
            if bound is None and len(targets) >= 1 and (table_base + len(targets) * 2) in (min_target, min_target - 2):
                return sorted(set(targets))
        return None

    if mnem.startswith("tbb"):
        m = re.match(r"^\[pc\s*,\s*(r\d+|sb|sl|fp|ip|lr)\]$", op)
        if m:
            idx_reg = m.group(1)
            table_base = ia + 4
            bound = find_bound(idx_reg)
            targets = []
            max_entries = bound if (bound and 1 <= bound <= 2048) else 2048
            min_target = func_end
            for n in range(max_entries):
                entry_addr = table_base + n
                if entry_addr + 1 > min_target or entry_addr + 1 > func_end:
                    break
                bval = read_va(data, seg0, seg1, entry_addr, 1)[0]
                tgt = table_base + bval * 2
                if not (table_base < tgt < func_end):
                    if bound is None:
                        break
                    else:
                        return None
                if tgt < min_target:
                    min_target = tgt
                targets.append(tgt)
            if bound is not None and len(targets) == bound:
                return sorted(set(targets))
        return None

    if mnem.startswith("ldr") and op.startswith("pc,"):
        # e.g. ldr.w pc, [pc, rX, lsl #2] or ldr pc, [rY, rX, lsl #2]
        m = re.match(r"^pc\s*,\s*\[(pc|r\d+|sb|sl|fp|ip)\s*,\s*(r\d+|sb|sl|fp|ip)\s*,\s*lsl\s*#2\]$", op)
        if m:
            base_reg, idx_reg = m.group(1), m.group(2)
            bound = find_bound(idx_reg)
            table_base = None
            if base_reg == "pc":
                table_base = (ia + 4) & ~3
            else:
                # Look backwards for adr/movw+movt loading base_reg
                lo = hi = None
                for k in range(idx - 1, max(-1, idx - 12), -1):
                    p = insns[k]
                    pm, po = p.mnemonic.lower(), p.op_str.lower()
                    if pm.startswith("adr") and po.startswith(base_reg + ","):
                        mm = re.search(r"#(0x[0-9a-f]+|\d+)", po)
                        if mm:
                            table_base = ((p.address + 4) & ~3) + int(mm.group(1), 0)
                            break
                    elif pm.startswith("movw") and po.startswith(base_reg + ","):
                        mm = re.search(r"#(0x[0-9a-f]+|\d+)", po)
                        if mm: lo = int(mm.group(1), 0)
                    elif pm.startswith("movt") and po.startswith(base_reg + ","):
                        mm = re.search(r"#(0x[0-9a-f]+|\d+)", po)
                        if mm: hi = int(mm.group(1), 0)
                if table_base is None and lo is not None and hi is not None:
                    table_base = (hi << 16) | lo
            if table_base is not None and bound and 1 <= bound <= 2048:
                targets = []
                for n in range(bound):
                    w = struct.unpack("<I", read_va(data, seg0, seg1, table_base + n * 4, 4))[0]
                    t = w & ~1
                    if func_start <= t < func_end:
                        targets.append(t)
                    else:
                        return None
                return sorted(set(targets))
    return None


def main():
    data, seg0, seg1 = load_elf()
    exidx = parse_exidx(data, seg0, seg1)
    exidx_map = {a: (th, w1) for a, th, w1 in exidx}
    exidx_addrs = [a for a, _, _ in exidx]

    # Load imports.json to map stub addrs -> names
    with open(os.path.join(META_DIR, "imports.json"), "r", encoding="utf-8") as f:
        imports = json.load(f)
    stub_map = {imp["stub_addr"]: imp for imp in imports if not imp["is_var"]}

    # Load Ghidra outputs if present
    gh_funcs_path = os.path.join(META_DIR, "functions_ghidra.json")
    gh_jt_path = os.path.join(META_DIR, "jumptables_ghidra.json")
    has_ghidra = os.path.exists(gh_funcs_path) and os.path.exists(gh_jt_path)

    if has_ghidra:
        with open(gh_funcs_path, "r", encoding="utf-8") as f:
            gh_funcs = json.load(f)
        with open(gh_jt_path, "r", encoding="utf-8") as f:
            gh_jt = json.load(f)
        print(f"Loaded Ghidra outputs: {len(gh_funcs)} funcs, {len(gh_jt['tables'])} tables, {len(gh_jt['unresolved'])} unresolved")
    else:
        print("Ghidra outputs not yet present — running standalone ELF/Capstone scan.")
        gh_funcs = [
            {"addr": a, "thumb": th, "size": 0, "span": 0, "name": f"FUN_{a:08x}", "is_stub": False}
            for a, th, _ in exidx
        ]
        gh_jt = {"tables": [], "unresolved": [], "indirect_bx_jumps": []}

    # Build sorted list of non-stub functions and their upper bounds (next function start)
    code_funcs = sorted([f for f in gh_funcs if f["addr"] < CODE_END], key=lambda x: x["addr"])
    stub_funcs = sorted([f for f in gh_funcs if CODE_END <= f["addr"] < STUB_END], key=lambda x: x["addr"])

    md_t = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    md_a = Cs(CS_ARCH_ARM, CS_MODE_ARM)

    # Stats & findings
    special_insns = Counter()
    callers_of = defaultdict(list)  # import_name -> list of (func_addr, call_addr)
    interesting_stubs = {
        0x8147FD60: "setjmp",
        0x8147FCF0: "longjmp",
        0x8147F670: "sceFiberReturnToThread",
        0x8147F680: "sceFiberRun",
        0x8147F690: "sceFiberFinalize",
        0x8147F6A0: "sceFiberSwitch",
        0x8147F6B0: "_sceFiberInitializeImpl",
        0x81480730: "abort",
    }
    pc_rel_data_funcs = 0
    pc_rel_data_loads = 0
    neon_funcs = 0
    vfp_funcs = 0
    atomic_funcs = 0
    tls_mrc_sites = []
    svc_sites = []
    udf_bkpt_sites = []
    arm_code_funcs = []
    non_exidx_code_funcs = []
    tail_data_bytes = 0
    funcs_with_trailing_data = 0

    # Also build Capstone jump table map to verify/supplement Ghidra
    gh_table_by_insn = {t["insn_addr"]: t for t in gh_jt["tables"]}
    gh_unresolved_set = set(gh_jt["unresolved"])
    cap_found_tables = {}
    cap_unresolved = set()
    all_tbb_tbh = []
    all_ldr_pc_nonret = []
    all_add_pc = []
    all_mov_pc_nonret = []

    for i, fn in enumerate(code_funcs):
        fstart = fn["addr"]
        fend = code_funcs[i + 1]["addr"] if i + 1 < len(code_funcs) else CODE_END
        is_thumb = fn["thumb"]
        if not is_thumb:
            arm_code_funcs.append(fn)
        if fstart not in exidx_map:
            non_exidx_code_funcs.append(fn)

        raw = read_va(data, seg0, seg1, fstart, fend - fstart)
        md = md_t if is_thumb else md_a

        # Disassemble linearly, skipping over decoded inline jump tables / literal pools
        # Actually disassemble linearly up to first invalid or across entire range using Capstone skipdata?
        # Even better: track jump targets + literal pool targets inside [fstart, fend)
        insns = []
        pos = 0
        limit = len(raw)
        pool_addrs = set()
        # Simple pass with Capstone
        while pos < limit:
            va = fstart + pos
            if va in pool_addrs:
                pos += 2 if is_thumb else 4
                continue
            chunk = raw[pos:]
            dis_any = False
            for ins in md.disasm(chunk, va):
                dis_any = True
                insns.append(ins)
                pos = (ins.address + ins.size) - fstart
                mn = ins.mnemonic.lower()
                op = ins.op_str.lower()
                # If this is a tbb/tbh and we know its targets from Ghidra, skip the inline table bytes!
                if mn.startswith(("tbb", "tbh")) and ins.address in gh_table_by_insn:
                    tgts = gh_table_by_insn[ins.address]["targets"]
                    min_t = min((t for t in tgts if t > ins.address + 4), default=None)
                    if min_t and min_t < fend:
                        pos = min_t - fstart
                        break
            if not dis_any:
                pos += 2 if is_thumb else 4

        f_neon = f_vfp = f_atomic = f_pcrel = False
        for idx, ins in enumerate(insns):
            mn = ins.mnemonic.lower()
            op = ins.op_str.lower()

            # Direct calls to interesting import stubs
            if mn in ("bl", "blx") and op.startswith("#"):
                try:
                    tgt = int(op[1:], 0) & ~1
                    if tgt in interesting_stubs:
                        callers_of[interesting_stubs[tgt]].append((fstart, ins.address))
                except ValueError:
                    pass

            if mn == "mrc" and "p15" in op and "c13" in op:
                tls_mrc_sites.append((fstart, ins.address, op))
                special_insns["mrc_p15_tpidruro"] += 1
            elif mn == "svc":
                svc_sites.append((fstart, ins.address, op))
                special_insns["svc"] += 1
            elif mn in ("udf", "bkpt", "trap"):
                udf_bkpt_sites.append((fstart, ins.address, f"{mn} {op}"))
                special_insns[mn] += 1
            elif mn.startswith(("ldrex", "strex", "clrex")):
                f_atomic = True
                special_insns[mn.split(".")[0]] += 1
            elif mn in ("dmb", "dsb", "isb"):
                special_insns[mn] += 1
            elif mn.startswith("v"):
                if "q" in op or ".8" in mn or ".16" in mn or ".i" in mn or "vld1" in mn or "vst1" in mn:
                    f_neon = True
                else:
                    f_vfp = True
                if "[pc" in op:
                    f_pcrel = True
                    pc_rel_data_loads += 1
            elif mn.startswith("ldr") and "[pc" in op:
                f_pcrel = True
                pc_rel_data_loads += 1

            # Check computed jumps
            if mn.startswith(("tbb", "tbh")):
                all_tbb_tbh.append((ins.address, fstart, mn, op))
                if ins.address not in gh_table_by_insn:
                    rec = try_resolve_tbb_tbh_or_ldr_pc(data, seg0, seg1, fstart, fend, insns, idx)
                    if rec:
                        cap_found_tables[ins.address] = {
                            "insn_addr": ins.address,
                            "kind": "tbb" if mn.startswith("tbb") else "tbh",
                            "targets": rec,
                        }
                    else:
                        cap_unresolved.add(ins.address)
            elif mn.startswith("ldr") and op.startswith("pc,") and "[sp" not in op:
                all_ldr_pc_nonret.append((ins.address, fstart, mn, op))
                if ins.address not in gh_table_by_insn:
                    rec = try_resolve_tbb_tbh_or_ldr_pc(data, seg0, seg1, fstart, fend, insns, idx)
                    if rec:
                        cap_found_tables[ins.address] = {
                            "insn_addr": ins.address,
                            "kind": "ldr_pc",
                            "targets": rec,
                        }
                    else:
                        cap_unresolved.add(ins.address)
            elif (mn.startswith("add") or mn.startswith("sub")) and (op.startswith("pc,") or op == "pc"):
                all_add_pc.append((ins.address, fstart, mn, op))
                if ins.address not in gh_table_by_insn:
                    cap_unresolved.add(ins.address)
            elif mn.startswith("mov") and op.startswith("pc,") and op != "pc, lr":
                all_mov_pc_nonret.append((ins.address, fstart, mn, op))

        if f_neon: neon_funcs += 1
        if f_vfp: vfp_funcs += 1
        if f_atomic: atomic_funcs += 1
        if f_pcrel: pc_rel_data_funcs += 1

    stats = {
        "code_func_count": len(code_funcs),
        "stub_func_count": len(stub_funcs),
        "exidx_code_count": len(exidx),
        "arm_code_funcs": arm_code_funcs,
        "non_exidx_code_funcs_count": len(non_exidx_code_funcs),
        "non_exidx_code_funcs_sample": non_exidx_code_funcs[:30],
        "special_insns": dict(special_insns),
        "tls_mrc_count": len(tls_mrc_sites),
        "tls_mrc_sample": tls_mrc_sites[:10],
        "svc_sites": svc_sites[:20],
        "udf_bkpt_count": len(udf_bkpt_sites),
        "udf_bkpt_sample": udf_bkpt_sites[:20],
        "neon_funcs": neon_funcs,
        "vfp_funcs": vfp_funcs,
        "atomic_funcs": atomic_funcs,
        "pc_rel_data_funcs": pc_rel_data_funcs,
        "pc_rel_data_loads": pc_rel_data_loads,
        "callers_of": {k: [{"func": f, "call": c} for f, c in v] for k, v in callers_of.items()},
        "capstone_tbb_tbh_count": len(all_tbb_tbh),
        "capstone_ldr_pc_nonret_count": len(all_ldr_pc_nonret),
        "capstone_add_pc_count": len(all_add_pc),
        "capstone_mov_pc_nonret_count": len(all_mov_pc_nonret),
        "capstone_extra_resolved_tables": len(cap_found_tables),
        "capstone_unresolved": sorted(cap_unresolved),
        "all_ldr_pc_nonret_sample": all_ldr_pc_nonret[:20],
        "all_add_pc_sample": all_add_pc[:20],
        "all_mov_pc_nonret_sample": all_mov_pc_nonret[:20],
    }

    # If Ghidra outputs exist, produce final functions.json & jumptables.json
    if has_ghidra:
        # Finalize functions.json: exact schema [{"addr", "thumb", "size", "name"}] sorted
        final_funcs = []
        # Also ensure all 495 import stubs have exact resolved name from imports.json
        for i, fn in enumerate(sorted(gh_funcs, key=lambda x: x["addr"])):
            ea = fn["addr"] & ~1
            nm = fn["name"]
            if ea in stub_map and stub_map[ea]["name"]:
                # Prefer clean DB name
                nm = stub_map[ea]["name"]
            sz = fn["size"]
            if sz <= 0:
                sz = 16 if ea in stub_map else max(2, fn.get("span", 2))
            final_funcs.append({
                "addr": ea,
                "thumb": bool(fn["thumb"]),
                "size": int(sz),
                "name": nm,
            })

        with open(os.path.join(META_DIR, "functions.json"), "w", encoding="utf-8") as f:
            json.dump(final_funcs, f, indent=2)

        # Merge Ghidra jump tables + any extra Capstone-resolved tables
        merged_tables = {}
        for t in gh_jt["tables"]:
            merged_tables[t["insn_addr"]] = {
                "insn_addr": int(t["insn_addr"]),
                "kind": t["kind"],
                "targets": sorted(set(int(x) for x in t["targets"])),
            }
        for ia, t in cap_found_tables.items():
            if ia not in merged_tables:
                merged_tables[ia] = t

        merged_unresolved = sorted(
            (gh_unresolved_set | cap_unresolved) - set(merged_tables.keys())
        )

        final_jt = {
            "tables": [merged_tables[k] for k in sorted(merged_tables.keys())],
            "unresolved": merged_unresolved,
        }
        with open(os.path.join(META_DIR, "jumptables.json"), "w", encoding="utf-8") as f:
            json.dump(final_jt, f, indent=2)

        stats["final_func_count"] = len(final_funcs)
        stats["final_thumb_count"] = sum(1 for x in final_funcs if x["thumb"])
        stats["final_arm_count"] = sum(1 for x in final_funcs if not x["thumb"])
        stats["final_jt_count"] = len(final_jt["tables"])
        stats["final_jt_kinds"] = dict(Counter(t["kind"] for t in final_jt["tables"]))
        stats["final_jt_unresolved_count"] = len(merged_unresolved)
        stats["ghidra_indirect_bx_count"] = len(gh_jt.get("indirect_bx_jumps", []))

    with open(os.path.join(META_DIR, "analysis_stats.json"), "w", encoding="utf-8") as f:
        json.dump(stats, f, indent=2)

    print(json.dumps({k: v for k, v in stats.items() if not isinstance(v, list) or len(v) <= 10}, indent=2))


if __name__ == "__main__":
    main()
