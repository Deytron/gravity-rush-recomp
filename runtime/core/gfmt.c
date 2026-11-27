/* gfmt.c — printf/scanf engines operating on guest arguments and guest memory. */
#include "rt.h"
#include "gfmt.h"
#include <stdlib.h>
#include <ctype.h>
#include <math.h>

static uint32_t va_next32(GuestVa *va) {
    if (va->mode == GVA_REGS) { GuestCtx *c = va->c; uint32_t v = ARG(va->i); va->i++; return v; }
    uint32_t v = rt_r32(va->c, va->p); va->p += 4; return v;
}
static uint64_t va_next64(GuestVa *va) {
    if (va->mode == GVA_REGS) {
        GuestCtx *c = va->c;
        if (va->i & 1) va->i++;
        uint64_t v = (uint64_t)ARG(va->i) | ((uint64_t)ARG(va->i + 1) << 32);
        va->i += 2; return v;
    }
    va->p = (va->p + 7) & ~7u;
    uint64_t v = rt_r64(va->c, va->p); va->p += 8; return v;
}

typedef struct { char *buf; size_t cap, len; } Out;
static void out_put(Out *o, const char *s, size_t n) {
    if (o->len + n + 1 > o->cap) {
        size_t nc = (o->cap ? o->cap * 2 : 256);
        while (nc < o->len + n + 1) nc *= 2;
        o->buf = (char *)realloc(o->buf, nc); o->cap = nc;
    }
    memcpy(o->buf + o->len, s, n); o->len += n; o->buf[o->len] = 0;
}

char *gfmt_format(GuestCtx *c, const char *fmt, GuestVa *va, size_t *outlen) {
    Out o = { 0, 0, 0 };
    out_put(&o, "", 0);
    for (const char *p = fmt; *p;) {
        if (*p != '%') { const char *q = strchr(p, '%'); size_t n = q ? (size_t)(q - p) : strlen(p); out_put(&o, p, n); p += n; continue; }
        const char *start = p++;
        if (*p == '%') { out_put(&o, "%", 1); p++; continue; }
        char spec[64]; int sl = 0; spec[sl++] = '%';
        while (*p && strchr("-+ #0'", *p)) { if (*p != '\'' && sl < 40) spec[sl++] = *p; p++; }
        if (*p == '*') { int w = (int)va_next32(va); sl += snprintf(spec + sl, 12, "%d", w); p++; }
        else while (isdigit((unsigned char)*p)) { if (sl < 50) spec[sl++] = *p; p++; }
        if (*p == '.') {
            spec[sl++] = *p++;
            if (*p == '*') { int pr = (int)va_next32(va); sl += snprintf(spec + sl, 12, "%d", pr < 0 ? 0 : pr); p++; }
            else while (isdigit((unsigned char)*p)) { if (sl < 58) spec[sl++] = *p; p++; }
        }
        int lng = 0; /* 0 int, 1 long(32), 2 long long, -1 short, -2 char, 3 long double(=double) */
        for (;;) {
            if (*p == 'h') { lng = (lng == -1) ? -2 : -1; p++; }
            else if (*p == 'l') { lng = (lng == 1) ? 2 : 1; p++; }
            else if (*p == 'L' || *p == 'q') { lng = 2; p++; }
            else if (*p == 'z' || *p == 't' || *p == 'j') { lng = (*p == 'j') ? 2 : 1; p++; }
            else if (*p == 'I') { /* MS I64 */ if (p[1] == '6' && p[2] == '4') { lng = 2; p += 3; } else p++; }
            else break;
        }
        char conv = *p ? *p++ : 0;
        char tmp[512]; int n = 0;
        spec[sl] = 0;
        switch (conv) {
        case 'd': case 'i': {
            long long v = (lng == 2) ? (long long)va_next64(va) : (long long)(int32_t)va_next32(va);
            if (lng == -1) v = (short)v; else if (lng == -2) v = (signed char)v;
            strcpy(spec + sl, "lld"); n = snprintf(tmp, sizeof tmp, spec, v); break; }
        case 'u': case 'x': case 'X': case 'o': {
            unsigned long long v = (lng == 2) ? va_next64(va) : (unsigned long long)va_next32(va);
            if (lng == -1) v = (unsigned short)v; else if (lng == -2) v = (unsigned char)v;
            spec[sl] = 'l'; spec[sl + 1] = 'l'; spec[sl + 2] = conv; spec[sl + 3] = 0;
            n = snprintf(tmp, sizeof tmp, spec, v); break; }
        case 'p': { uint32_t v = va_next32(va); n = snprintf(tmp, sizeof tmp, "0x%08x", v); break; }
        case 'c': { int v = (int)va_next32(va); strcpy(spec + sl, "c"); n = snprintf(tmp, sizeof tmp, spec, v); break; }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double v = rt_u2d(va_next64(va));
            spec[sl] = conv; spec[sl + 1] = 0;
            n = snprintf(tmp, sizeof tmp, spec, v); break; }
        case 's': {
            uint32_t a = va_next32(va);
            const char *s = a ? (const char *)(c->mem + a) : "(null)";
            if (lng == 1) { /* wide string: narrow it */ const uint16_t *w = (const uint16_t *)(c->mem + a); size_t k = 0; static __thread char nb[1024];
                while (a && w[k] && k < sizeof nb - 1) { nb[k] = (char)w[k]; k++; } nb[k] = 0; s = a ? nb : "(null)"; }
            strcpy(spec + sl, "s");
            int need = snprintf(NULL, 0, spec, s);
            if (need >= (int)sizeof tmp) { char *big = (char *)malloc((size_t)need + 1); snprintf(big, (size_t)need + 1, spec, s); out_put(&o, big, (size_t)need); free(big); n = -1; }
            else n = snprintf(tmp, sizeof tmp, spec, s);
            break; }
        case 'n': { uint32_t a = va_next32(va); if (a) rt_w32(c, a, (uint32_t)o.len); n = 0; break; }
        default: /* unknown: copy verbatim */
            out_put(&o, start, (size_t)(p - start)); n = -1; break;
        }
        if (n > 0) out_put(&o, tmp, (size_t)(n < (int)sizeof tmp ? n : (int)sizeof tmp - 1));
    }
    if (outlen) *outlen = o.len;
    return o.buf;
}

/* ---------------- scanf ---------------- */
int gfmt_scan(GuestCtx *c, const char *str, const char *fmt, GuestVa *va) {
    const char *s = str;
    int assigned = 0;
    for (const char *p = fmt; *p; p++) {
        if (isspace((unsigned char)*p)) { while (isspace((unsigned char)*s)) s++; continue; }
        if (*p != '%') { if (*s != *p) break; s++; continue; }
        p++;
        if (*p == '%') { while (isspace((unsigned char)*s)) s++; if (*s != '%') break; s++; continue; }
        int suppress = 0, width = 0, lng = 0;
        if (*p == '*') { suppress = 1; p++; }
        while (isdigit((unsigned char)*p)) width = width * 10 + (*p++ - '0');
        for (;;) {
            if (*p == 'h') { lng = lng == -1 ? -2 : -1; p++; }
            else if (*p == 'l') { lng = lng == 1 ? 2 : 1; p++; }
            else if (*p == 'L' || *p == 'q' || *p == 'j') { lng = 2; p++; }
            else if (*p == 'z' || *p == 't') { lng = 1; p++; }
            else break;
        }
        char conv = *p;
        if (!conv) break;
        if (conv != 'c' && conv != '[' && conv != 'n') while (isspace((unsigned char)*s)) s++;
        if (!*s && conv != 'n') return assigned ? assigned : -1;
        char field[512];
        size_t maxw = width ? (size_t)width : sizeof field - 1;
        if (maxw > sizeof field - 1) maxw = sizeof field - 1;
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
            size_t k = 0; while (s[k] && k < maxw && !isspace((unsigned char)s[k])) { field[k] = s[k]; k++; } field[k] = 0;
            char *end;
            int base = (conv == 'd' || conv == 'u') ? 10 : (conv == 'i') ? 0 : (conv == 'o') ? 8 : 16;
            unsigned long long v = (conv == 'd' || conv == 'i') ? (unsigned long long)strtoll(field, &end, base) : strtoull(field, &end, base);
            if (end == field) return assigned;
            s += end - field;
            if (!suppress) {
                uint32_t a = va_next32(va);
                if (lng == 2) rt_w64(c, a, v); else if (lng == -1) rt_w16(c, a, (uint16_t)v); else if (lng == -2) rt_w8(c, a, (uint8_t)v); else rt_w32(c, a, (uint32_t)v);
                assigned++;
            }
            break; }
        case 'f': case 'e': case 'g': case 'E': case 'G': case 'a': {
            size_t k = 0; while (s[k] && k < maxw && !isspace((unsigned char)s[k])) { field[k] = s[k]; k++; } field[k] = 0;
            char *end; double v = strtod(field, &end);
            if (end == field) return assigned;
            s += end - field;
            if (!suppress) {
                uint32_t a = va_next32(va);
                if (lng >= 1) rt_w64(c, a, rt_d2u(v)); else rt_w32(c, a, rt_f2u((float)v));
                assigned++;
            }
            break; }
        case 's': {
            size_t k = 0; uint32_t a = suppress ? 0 : va_next32(va);
            while (s[k] && k < maxw && !isspace((unsigned char)s[k])) { if (a) rt_w8(c, a + (uint32_t)k, (uint8_t)s[k]); k++; }
            if (a) rt_w8(c, a + (uint32_t)k, 0);
            s += k; if (!suppress) assigned++;
            break; }
        case 'c': {
            size_t w = width ? (size_t)width : 1; uint32_t a = suppress ? 0 : va_next32(va);
            for (size_t k = 0; k < w; k++) { if (!s[k]) return assigned; if (a) rt_w8(c, a + (uint32_t)k, (uint8_t)s[k]); }
            s += w; if (!suppress) assigned++;
            break; }
        case '[': {
            p++;
            int neg = 0; if (*p == '^') { neg = 1; p++; }
            char set[256] = { 0 };
            if (*p == ']') { set[']'] = 1; p++; }
            while (*p && *p != ']') {
                if (p[1] == '-' && p[2] && p[2] != ']') { for (int ch = (unsigned char)p[0]; ch <= (unsigned char)p[2]; ch++) set[ch] = 1; p += 3; }
                else set[(unsigned char)*p++] = 1;
            }
            uint32_t a = suppress ? 0 : va_next32(va);
            size_t k = 0;
            while (s[k] && k < maxw && (set[(unsigned char)s[k]] ^ neg)) { if (a) rt_w8(c, a + (uint32_t)k, (uint8_t)s[k]); k++; }
            if (!k) return assigned;
            if (a) rt_w8(c, a + (uint32_t)k, 0);
            s += k; if (!suppress) assigned++;
            break; }
        case 'n': if (!suppress) rt_w32(c, va_next32(va), (uint32_t)(s - str)); break;
        default: return assigned;
        }
    }
    return assigned;
}
