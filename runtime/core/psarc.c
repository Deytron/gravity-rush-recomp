/* psarc.c — read-only PSARC archive access (zlib blocks), used by the native FIOS2 dearchiver.
 * Format (big-endian): header 32B {'PSAR', version, 'zlib', toc_len, toc_entry_size(30), n_entries,
 * block_size, flags}; TOC entries {md5[16], block_index u32, size u40, offset u40}; then a table of
 * compressed block sizes (u16 for 64KB blocks, 0 = stored full block). Entry 0 is the manifest
 * (newline-separated paths for entries 1..n-1). */
#include "psarc.h"
#include "inflate.h"
#include "rt_export.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <pthread.h>

typedef struct { uint32_t block; uint64_t size, offset; } PEntry;
typedef struct { char *name; int entry; } PName;
struct Psarc {
    FILE *f; pthread_mutex_t lock;
    uint32_t block_size, nentries, nblocks, flags;
    PEntry *e;
    uint32_t *bsz;
    uint64_t *boff;                /* file offset of each block (per-entry cumulative) */
    PName *names; int nnames;      /* sorted by normalized name */
    char **entry_name;
    /* single-block cache */
    int64_t cached_block; uint8_t *cache; uint32_t cache_len;
    uint8_t *zbuf;
};

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be40(const uint8_t *p) { return (uint64_t)p[0] << 32 | be32(p + 1); }

static void norm(char *dst, const char *src, size_t cap) {
    while (*src == '/' || *src == '\\') src++;
    size_t i = 0;
    for (; *src && i + 1 < cap; src++) {
        char ch = *src == '\\' ? '/' : (char)tolower((unsigned char)*src);
        if (ch == '/' && i && dst[i - 1] == '/') continue;
        dst[i++] = ch;
    }
    dst[i] = 0;
}
static int name_cmp(const void *a, const void *b) { return strcmp(((const PName *)a)->name, ((const PName *)b)->name); }

static int read_at(Psarc *p, uint64_t off, void *buf, size_t n) {
#ifdef _WIN32
    if (_fseeki64(p->f, (long long)off, SEEK_SET)) return -1;
#else
    if (fseeko(p->f, (off_t)off, SEEK_SET)) return -1;
#endif
    return fread(buf, 1, n, p->f) == n ? 0 : -1;
}

/* read uncompressed bytes of entry; returns bytes read or -1 */
static int64_t entry_read_locked(Psarc *p, int idx, uint64_t pos, void *dst, uint64_t len) {
    PEntry *e = &p->e[idx];
    if (pos >= e->size) return 0;
    if (len > e->size - pos) len = e->size - pos;
    uint8_t *out = (uint8_t *)dst;
    uint64_t done = 0;
    while (done < len) {
        uint64_t at = pos + done;
        uint32_t bi = (uint32_t)(at / p->block_size);
        uint32_t boff = (uint32_t)(at % p->block_size);
        int64_t gblock = (int64_t)e->block + bi;
        if (p->cached_block != gblock || p->cached_block < 0) {
            /* locate the block's file offset: entry offset + sizes of preceding blocks of this entry */
            uint64_t foff = p->boff[gblock];
            uint64_t remain = e->size - (uint64_t)bi * p->block_size;
            uint32_t ulen = remain < p->block_size ? (uint32_t)remain : p->block_size;
            uint32_t z = p->bsz[gblock];
            uint32_t zlen = z ? z : p->block_size;
            if (read_at(p, foff, p->zbuf, zlen)) return -1;
            if (z && zlen != ulen && p->zbuf[0] == 0x78) {
                size_t got = 0;
                int r = inflate_zlib(p->zbuf, zlen, p->cache, p->block_size, &got);
                if (r) { RT_LOGE("psarc: inflate error %d (entry %d block %u)", r, idx, bi); return -1; }
                p->cache_len = (uint32_t)got;
            } else {
                memcpy(p->cache, p->zbuf, ulen);
                p->cache_len = ulen;
            }
            p->cached_block = gblock;
        }
        uint32_t n = p->cache_len > boff ? p->cache_len - boff : 0;
        if (n == 0) break;
        if (n > len - done) n = (uint32_t)(len - done);
        memcpy(out + done, p->cache + boff, n);
        done += n;
    }
    return (int64_t)done;
}

Psarc *psarc_open(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t h[32];
    if (fread(h, 1, 32, f) != 32 || memcmp(h, "PSAR", 4) != 0) { fclose(f); return NULL; }
    if (memcmp(h + 8, "zlib", 4) != 0) { RT_LOGE("psarc: %s: unsupported compression %.4s", path, (const char *)h + 8); fclose(f); return NULL; }
    Psarc *p = (Psarc *)calloc(1, sizeof *p);
    p->f = f;
    pthread_mutex_init(&p->lock, NULL);
    uint32_t toc_len = be32(h + 12), esz = be32(h + 16);
    p->nentries = be32(h + 20); p->block_size = be32(h + 24); p->flags = be32(h + 28);
    uint8_t *toc = (uint8_t *)malloc(toc_len);
    memcpy(toc, h, 32);
    if (fread(toc + 32, 1, toc_len - 32, f) != toc_len - 32) { free(toc); fclose(f); free(p); return NULL; }
    p->e = (PEntry *)calloc(p->nentries, sizeof(PEntry));
    for (uint32_t i = 0; i < p->nentries; i++) {
        const uint8_t *t = toc + 32 + (size_t)i * esz;
        p->e[i].block = be32(t + 16); p->e[i].size = be40(t + 20); p->e[i].offset = be40(t + 25);
    }
    int bw = 1; for (uint64_t x = 256; x < p->block_size; x <<= 8) bw++;   /* bytes per block-size entry */
    size_t tstart = 32 + (size_t)p->nentries * esz;
    p->nblocks = (uint32_t)((toc_len - tstart) / (size_t)bw);
    p->bsz = (uint32_t *)calloc(p->nblocks + 1, 4);
    for (uint32_t i = 0; i < p->nblocks; i++) {
        uint32_t v = 0; for (int k = 0; k < bw; k++) v = v << 8 | toc[tstart + (size_t)i * bw + k];
        p->bsz[i] = v;
    }
    free(toc);
    p->boff = (uint64_t *)calloc(p->nblocks + 1, 8);
    for (uint32_t i = 0; i < p->nentries; i++) {
        uint64_t off = p->e[i].offset;
        uint64_t nb = (p->e[i].size + p->block_size - 1) / p->block_size;
        for (uint64_t k = 0; k < nb && p->e[i].block + k < p->nblocks; k++) {
            p->boff[p->e[i].block + k] = off;
            uint32_t z = p->bsz[p->e[i].block + k]; off += z ? z : p->block_size;
        }
    }
    p->cache = (uint8_t *)malloc(p->block_size);
    p->zbuf = (uint8_t *)malloc(p->block_size + 16);
    p->cached_block = -1;
    /* manifest */
    uint64_t msz = p->e[0].size;
    char *man = (char *)malloc((size_t)msz + 1);
    if (entry_read_locked(p, 0, 0, man, msz) != (int64_t)msz) { RT_LOGE("psarc: cannot read manifest"); msz = 0; }
    man[msz] = 0;
    p->names = (PName *)calloc(p->nentries, sizeof(PName));
    p->entry_name = (char **)calloc(p->nentries, sizeof(char *));
    int idx = 1;
    for (char *s = man; *s && idx < (int)p->nentries; idx++) {
        char *e = strchr(s, '\n'); if (e) *e = 0;
        size_t L = strlen(s); if (L && s[L - 1] == '\r') s[L - 1] = 0;
        char nb[1024]; norm(nb, s, sizeof nb);
        p->names[p->nnames].name = strdup(nb); p->names[p->nnames].entry = idx; p->nnames++;
        p->entry_name[idx] = strdup(s);
        if (!e) { idx++; break; }
        s = e + 1;
    }
    free(man);
    qsort(p->names, (size_t)p->nnames, sizeof(PName), name_cmp);
    RT_LOGI("psarc: %s: %u entries, %u blocks of %u, flags %x", path, p->nentries, p->nblocks, p->block_size, p->flags);
    for (int i = 1; i < 4 && i < (int)p->nentries; i++) RT_LOGI("psarc:   e.g. '%s' (%llu bytes)", p->entry_name[i] ? p->entry_name[i] : "?", (unsigned long long)p->e[i].size);
    return p;
}

void psarc_close(Psarc *p) {
    if (!p) return;
    fclose(p->f);
    for (int i = 0; i < p->nnames; i++) free(p->names[i].name);
    for (uint32_t i = 0; i < p->nentries; i++) free(p->entry_name[i]);
    free(p->names); free(p->entry_name); free(p->e); free(p->bsz); free(p->boff); free(p->cache); free(p->zbuf);
    free(p);
}

int psarc_find(Psarc *p, const char *path) {
    char nb[1024]; norm(nb, path, sizeof nb);
    PName key = { nb, 0 };
    PName *r = (PName *)bsearch(&key, p->names, (size_t)p->nnames, sizeof(PName), name_cmp);
    return r ? r->entry : -1;
}

uint64_t psarc_size(Psarc *p, int entry) { return (entry > 0 && (uint32_t)entry < p->nentries) ? p->e[entry].size : 0; }

int64_t psarc_read(Psarc *p, int entry, uint64_t pos, void *dst, uint64_t len) {
    if (entry <= 0 || (uint32_t)entry >= p->nentries) return -1;
    pthread_mutex_lock(&p->lock);
    int64_t r = entry_read_locked(p, entry, pos, dst, len);
    pthread_mutex_unlock(&p->lock);
    return r;
}

int psarc_is_dir(Psarc *p, const char *path) {
    char nb[1024]; norm(nb, path, sizeof nb);
    size_t L = strlen(nb);
    if (!L) return 1;
    if (nb[L - 1] != '/') { nb[L++] = '/'; nb[L] = 0; }
    /* binary search lower bound for prefix */
    int lo = 0, hi = p->nnames;
    while (lo < hi) { int m = (lo + hi) / 2; if (strcmp(p->names[m].name, nb) < 0) lo = m + 1; else hi = m; }
    return lo < p->nnames && strncmp(p->names[lo].name, nb, L) == 0;
}

int psarc_list(Psarc *p, const char *dir, int index, char *name_out, size_t cap, uint64_t *size_out, int *is_dir) {
    /* index-th direct child of dir (files and synthesized subdirs), -1 when done. O(n) per call; fine for rare use. */
    char nb[1024]; norm(nb, dir, sizeof nb);
    size_t L = strlen(nb);
    if (L && nb[L - 1] != '/') { nb[L++] = '/'; nb[L] = 0; }
    int k = 0; char last[512] = "";
    for (int i = 0; i < p->nnames; i++) {
        const char *n = p->names[i].name;
        if (strncmp(n, nb, L) != 0) continue;
        const char *rest = n + L;
        const char *sl = strchr(rest, '/');
        char child[512];
        size_t cl = sl ? (size_t)(sl - rest) : strlen(rest);
        if (cl >= sizeof child) cl = sizeof child - 1;
        memcpy(child, rest, cl); child[cl] = 0;
        if (!strcmp(child, last)) continue;
        snprintf(last, sizeof last, "%s", child);
        if (k++ == index) {
            snprintf(name_out, cap, "%s", child);
            if (is_dir) *is_dir = sl != NULL;
            if (size_out) *size_out = sl ? 0 : p->e[p->names[i].entry].size;
            return 0;
        }
    }
    return -1;
}

int psarc_children(Psarc *p, const char *dir, PsarcChild **out) {
    /* all direct children of dir (files + synthesized subdirs); names sorted so the prefix range is contiguous */
    char nb[1024]; norm(nb, dir, sizeof nb);
    size_t L = strlen(nb);
    if (L && nb[L - 1] != '/') { nb[L++] = '/'; nb[L] = 0; }
    int lo = 0, hi = p->nnames;
    while (lo < hi) { int m = (lo + hi) / 2; if (strcmp(p->names[m].name, nb) < 0) lo = m + 1; else hi = m; }
    int cap = 64, n = 0;
    PsarcChild *v = (PsarcChild *)malloc(sizeof(PsarcChild) * (size_t)cap);
    for (int i = lo; i < p->nnames && strncmp(p->names[i].name, nb, L) == 0; i++) {
        const char *rest = p->names[i].name + L;
        const char *sl = strchr(rest, '/');
        size_t cl = sl ? (size_t)(sl - rest) : strlen(rest);
        if (cl >= sizeof v[0].name) cl = sizeof v[0].name - 1;
        if (n && strlen(v[n - 1].name) == cl && !strncmp(v[n - 1].name, rest, cl)) continue;
        if (n == cap) { cap *= 2; v = (PsarcChild *)realloc(v, sizeof(PsarcChild) * (size_t)cap); }
        /* keep the original-case name from the manifest */
        const char *orig = p->entry_name[p->names[i].entry];
        const char *oc = orig ? orig + (strlen(orig) - strlen(p->names[i].name)) + L : rest;
        memcpy(v[n].name, oc, cl); v[n].name[cl] = 0;
        v[n].is_dir = sl != NULL;
        v[n].size = sl ? 0 : p->e[p->names[i].entry].size;
        n++;
    }
    *out = v;
    return n;
}
