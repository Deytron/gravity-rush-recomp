/* loader.c — maps the fixed-address eboot (ET_SCE_EXEC), parses module_info / imports / exports /
 * sceProcessParam, records import stubs (stub address -> NID) and var-import placeholders.
 *
 * Game-shipped modules (sce_module/libc, libfios2, libult): NOT loaded. libc (SceLibc/SceLibm/
 * SceLibstdcxx) and libfios2 (SceFios2) are reimplemented natively (libc.c, fios.c); libult (SceUlt)
 * is not imported by the eboot at all.
 *
 * Var imports: the linker pre-filled every reference to an imported variable with a unique 4-byte
 * placeholder address (0x81482118.. for this eboot) — including movw/movt pairs baked into code.
 * So we keep the placeholder as the variable's address: pointer-typed vars (_Ctype, _Touptab,
 * _Tolotab) get their value written there, FILE vars (_Stdin/_Stdout/_Stderr) are recognised by
 * address in native stdio, C++ vtables are only touched on exception paths.
 *
 * SCE relocation format (only needed if modules are ever loaded relocatable; documented for the
 * recompiler request in recomp/REQUESTS.md): a stream of 32-bit-word entries, low 4 bits = format.
 *   fmt0 (12B): [fmt:4 symseg:4 code:8 patchseg:4 code2:8 dist2:4][addend][offset]
 *   fmt1 (8B) : [fmt:4 symseg:4 code:8 patchseg:4 offlo:12][offhi:10 addend:22]
 *   fmt2 (8B) : [fmt:4 symseg:4 code:8 offset:16][addend]          (offset relative to previous)
 *   fmt3..9   : compressed movw/movt pairs and runs of Abs32 relative to the previous entry.
 *   var-import tables use fmt1alt [fmt:4 patchseg:4 code:8 addend:16][offset] and
 *   fmt2alt [fmt:4 patchseg:4 code:8 pad:16][offset][addend], symval = imported address.
 *   codes: 2 Abs32, 3 Rel32, 10 ThumbCall, 28 Call, 29 Jump24, 38 Target1, 41 Target2, 42 Prel31,
 *          43/44 MovwAbsNc/MovtAbs, 47/48 Thumb movw/movt.
 */
#include "rt.h"
#include <stdlib.h>
#include <string.h>

ModuleImage g_eboot;

typedef struct { uint32_t stub, nid; const char *lib; } StubEnt;
static StubEnt *g_stubs; static int g_nstubs;
typedef struct { uint32_t nid, addr; } VarEnt;
static VarEnt g_vars[64]; static int g_nvars;

static int stub_cmp(const void *a, const void *b) {
    uint32_t x = ((const StubEnt *)a)->stub, y = ((const StubEnt *)b)->stub;
    return x < y ? -1 : x > y;
}

uint32_t loader_stub_to_nid(uint32_t stub) {
    stub &= ~1u;
    int lo = 0, hi = g_nstubs - 1;
    while (lo <= hi) {
        int m = (lo + hi) >> 1;
        if (g_stubs[m].stub == stub) return g_stubs[m].nid;
        if (g_stubs[m].stub < stub) lo = m + 1; else hi = m - 1;
    }
    return 0;
}
const char *loader_nid_lib(uint32_t nid) {
    for (int i = 0; i < g_nstubs; i++) if (g_stubs[i].nid == nid) return g_stubs[i].lib;
    return "?";
}
uint32_t loader_var_addr(uint32_t nid) {
    for (int i = 0; i < g_nvars; i++) if (g_vars[i].nid == nid) return g_vars[i].addr;
    return 0;
}

static uint32_t thumb_mov_imm(uint32_t a) {
    uint16_t h1 = rt_r16_g(a), h2 = rt_r16_g(a + 2);
    return ((h1 & 0xfu) << 12) | (((h1 >> 10) & 1u) << 11) | (((h2 >> 12) & 7u) << 8) | (h2 & 0xffu);
}

/* decode the first relocation of a var import reftable to recover the placeholder address */
static uint32_t var_placeholder(uint32_t reftab) {
    uint32_t hdr = rt_r32_g(reftab);
    uint32_t n = (hdr >> 4) & 0xffffff;
    uint32_t o = reftab + 4, end = reftab + n;
    uint32_t lo = 0; int have_lo = 0;
    while (o < end) {
        uint32_t w = rt_r32_g(o), fmt = w & 0xf, seg = (w >> 4) & 0xf, code = (w >> 8) & 0xff, off, add;
        if (fmt == 1) { add = w >> 16; off = rt_r32_g(o + 4); o += 8; }
        else if (fmt == 2) { off = rt_r32_g(o + 4); add = rt_r32_g(o + 8); o += 12; }
        else return 0;
        if (seg >= g_eboot.seg_count) return 0;
        uint32_t p = g_eboot.seg_vaddr[seg] + off;
        if (code == 2 || code == 38) return rt_r32_g(p) - add;
        if (code == 47) { lo = thumb_mov_imm(p); have_lo = 1; }
        if (code == 48 && have_lo) return ((thumb_mov_imm(p) << 16) | lo) - add;
        if (code == 43) { uint32_t i = rt_r32_g(p); lo = (i & 0xfff) | ((i >> 4) & 0xf000); have_lo = 1; }
        if (code == 44 && have_lo) { uint32_t i = rt_r32_g(p); return ((((i & 0xfff) | ((i >> 4) & 0xf000)) << 16) | lo) - add; }
    }
    return 0;
}

bool loader_load_eboot(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { RT_LOGE("loader: cannot open %s", path); return false; }
    fseek(f, 0, SEEK_END); long fsz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc((size_t)fsz);
    if (fread(d, 1, (size_t)fsz, f) != (size_t)fsz) { fclose(f); free(d); return false; }
    fclose(f);
    if (memcmp(d, "\x7f" "ELF", 4) != 0) { RT_LOGE("loader: %s is not an ELF (decrypted eboot.bin.elf needed)", path); free(d); return false; }
    uint16_t etype; memcpy(&etype, d + 16, 2);
    uint32_t entry, phoff; uint16_t phnum;
    memcpy(&entry, d + 24, 4); memcpy(&phoff, d + 28, 4); memcpy(&phnum, d + 44, 2);
    RT_LOGI("loader: %s e_type=%04x entry=%08x phnum=%d", path, etype, entry, phnum);
    if (etype != 0xFE00) RT_LOGW("loader: e_type %04x is not ET_SCE_EXEC; loading at file vaddrs anyway", etype);

    uint32_t seg0_off = 0;
    memset(&g_eboot, 0, sizeof g_eboot);
    for (int i = 0; i < phnum; i++) {
        uint32_t ph[8]; memcpy(ph, d + phoff + 32 * i, 32);
        if (ph[0] != 1) continue;
        uint32_t off = ph[1], va = ph[2], fsz2 = ph[4], msz = ph[5];
        if (g_eboot.seg_count == 0) seg0_off = off;
        mem_commit(va, msz);
        memcpy(g_mem + va, d + off, fsz2);
        memset(g_mem + va + fsz2, 0, msz - fsz2);
        g_eboot.seg_vaddr[g_eboot.seg_count] = va;
        g_eboot.seg_memsz[g_eboot.seg_count] = msz;
        g_eboot.seg_count++;
        RT_LOGI("loader: seg%d %08x filesz %x memsz %x flags %x", i, va, fsz2, msz, ph[6]);
    }
    (void)seg0_off;
    free(d);

    uint32_t base = g_eboot.seg_vaddr[0];
    uint32_t mi = base + (entry & 0x3fffffff);   /* fixed exec: e_entry = module_info offset in seg0 */
    g_eboot.module_info = mi;
    char name[28]; memcpy(name, g_mem + mi + 4, 27); name[27] = 0;
    uint32_t exp_top = rt_r32_g(mi + 0x24), exp_end = rt_r32_g(mi + 0x28);
    uint32_t imp_top = rt_r32_g(mi + 0x2c), imp_end = rt_r32_g(mi + 0x30);
    g_eboot.tls_init = rt_r32_g(mi + 0x38) ? base + rt_r32_g(mi + 0x38) : 0;
    g_eboot.tls_filesz = rt_r32_g(mi + 0x3c);
    g_eboot.tls_memsz = rt_r32_g(mi + 0x40);
    RT_LOGI("loader: module '%s' nid %08x tls init %08x filesz %x memsz %x", name, rt_r32_g(mi + 0x34),
            g_eboot.tls_init, g_eboot.tls_filesz, g_eboot.tls_memsz);

    /* exports */
    for (uint32_t o = base + exp_top; o < base + exp_end;) {
        uint16_t size = rt_r16_g(o), nf = rt_r16_g(o + 6), nv = rt_r16_g(o + 8);
        uint32_t nidt = rt_r32_g(o + 0x18), entt = rt_r32_g(o + 0x1c);
        for (uint32_t i = 0; i < (uint32_t)nf + nv; i++) {
            uint32_t nid = rt_r32_g(nidt + 4 * i), e = rt_r32_g(entt + 4 * i);
            if (nid == 0x935CD196) g_eboot.module_start = e;
            else if (nid == 0x79F8E492) g_eboot.module_stop = e;
            else if (nid == 0x70FBA1E7) g_eboot.proc_param = e;
        }
        if (!size) break;
        o += size;
    }
    RT_LOGI("loader: module_start %08x process_param %08x", g_eboot.module_start, g_eboot.proc_param);

    /* imports */
    int cap = 1024; g_stubs = (StubEnt *)malloc(sizeof(StubEnt) * cap); g_nstubs = 0;
    for (uint32_t o = base + imp_top; o < base + imp_end;) {
        uint16_t size = rt_r16_g(o), nf = rt_r16_g(o + 6), nv = rt_r16_g(o + 8);
        uint32_t libname, fnt, fet, vnt, vet;
        if (size == 0x34) { libname = rt_r32_g(o + 0x14); fnt = rt_r32_g(o + 0x1c); fet = rt_r32_g(o + 0x20); vnt = rt_r32_g(o + 0x24); vet = rt_r32_g(o + 0x28); }
        else              { libname = rt_r32_g(o + 0x10); fnt = rt_r32_g(o + 0x14); fet = rt_r32_g(o + 0x18); vnt = rt_r32_g(o + 0x1c); vet = rt_r32_g(o + 0x20); }
        const char *lib = libname ? (const char *)(g_mem + libname) : "?";
        for (uint32_t i = 0; i < nf; i++) {
            if (g_nstubs == cap) { cap *= 2; g_stubs = (StubEnt *)realloc(g_stubs, sizeof(StubEnt) * cap); }
            g_stubs[g_nstubs].stub = rt_r32_g(fet + 4 * i);
            g_stubs[g_nstubs].nid = rt_r32_g(fnt + 4 * i);
            g_stubs[g_nstubs].lib = lib;
            g_nstubs++;
        }
        for (uint32_t i = 0; i < nv && g_nvars < 64; i++) {
            uint32_t nid = rt_r32_g(vnt + 4 * i), ref = rt_r32_g(vet + 4 * i);
            uint32_t ph = var_placeholder(ref);
            g_vars[g_nvars].nid = nid; g_vars[g_nvars].addr = ph; g_nvars++;
            RT_LOGI("loader: var import %s %08x (%s) placeholder %08x", lib, nid, imports_name(nid), ph);
        }
        if (!size) break;
        o += size;
    }
    qsort(g_stubs, (size_t)g_nstubs, sizeof(StubEnt), stub_cmp);
    RT_LOGI("loader: %d function import stubs, %d var imports", g_nstubs, g_nvars);

    /* sceProcessParam */
    uint32_t pp = g_eboot.proc_param;
    g_eboot.main_prio = 160; g_eboot.main_stack = 256 * 1024; g_eboot.libc_heap_size = 64u << 20;
    snprintf(g_eboot.main_name, sizeof g_eboot.main_name, "main_thread");
    if (pp && rt_r32_g(pp + 4) == 0x32505350 /* 'PSP2' */) {
        uint32_t p;
        if ((p = rt_r32_g(pp + 0x10))) snprintf(g_eboot.main_name, sizeof g_eboot.main_name, "%s", (const char *)(g_mem + p));
        if ((p = rt_r32_g(pp + 0x14))) g_eboot.main_prio = rt_r32_g(p);
        if ((p = rt_r32_g(pp + 0x18))) g_eboot.main_stack = rt_r32_g(p);
        if ((p = rt_r32_g(pp + 0x1c))) g_eboot.main_attr = rt_r32_g(p);
        if ((p = rt_r32_g(pp + 0x28))) g_eboot.main_affinity = rt_r32_g(p);
        uint32_t lp = rt_r32_g(pp + 0x2c);
        if (lp && (p = rt_r32_g(lp + 8))) g_eboot.libc_heap_size = rt_r32_g(p);
    }
    if (g_eboot.main_prio < 64 || g_eboot.main_prio > 191) g_eboot.main_prio = 160;
    RT_LOGI("loader: main thread '%s' prio %u stack %x attr %x; libc heap %u MB", g_eboot.main_name,
            g_eboot.main_prio, g_eboot.main_stack, g_eboot.main_attr, g_eboot.libc_heap_size >> 20);
    return true;
}

/* ---------------- symbols from meta/functions.json (optional, for crash reports) ---------------- */
typedef struct { uint32_t addr, size; char *name; } Sym;
static Sym *g_syms; static int g_nsyms;
static int sym_cmp(const void *a, const void *b) {
    uint32_t x = ((const Sym *)a)->addr, y = ((const Sym *)b)->addr; return x < y ? -1 : x > y;
}
void loader_load_symbols(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *s = (char *)malloc((size_t)n + 1);
    n = (long)fread(s, 1, (size_t)n, f); s[n] = 0; fclose(f);
    int cap = 1 << 16; g_syms = (Sym *)malloc(sizeof(Sym) * cap); g_nsyms = 0;
    for (char *p = s; (p = strchr(p, '{'));) {
        char *e = strchr(p, '}'); if (!e) break; *e = 0;
        char *a = strstr(p, "\"addr\""), *z = strstr(p, "\"size\""), *nm = strstr(p, "\"name\"");
        if (a) {
            if (g_nsyms == cap) { cap *= 2; g_syms = (Sym *)realloc(g_syms, sizeof(Sym) * cap); }
            Sym *y = &g_syms[g_nsyms++];
            y->addr = (uint32_t)strtoul(strchr(a, ':') + 1, NULL, 0);
            y->size = z ? (uint32_t)strtoul(strchr(z, ':') + 1, NULL, 0) : 0;
            y->name = NULL;
            if (nm) { char *q = strchr(strchr(nm, ':'), '"'); if (q) { char *q2 = strchr(q + 1, '"'); if (q2) { *q2 = 0; y->name = strdup(q + 1); } } }
        }
        p = e + 1;
    }
    free(s);
    qsort(g_syms, (size_t)g_nsyms, sizeof(Sym), sym_cmp);
    RT_LOGI("loader: %d symbols from %s", g_nsyms, path);
}
const char *loader_func_name(uint32_t addr) {
    addr &= ~1u;
    int lo = 0, hi = g_nsyms - 1, best = -1;
    while (lo <= hi) { int m = (lo + hi) >> 1; if (g_syms[m].addr <= addr) { best = m; lo = m + 1; } else hi = m - 1; }
    if (best < 0) return NULL;
    if (g_syms[best].size && addr >= g_syms[best].addr + g_syms[best].size) return NULL;
    return g_syms[best].name;
}
