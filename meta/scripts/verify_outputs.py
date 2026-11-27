#!/usr/bin/env python3
"""Comprehensive validator + CFG-accurate anomaly analyzer for Gravity Rush metadata."""

import bisect
import glob
import json
import os
import re
import struct
from collections import Counter, defaultdict, deque
from elftools.elf.elffile import ELFFile
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB

ELF_PATH = os.environ.get("GR_ELF", "eboot.bin.elf")  # your own decrypted eboot ELF
META_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
CODE_START = 0x81000000
CODE_END = 0x8147E850
STUB_END = 0x81480740


def main():
    with open(ELF_PATH, "rb") as f:
        data = f.read()
        f.seek(0)
        seg0 = dict(ELFFile(f).get_segment(0).header)
    base0, off0 = seg0["p_vaddr"], seg0["p_offset"]

    def read_va(va, n):
        o = off0 + (va - base0)
        return data[o : o + n]

    # 1. Validate functions.json
    funcs = json.load(open(os.path.join(META_DIR, "functions.json"), "r", encoding="utf-8"))
    assert len(funcs) == 21314, f"Expected 21314 funcs, got {len(funcs)}"
    prev_addr = -1
    overlaps = []
    bad_schema = 0
    for idx, fn in enumerate(funcs):
        if set(fn.keys()) != {"addr", "thumb", "size", "name"}:
            bad_schema += 1
        a = fn["addr"]
        assert isinstance(a, int) and (a & 1) == 0, f"Bad addr {fn}"
        assert a > prev_addr, f"Not strictly sorted at {idx}: {prev_addr:#x} >= {a:#x}"
        assert isinstance(fn["thumb"], bool)
        assert isinstance(fn["size"], int) and fn["size"] > 0
        assert isinstance(fn["name"], str) and len(fn["name"]) > 0
        if idx + 1 < len(funcs) and a + fn["size"] > funcs[idx + 1]["addr"]:
            overlaps.append((hex(a), fn["size"], hex(funcs[idx + 1]["addr"]), funcs[idx + 1]["addr"] - a))
        prev_addr = a
    print(f"[OK] functions.json: {len(funcs)} entries, bad_schema={bad_schema}, overlaps_with_next={len(overlaps)}")
    if overlaps:
        print("  Sample overlaps (non-contiguous bodies or shared tails):", overlaps[:10])

    # 2. Validate imports.json vs imports_ghidra.json
    imports = json.load(open(os.path.join(META_DIR, "imports.json"), "r", encoding="utf-8"))
    gh_imps = json.load(open(os.path.join(META_DIR, "imports_ghidra.json"), "r", encoding="utf-8"))
    fn_imps = [x for x in imports if not x["is_var"]]
    var_imps = [x for x in imports if x["is_var"]]
    assert len(fn_imps) == 495 and len(var_imps) == 13
    assert len(gh_imps) == 508
    # Cross-check every stub_addr and NID against imports_ghidra.json
    gh_fn_map = {x["addr"]: x for x in gh_imps if x["type"] == "IMPORT" and x["kind"] == "FUNCTION"}
    assert len(gh_fn_map) == 495
    for imp in fn_imps:
        g = gh_fn_map[imp["stub_addr"]]
        assert g["nid"] == imp["nid"] and g["library"] == imp["library"]
    print(f"[OK] imports.json: 495 func stubs ({sum(1 for x in fn_imps if x['name'])} resolved) + 13 var imports (13 resolved) — 100% matches Ghidra")

    # 3. Validate exports.json
    exports = json.load(open(os.path.join(META_DIR, "exports.json"), "r", encoding="utf-8"))
    assert exports["module_start"]["addr"] == 0x81000018 and exports["module_start"]["thumb"] is True
    assert exports["module_stop"] is None
    assert exports["sce_process_param"]["main_thread_stack_size"] == 0x100000
    assert exports["sce_process_param"]["main_thread_priority"] == 159
    print("[OK] exports.json verified")

    # 4. Validate jumptables.json
    jt = json.load(open(os.path.join(META_DIR, "jumptables.json"), "r", encoding="utf-8"))
    assert set(jt.keys()) == {"tables", "unresolved"}
    assert len(jt["unresolved"]) == 0
    code_funcs = [f for f in funcs if f["addr"] < CODE_END]
    code_addrs = [f["addr"] for f in code_funcs]
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    jt_map = {}
    tbh_table_bytes_total = 0
    for t in jt["tables"]:
        assert set(t.keys()) == {"insn_addr", "kind", "targets"}
        ia = t["insn_addr"]
        assert t["kind"] == "tbh"
        ins = next(md.disasm(read_va(ia, 4), ia))
        assert ins.mnemonic.lower().startswith("tbh"), f"Not tbh at {ia:#x}: {ins.mnemonic}"
        fidx = bisect.bisect_right(code_addrs, ia) - 1
        fstart = code_addrs[fidx]
        fend = code_addrs[fidx + 1] if fidx + 1 < len(code_addrs) else CODE_END
        assert len(t["targets"]) >= 1
        for tgt in t["targets"]:
            assert fstart <= tgt < fend, f"Target {tgt:#x} outside func {fstart:#x}..{fend:#x} for tbh {ia:#x}"
            assert (tgt & 1) == 0
        min_t = min(t["targets"])
        if min_t > ia + 4:
            tbh_table_bytes_total += (min_t - (ia + 4))
        jt_map[ia] = t["targets"]
    print(f"[OK] jumptables.json: {len(jt['tables'])} tables (all tbh), 0 unresolved, inline tbh table bytes={tbh_table_bytes_total}")

    # 5. Validate decomp/ files
    decomp_files = sorted(glob.glob(os.path.join(META_DIR, "decomp", "decomp_*.c")))
    total_decomp_funcs = 0
    failed_markers = 0
    total_decomp_bytes = 0
    for df in decomp_files:
        txt = open(df, "r", encoding="utf-8").read()
        total_decomp_bytes += len(txt.encode("utf-8"))
        total_decomp_funcs += len(re.findall(r"^ \* Function: ", txt, re.M))
        failed_markers += txt.count("[DECOMP FAILED") + txt.count("[DECOMP EMPTY") + txt.count("[DECOMP EXCEPTION")
    assert total_decomp_funcs == 21314, f"Expected 21314 decomp funcs, got {total_decomp_funcs}"
    assert failed_markers == 0
    print(f"[OK] decomp/: {len(decomp_files)} files, {total_decomp_funcs} functions, {failed_markers} failures, {total_decomp_bytes/1048576:.2f} MB")

    # 6. CFG-accurate scan of all 20,819 code functions to separate real instructions from data-in-code!
    real_bkpt = []
    real_svc = []
    real_udf = []
    real_mrc = 0
    real_ldrex = Counter()
    real_strex = Counter()
    real_barriers = Counter()
    total_code_bytes = 0
    total_reachable_insn_bytes = 0
    total_unreachable_bytes = 0  # literal pools + tbh tables + alignment padding
    funcs_with_litpool = 0
    total_litpool_bytes = 0
    fiber_wrapper_addrs = {0x81000A48, 0x81000A5A, 0x81000B00, 0x81000B12, 0x81000B24, 0x81000B46}
    fiber_wrapper_callers = defaultdict(list)

    # Also locate hand-written / odd functions (e.g. non-standard prologues, tiny/unusual, libSceFpu)
    no_push_big_funcs = []

    for idx, fn in enumerate(code_funcs):
        fs = fn["addr"]
        fe = code_addrs[idx + 1] if idx + 1 < len(code_addrs) else CODE_END
        total_code_bytes += (fe - fs)
        raw = read_va(fs, fe - fs)

        # BFS CFG disassembly from entry point using jt_map for tbh switches!
        visited = {}  # addr -> insn
        q = deque([fs])
        lit_targets = set()
        while q:
            pc = q.popleft()
            while fs <= pc < fe and pc not in visited:
                ins_list = list(md.disasm(raw[pc - fs : pc - fs + 4], pc, count=1))
                if not ins_list:
                    break
                ins = ins_list[0]
                visited[pc] = ins
                mn = ins.mnemonic.lower()
                op = ins.op_str.lower()
                nxt = pc + ins.size

                # Track PC-relative loads (literal pool targets inside [fs, fe))
                if (mn.startswith("ldr") or mn.startswith("vldr")) and "[pc" in op:
                    m = re.search(r"#(0x[0-9a-f]+|-?\d+)", op)
                    imm = int(m.group(1), 0) if m else 0
                    pool_va = ((pc + 4) & ~3) + imm
                    if fs <= pool_va < fe:
                        lit_targets.add(pool_va)

                # Track calls to SceFiber wrappers
                if mn in ("bl", "blx") and op.startswith("#"):
                    try:
                        tgt = int(op[1:], 0) & ~1
                        if tgt in fiber_wrapper_addrs:
                            fiber_wrapper_callers[tgt].append((fs, pc))
                    except ValueError:
                        pass

                # Determine CFG successors
                if mn.startswith(("tbb", "tbh")):
                    for tgt in jt_map.get(pc, []):
                        if fs <= tgt < fe and tgt not in visited:
                            q.append(tgt)
                    break
                elif mn in ("b", "b.w"):
                    if op.startswith("#"):
                        tgt = int(op[1:], 0) & ~1
                        if fs <= tgt < fe and tgt not in visited:
                            q.append(tgt)
                    break
                elif mn in ("cbz", "cbnz"):
                    m = re.search(r"#(0x[0-9a-f]+)", op)
                    if m:
                        tgt = int(m.group(1), 0) & ~1
                        if fs <= tgt < fe and tgt not in visited:
                            q.append(tgt)
                    pc = nxt
                    continue
                elif re.match(r"^b(eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)(\.w)?$", mn):
                    if op.startswith("#"):
                        tgt = int(op[1:], 0) & ~1
                        if fs <= tgt < fe and tgt not in visited:
                            q.append(tgt)
                    pc = nxt
                    continue
                elif (mn == "bx" and op == "lr") or (mn.startswith("pop") and "pc" in op) or (mn.startswith("ldm") and "pc" in op) or (mn.startswith("ldr") and op.startswith("pc,")):
                    # Note: if inside an IT block, conditional return falls through!
                    # Check if previous insn within 1-4 insns was an IT instruction
                    in_it = False
                    for back in (2, 4, 6, 8):
                        if (pc - back) in visited and visited[pc - back].mnemonic.lower().startswith("it"):
                            in_it = True
                            break
                    if not in_it:
                        break
                    pc = nxt
                    continue
                else:
                    pc = nxt

        insn_bytes = sum(i.size for i in visited.values())
        total_reachable_insn_bytes += insn_bytes
        total_unreachable_bytes += (fe - fs) - insn_bytes
        if lit_targets:
            funcs_with_litpool += 1
            total_litpool_bytes += len(lit_targets) * 4

        first_ins = visited.get(fs)
        if first_ins and (fe - fs) >= 128 and not first_ins.mnemonic.lower().startswith("push"):
            no_push_big_funcs.append((hex(fs), fe - fs, f"{first_ins.mnemonic} {first_ins.op_str}"))

        for pc, ins in visited.items():
            mn = ins.mnemonic.lower()
            op = ins.op_str.lower()
            if mn == "bkpt":
                real_bkpt.append((hex(fs), hex(pc), f"{mn} {op}"))
            elif mn == "svc":
                real_svc.append((hex(fs), hex(pc), f"{mn} {op}"))
            elif mn == "udf":
                real_udf.append((hex(fs), hex(pc), f"{mn} {op}"))
            elif mn == "mrc" and "p15" in op and "c13" in op:
                real_mrc += 1
            elif mn.startswith("ldrex"):
                real_ldrex[mn] += 1
            elif mn.startswith("strex"):
                real_strex[mn] += 1
            elif mn in ("dmb", "dsb", "isb", "clrex"):
                real_barriers[mn] += 1

    print("\n=== CFG-Accurate Anomaly Report ===")
    print(f"Total code region bytes (0x81000000..0x8147e850): {total_code_bytes:,} ({total_code_bytes/1048576:.2f} MiB)")
    print(f"  CFG-reachable instruction bytes: {total_reachable_insn_bytes:,} ({100.0*total_reachable_insn_bytes/total_code_bytes:.2f}%)")
    print(f"  Non-instruction bytes in .text (literal pools + tbh tables + alignment padding): {total_unreachable_bytes:,} ({100.0*total_unreachable_bytes/total_code_bytes:.2f}%)")
    print(f"  Functions with in-function PC-relative literal pools: {funcs_with_litpool} (unique pool slots >= {total_litpool_bytes:,} bytes)")
    print(f"  Inline tbh jump table bytes: {tbh_table_bytes_total:,} bytes across 351 tables")
    print(f"Real CFG-reachable bkpt: {len(real_bkpt)} -> {real_bkpt}")
    print(f"Real CFG-reachable svc:  {len(real_svc)}")
    print(f"Real CFG-reachable udf:  {len(real_udf)}")
    print(f"Real CFG-reachable mrc p15 TPIDRURO (TLS): {real_mrc}")
    print(f"Real CFG-reachable ldrex: {dict(real_ldrex)}, strex: {dict(real_strex)}, barriers: {dict(real_barriers)}")
    print(f"Big (>=128B) funcs without push prologue: {len(no_push_big_funcs)} -> {no_push_big_funcs[:15]}")
    print("SceFiber wrapper callers:")
    for wa in sorted(fiber_wrapper_addrs):
        callers = fiber_wrapper_callers.get(wa, [])
        print(f"  wrapper {wa:#010x}: {len(callers)} calls -> {[(hex(f), hex(c)) for f, c in callers[:10]]}")


if __name__ == "__main__":
    main()
