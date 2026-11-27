/* Differential-test driver: runs recompiled functions on states produced by difftest.py.
 * usage: driver <eboot.elf> <cases.bin> <start_index>
 * Prints one line per case:  <idx> <status> <addr> r0..r14 n z c v q ge <page-hashes...>  */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <windows.h>
#include "guest.h"

extern jmp_buf g_rt_abort;
extern int g_rt_abort_armed;
extern uint32_t g_rt_abort_kind, g_rt_abort_addr;

static uint8_t *g_mem;
static uint8_t *g_seg1_init; static uint32_t g_seg1_addr, g_seg1_size;
static int g_cur = -1;

static uint32_t crc_table[256];
static void crc_init(void) {
    for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; crc_table[i] = c; }
}
static uint32_t crc32b(const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu; while (n--) c = crc_table[(c ^ *p++) & 0xff] ^ (c >> 8); return c ^ 0xffffffffu;
}

static void commit(uint32_t a, uint32_t size) {
    uint32_t lo = a & ~0xfffu, hi = (a + size + 0xfff) & ~0xfffu;
    if (!VirtualAlloc(g_mem + lo, hi - lo, MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "commit fail %08x\n", a); exit(4); }
}

static LONG WINAPI crash_handler(EXCEPTION_POINTERS *ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION) {
        printf("%d CRASH %08lx\n", g_cur, (unsigned long)code);
        fflush(stdout);
        _exit(3);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static volatile LONG g_tick;
static DWORD WINAPI watchdog(LPVOID arg) {
    (void)arg;
    LONG last = -1; int same = 0;
    for (;;) {
        Sleep(250);
        LONG t = g_tick;
        if (t == last && g_cur >= 0) { if (++same >= 12) { printf("%d HANG 0\n", g_cur); fflush(stdout); _exit(3); } }
        else { same = 0; last = t; }
    }
    return 0;
}

static uint32_t rd32(FILE *f) { uint32_t v; if (fread(&v, 4, 1, f) != 1) { fprintf(stderr, "short read\n"); exit(5); } return v; }

static void load_elf(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(n); fread(d, 1, n, f); fclose(f);
    uint32_t phoff; memcpy(&phoff, d + 28, 4); uint16_t phnum; memcpy(&phnum, d + 44, 2);
    int seg = 0;
    for (int i = 0; i < phnum; i++) {
        uint32_t ph[8]; memcpy(ph, d + phoff + 32 * i, 32);
        if (ph[0] != 1) continue;
        commit(ph[2], ph[5]);
        memset(g_mem + ph[2], 0, ph[5]);
        memcpy(g_mem + ph[2], d + ph[1], ph[4]);
        if (seg == 1) { g_seg1_addr = ph[2]; g_seg1_size = ph[5]; g_seg1_init = malloc(ph[5]); memcpy(g_seg1_init, g_mem + ph[2], ph[5]); }
        seg++;
    }
    free(d);
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: driver elf cases start\n"); return 1; }
    crc_init();
    g_mem = VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
    if (!g_mem) { fprintf(stderr, "reserve failed\n"); return 1; }
    load_elf(argv[1]);
    AddVectoredExceptionHandler(1, crash_handler);
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    FILE *f = fopen(argv[2], "rb"); if (!f) { perror(argv[2]); return 1; }
    int start = atoi(argv[3]);
    uint32_t magic = rd32(f), ncases = rd32(f);
    if (magic != 0x31545247u) { fprintf(stderr, "bad magic\n"); return 1; }
    static GuestCtx ctx;
    uint8_t *buf = malloc(1 << 24);
    for (uint32_t ci = 0; ci < ncases; ci++) {
        uint32_t entry = rd32(f);
        uint32_t regs[16]; for (int i = 0; i < 16; i++) regs[i] = rd32(f);
        uint32_t fl[6]; for (int i = 0; i < 6; i++) fl[i] = rd32(f);
        uint32_t tls = rd32(f);
        uint32_t nreg = rd32(f);
        int skip = (int)ci < start;
        if (!skip) memcpy(g_mem + g_seg1_addr, g_seg1_init, g_seg1_size);
        for (uint32_t r = 0; r < nreg; r++) {
            uint32_t a = rd32(f), sz = rd32(f);
            if (fread(buf, 1, sz, f) != sz) { fprintf(stderr, "short region\n"); return 5; }
            if (!skip) { commit(a, sz); memcpy(g_mem + a, buf, sz); }
        }
        uint32_t nh = rd32(f);
        uint32_t ha[64], hs[64];
        for (uint32_t i = 0; i < nh; i++) { ha[i] = rd32(f); hs[i] = rd32(f); }
        uint32_t nv = rd32(f);   /* VFP regs: count of u32 */
        uint32_t vfp[64]; for (uint32_t i = 0; i < nv; i++) vfp[i] = rd32(f);
        if (skip) continue;
        memset(&ctx, 0, sizeof ctx);
        memcpy(ctx.r, regs, sizeof regs);
        ctx.n = fl[0]; ctx.z = fl[1]; ctx.c = fl[2]; ctx.v = fl[3]; ctx.q = fl[4]; ctx.ge = fl[5];
        ctx.tls = tls; ctx.mem = g_mem;
        for (uint32_t i = 0; i < nv && i < 64; i++) ctx.vfp.s[i] = vfp[i];
        g_cur = (int)ci; InterlockedIncrement(&g_tick);
        GuestFn fn = rt_lookup(entry);
        const char *status = "OK"; uint32_t saddr = 0;
        if (!fn) { status = "MISSING"; saddr = entry; }
        else {
            g_rt_abort_armed = 1;
            if (setjmp(g_rt_abort) == 0) fn(&ctx);
            else { status = g_rt_abort_kind == 1 ? "TRAP" : g_rt_abort_kind == 2 ? "MISSING" : "BADRET"; saddr = g_rt_abort_addr; }
            g_rt_abort_armed = 0;
        }
        printf("%u %s %08x", ci, status, saddr);
        for (int i = 0; i < 15; i++) printf(" %08x", ctx.r[i]);
        printf(" %u %u %u %u %u %x", ctx.n, ctx.z, ctx.c, ctx.v, ctx.q, ctx.ge);
        for (uint32_t i = 0; i < nh; i++)
            for (uint32_t p = 0; p < hs[i]; p += 4096) printf(" %08x", crc32b(g_mem + ha[i] + p, 4096));
        printf(" |");
        for (uint32_t i = 0; i < nv && i < 64; i++) printf(" %08x", ctx.vfp.s[i]);
        printf(" %08x\n", ctx.fpscr);
        fflush(stdout);
    }
    fflush(stdout);
    return 0;
}
