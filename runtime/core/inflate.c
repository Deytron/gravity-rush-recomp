/* inflate.c — small table-driven DEFLATE / zlib decoder (whole-buffer, output is the window).
 * Used for PSARC blocks (each block is an independent zlib stream of <= 64KB). */
#include "inflate.h"
#include <string.h>

#define FASTBITS 10
#define MAXBITS 15

typedef struct {
    uint16_t fast[1 << FASTBITS];   /* (sym << 4) | len, 0 = not in fast table */
    uint16_t count[MAXBITS + 1];
    uint16_t symbol[320];
} Huff;

typedef struct {
    const uint8_t *in, *in_end;
    uint64_t bits; int nbits;
    uint8_t *out, *out_end, *op;
    int err;
} St;

static inline void refill(St *s) {
    while (s->nbits <= 56) {
        uint64_t b = 0;
        if (s->in < s->in_end) b = *s->in++;
        else { if (s->nbits < 0) { s->err = 1; } s->nbits += 8; continue; }   /* pad with zeros past end */
        s->bits |= b << s->nbits; s->nbits += 8;
    }
}
static inline uint32_t getbits(St *s, int n) {
    if (s->nbits < n) refill(s);
    uint32_t v = (uint32_t)(s->bits & ((1ull << n) - 1));
    s->bits >>= n; s->nbits -= n;
    return v;
}

static int build(Huff *h, const uint8_t *lens, int n) {
    memset(h->count, 0, sizeof h->count);
    memset(h->fast, 0, sizeof h->fast);
    for (int i = 0; i < n; i++) h->count[lens[i]]++;
    h->count[0] = 0;
    uint16_t offs[MAXBITS + 2];
    offs[1] = 0;
    for (int l = 1; l <= MAXBITS; l++) offs[l + 1] = offs[l] + h->count[l];
    for (int i = 0; i < n; i++) if (lens[i]) h->symbol[offs[lens[i]]++] = (uint16_t)i;
    /* fast table: canonical codes, bit-reversed */
    int code = 0, k = 0;
    for (int l = 1; l <= FASTBITS; l++) {
        for (int j = 0; j < h->count[l]; j++, k++, code++) {
            int rev = 0;
            for (int b = 0; b < l; b++) if (code & (1 << b)) rev |= 1 << (l - 1 - b);
            for (int idx = rev; idx < (1 << FASTBITS); idx += 1 << l)
                h->fast[idx] = (uint16_t)((h->symbol[k] << 4) | l);
        }
        code <<= 1;
    }
    return 0;
}

static int decode(St *s, const Huff *h) {
    if (s->nbits < MAXBITS) refill(s);
    uint16_t e = h->fast[s->bits & ((1u << FASTBITS) - 1)];
    if (e) { int l = e & 15; s->bits >>= l; s->nbits -= l; return e >> 4; }
    /* slow path: canonical decode bit by bit */
    int code = 0, first = 0, index = 0;
    for (int l = 1; l <= MAXBITS; l++) {
        code |= (int)(s->bits & 1); s->bits >>= 1; s->nbits--;
        int cnt = h->count[l];
        if (code - cnt < first) return h->symbol[index + (code - first)];
        index += cnt; first += cnt; first <<= 1; code <<= 1;
    }
    s->err = 1;
    return 0;
}

static const uint16_t lbase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const uint8_t  lext[29]  = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t dbase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint8_t  dext[30]  = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static int codes(St *s, const Huff *lc, const Huff *dc) {
    for (;;) {
        int sym = decode(s, lc);
        if (s->err) return -1;
        if (sym < 256) { if (s->op >= s->out_end) return -2; *s->op++ = (uint8_t)sym; continue; }
        if (sym == 256) return 0;
        sym -= 257;
        if (sym >= 29) return -3;
        int len = lbase[sym] + (int)getbits(s, lext[sym]);
        int ds = decode(s, dc);
        if (ds >= 30) return -4;
        uint32_t dist = dbase[ds] + getbits(s, dext[ds]);
        if (dist > (uint32_t)(s->op - s->out)) return -5;
        if (s->op + len > s->out_end) return -2;
        uint8_t *src = s->op - dist;
        if (dist >= (uint32_t)len) { memcpy(s->op, src, (size_t)len); s->op += len; }
        else while (len--) *s->op++ = *src++;
    }
}

static Huff g_fixed_l, g_fixed_d; static int g_fixed_init;

int inflate_raw(const uint8_t *in, size_t inlen, uint8_t *out, size_t outcap, size_t *outlen) {
    St s; memset(&s, 0, sizeof s);
    s.in = in; s.in_end = in + inlen; s.out = s.op = out; s.out_end = out + outcap;
    if (!g_fixed_init) {
        uint8_t l[288];
        for (int i = 0; i < 144; i++) l[i] = 8;
        for (int i = 144; i < 256; i++) l[i] = 9;
        for (int i = 256; i < 280; i++) l[i] = 7;
        for (int i = 280; i < 288; i++) l[i] = 8;
        build(&g_fixed_l, l, 288);
        for (int i = 0; i < 30; i++) l[i] = 5;
        build(&g_fixed_d, l, 30);
        g_fixed_init = 1;
    }
    int last;
    do {
        last = (int)getbits(&s, 1);
        int type = (int)getbits(&s, 2);
        if (type == 0) {
            /* stored: align to byte */
            int drop = s.nbits & 7; s.bits >>= drop; s.nbits -= drop;
            uint32_t len = getbits(&s, 16), nlen = getbits(&s, 16);
            if ((len ^ 0xffff) != nlen) return -10;
            while (len && s.nbits >= 8) { if (s.op >= s.out_end) return -2; *s.op++ = (uint8_t)getbits(&s, 8); len--; }
            if (s.in + len > s.in_end || s.op + len > s.out_end) return -11;
            memcpy(s.op, s.in, len); s.op += len; s.in += len;
        } else if (type == 1) {
            int r = codes(&s, &g_fixed_l, &g_fixed_d); if (r) return r;
        } else if (type == 2) {
            static const uint8_t ord[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
            int nlen = (int)getbits(&s, 5) + 257, ndist = (int)getbits(&s, 5) + 1, ncode = (int)getbits(&s, 4) + 4;
            uint8_t lens[320]; memset(lens, 0, sizeof lens);
            for (int i = 0; i < ncode; i++) lens[ord[i]] = (uint8_t)getbits(&s, 3);
            Huff hc; build(&hc, lens, 19);
            memset(lens, 0, sizeof lens);
            for (int i = 0; i < nlen + ndist;) {
                int sym = decode(&s, &hc);
                if (s.err) return -12;
                if (sym < 16) lens[i++] = (uint8_t)sym;
                else {
                    int rep, val = 0;
                    if (sym == 16) { if (!i) return -13; val = lens[i - 1]; rep = 3 + (int)getbits(&s, 2); }
                    else if (sym == 17) rep = 3 + (int)getbits(&s, 3);
                    else rep = 11 + (int)getbits(&s, 7);
                    if (i + rep > nlen + ndist) return -14;
                    while (rep--) lens[i++] = (uint8_t)val;
                }
            }
            Huff lc, dc;
            build(&lc, lens, nlen);
            build(&dc, lens + nlen, ndist);
            int r = codes(&s, &lc, &dc); if (r) return r;
        } else return -15;
    } while (!last);
    if (outlen) *outlen = (size_t)(s.op - s.out);
    return 0;
}

int inflate_zlib(const uint8_t *in, size_t inlen, uint8_t *out, size_t outcap, size_t *outlen) {
    if (inlen < 2 || (in[0] & 0x0f) != 8 || ((in[0] << 8) | in[1]) % 31) return -20;
    return inflate_raw(in + 2, inlen - 2, out, outcap, outlen);
}
