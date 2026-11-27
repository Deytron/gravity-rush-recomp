#!/usr/bin/env python3
# Merges NID data from vitasdk/vita-headers (MIT, Copyright 2017 vitasdk), Vita3K nids.inc
# (GPL-2.0-or-later, Copyright Vita3K team) and VitaLoaderRedux. Distributed under GPL-2.0-or-later
# (see LICENSE and THIRD_PARTY_NOTICES.md).
"""Build a comprehensive Vita NID database YAML compatible with VitaLoaderRedux (yamlbeans).

Merges:
  1. Current vitasdk/vita-headers db/360, db/363, db/0.990, db/0.931 YAML files
  2. Vita3K nids.inc (NID and VAR_NID entries)
  3. VitaLoaderRedux BuiltinNIDDatabase.yaml
  4. Legacy local vita-headers db.yml (fill gaps only)

Writes meta/db.yml in strict version-2/3 YAML format accepted
by VitaLoaderRedux's NIDDatabase (yamlbeans).
"""

import os
import re
import zipfile
import yaml

META_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
VITA_HEADERS_ZIP = os.path.join(META_DIR, "_vita_headers.zip")
VITA3K_NIDS_INC = os.path.join(META_DIR, "..", "vita3k", "vita3k", "nids", "include", "nids", "nids.inc")
VLR_BUILTIN_YAML = os.environ.get("VLR_BUILTIN_YAML", "BuiltinNIDDatabase.yaml")  # from the VitaLoaderRedux Ghidra extension
OLD_DB_YML = os.environ.get("VITA_HEADERS_DB", "vita-headers/db.yml")
OUT_DB_YML = os.path.join(META_DIR, "db.yml")


def normalize_nid(v):
    if isinstance(v, int):
        return v & 0xFFFFFFFF
    if isinstance(v, str):
        return int(v, 0) & 0xFFFFFFFF
    raise ValueError(f"Unsupported NID value: {v!r}")


class MergedDB:
    def __init__(self):
        # modules[mod_name] = {"nid": int, "libraries": {lib_name: {"nid": int, "kernel": bool, "functions": {nid: name}, "variables": {nid: name}}}}
        self.modules = {}
        # Track global library -> (mod_name, lib_dict) to avoid splitting same library across modules unnecessarily
        self.lib_to_mod = {}

    def _get_or_create_lib(self, mod_name, lib_name, mod_nid=0, lib_nid=0, kernel=False):
        if lib_name in self.lib_to_mod:
            existing_mod = self.lib_to_mod[lib_name]
            lib = self.modules[existing_mod]["libraries"][lib_name]
            if lib["nid"] == 0 and lib_nid:
                lib["nid"] = lib_nid
            return lib
        mod = self.modules.setdefault(mod_name, {"nid": mod_nid or 0, "libraries": {}})
        if mod["nid"] == 0 and mod_nid:
            mod["nid"] = mod_nid
        lib = mod["libraries"].setdefault(
            lib_name,
            {"nid": lib_nid or 0, "kernel": bool(kernel), "functions": {}, "variables": {}},
        )
        self.lib_to_mod[lib_name] = mod_name
        return lib

    def merge_yaml_dict(self, data, overwrite=False):
        if not data or "modules" not in data or not data["modules"]:
            return
        for mod_name, mod_data in data["modules"].items():
            if not mod_data:
                continue
            mod_nid = normalize_nid(mod_data.get("nid", mod_data.get("fingerprint", 0)))
            libs = mod_data.get("libraries") or {}
            for lib_name, lib_data in libs.items():
                if not lib_data:
                    continue
                lib_nid = normalize_nid(lib_data.get("nid", 0))
                kernel = bool(lib_data.get("kernel", False))
                lib = self._get_or_create_lib(mod_name, lib_name, mod_nid, lib_nid, kernel)
                for fn_name, fn_nid in (lib_data.get("functions") or {}).items():
                    nid = normalize_nid(fn_nid)
                    if overwrite or nid not in lib["functions"]:
                        lib["functions"][nid] = str(fn_name)
                for var_name, var_nid in (lib_data.get("variables") or {}).items():
                    nid = normalize_nid(var_nid)
                    if overwrite or nid not in lib["variables"]:
                        lib["variables"][nid] = str(var_name)

    def merge_nids_inc(self, path, overwrite=False):
        mod_re = re.compile(r'^//\s*Module\s+"([^"]+)"')
        lib_re = re.compile(r'^//\s*Library\s+"([^"]+)"')
        nid_re = re.compile(r'^(NID|VAR_NID)\s*\(\s*([^,\s]+)\s*,\s*(0x[0-9a-fA-F]+|\d+)\s*\)')
        cur_mod = "Vita3K_Misc"
        cur_lib = None
        added_fn = 0
        added_var = 0
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                s = line.strip()
                m = mod_re.match(s)
                if m:
                    cur_mod = m.group(1)
                    continue
                m = lib_re.match(s)
                if m:
                    cur_lib = m.group(1)
                    continue
                m = nid_re.match(s)
                if m and cur_lib:
                    kind, sym_name, nid_str = m.group(1), m.group(2), m.group(3)
                    nid = normalize_nid(nid_str)
                    lib = self._get_or_create_lib(cur_mod, cur_lib)
                    if kind == "NID":
                        if overwrite or nid not in lib["functions"]:
                            lib["functions"][nid] = sym_name
                            added_fn += 1
                    else:
                        if overwrite or nid not in lib["variables"]:
                            lib["variables"][nid] = sym_name
                            added_var += 1
        return added_fn, added_var


def safe_yaml_key(k):
    # Quote keys that might confuse yamlbeans (e.g., starting with special chars or containing colons/spaces)
    if re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', k):
        return k
    escaped = k.replace('\\', '\\\\').replace('"', '\\"')
    return f'"{escaped}"'


def main():
    db = MergedDB()

    # 1. vitasdk/vita-headers zip (360 first, then 363, 0.990, 0.931)
    with zipfile.ZipFile(VITA_HEADERS_ZIP, "r") as z:
        all_ymls = [n for n in z.namelist() if "/db/" in n and n.endswith(".yml")]
        priority = ["/db/360/", "/db/363/", "/db/0.990/", "/db/0.931/"]
        ordered = []
        for p in priority:
            ordered.extend(sorted([n for n in all_ymls if p in n]))
        for n in sorted(all_ymls):
            if n not in ordered:
                ordered.append(n)
        for name in ordered:
            raw = z.read(name).decode("utf-8", errors="replace")
            parsed = yaml.safe_load(raw)
            db.merge_yaml_dict(parsed, overwrite=False)
    print(f"After vitasdk/vita-headers: {len(db.modules)} modules, {len(db.lib_to_mod)} libraries")

    # 2. Vita3K nids.inc
    if os.path.exists(VITA3K_NIDS_INC):
        af, av = db.merge_nids_inc(VITA3K_NIDS_INC, overwrite=False)
        print(f"Added from Vita3K nids.inc: +{af} functions, +{av} variables")

    # 3. VitaLoaderRedux BuiltinNIDDatabase.yaml
    if os.path.exists(VLR_BUILTIN_YAML):
        with open(VLR_BUILTIN_YAML, "r", encoding="utf-8") as f:
            db.merge_yaml_dict(yaml.safe_load(f), overwrite=False)

    # 4. Old 2017 vita-headers db.yml (fill gaps only)
    if os.path.exists(OLD_DB_YML):
        with open(OLD_DB_YML, "r", encoding="utf-8") as f:
            db.merge_yaml_dict(yaml.safe_load(f), overwrite=False)

    # 5. Confirmed usermode SceThreadmgr aliases from early Vita SDKs (same NIDs as SceThreadmgrCoredumpTime/ForDriver)
    tm_lib = db._get_or_create_lib("SceKernelThreadMgr", "SceThreadmgr")
    tm_lib["functions"].setdefault(0x0C8A38E1, "sceKernelExitThread")
    tm_lib["functions"].setdefault(0x01414F0B, "sceKernelGetThreadCurrentPriority")

    # Write clean YAML strictly matching VitaLoaderRedux DB_File schema
    # Note: In DB_Library, functions/variables are Map<String, Long> (name -> nid),
    # so ensure unique symbol names per library!
    total_fn = 0
    total_var = 0
    lines = [
        "version: 2",
        "firmware: 3.60",
        "modules:",
    ]
    for mod_name in sorted(db.modules.keys()):
        mod = db.modules[mod_name]
        lines.append(f"  {safe_yaml_key(mod_name)}:")
        lines.append(f"    nid: 0x{mod['nid']:08X}")
        lines.append("    libraries:")
        for lib_name in sorted(mod["libraries"].keys()):
            lib = mod["libraries"][lib_name]
            lines.append(f"      {safe_yaml_key(lib_name)}:")
            lines.append(f"        kernel: {'true' if lib['kernel'] else 'false'}")
            lines.append(f"        nid: 0x{lib['nid']:08X}")
            if lib["functions"]:
                lines.append("        functions:")
                used_names = set()
                for nid, fn_name in sorted(lib["functions"].items(), key=lambda kv: (kv[1], kv[0])):
                    out_name = fn_name
                    if out_name in used_names:
                        out_name = f"{fn_name}_{nid:08X}"
                    used_names.add(out_name)
                    lines.append(f"          {safe_yaml_key(out_name)}: 0x{nid:08X}")
                    total_fn += 1
            if lib["variables"]:
                lines.append("        variables:")
                used_names = set()
                for nid, var_name in sorted(lib["variables"].items(), key=lambda kv: (kv[1], kv[0])):
                    out_name = var_name
                    if out_name in used_names:
                        out_name = f"{var_name}_{nid:08X}"
                    used_names.add(out_name)
                    lines.append(f"          {safe_yaml_key(out_name)}: 0x{nid:08X}")
                    total_var += 1

    with open(OUT_DB_YML, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")

    print(f"Wrote {OUT_DB_YML}: {len(db.modules)} modules, {len(db.lib_to_mod)} libraries, {total_fn} functions, {total_var} variables")


if __name__ == "__main__":
    main()
