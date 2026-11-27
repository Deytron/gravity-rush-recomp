/* gxm_pvrtc.c - PVRTC (I and II) 2bpp/4bpp decoder -> RGBA8.
 * Written for this port from the public format description (Imagination PVRTC) and checked against a reference decoder
 * (runtime/gxm/test/pvrtc_test.cpp, reference only, not shipped). Block = 8 bytes: u32 modulation, u32 colour (bit 0 = modulation mode,
 * bit 15 = hard-transition flag in PVRTC-II). Blocks are Morton-ordered with Y in the low bit. A pixel is reconstructed from the four blocks
 * around the nearest block corner ("quad": P=NW Q=NE R=SW S=SE), whose A/B colours are bilinearly interpolated. */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

static unsigned pv_twiddle(unsigned nx, unsigned ny, unsigned x, unsigned y)
{
    unsigned mn = nx < ny ? nx : ny, maxv = nx < ny ? y : x, res = 0, src = 1, dst = 1, shift = 0;
    while (src < mn) {
        if (y & src) res |= dst;
        if (x & src) res |= dst << 1;
        src <<= 1; dst <<= 2; shift++;
    }
    maxv >>= shift;
    return res | (maxv << (2 * shift));
}

static unsigned pv_min_blocks(int n, int bs) { int c = n / bs + ((n % bs) != 0); return c < 2 ? 2 : (unsigned)c; }
int gxm_pvrtc_size(int width, int height, int is_2bpp)
{
    if (width < 1 || height < 1) return 0;
    unsigned bx = pv_min_blocks(width, is_2bpp ? 8 : 4), by = pv_min_blocks(height, 4);
    unsigned p = 1; while (p < bx) p <<= 1; bx = p; p = 1; while (p < by) p <<= 1; by = p;
    return (int)(bx * by * 8);
}

typedef struct { int32_t r, g, b, a; } PvC;   /* 5-bit rgb, 4-bit alpha */
typedef struct { uint32_t mod, col; } PvBlk;

static PvC pv_col_a(uint32_t c, int ii)
{
    PvC o;
    if (c & (ii ? 0x80000000u : 0x8000u)) {
        o.r = (c & 0x7c00) >> 10; o.g = (c & 0x3e0) >> 5; o.b = (c & 0x1e) | ((c & 0x1e) >> 4); o.a = 15;
    } else {
        o.r = ((c & 0xf00) >> 7) | ((c & 0xf00) >> 11); o.g = ((c & 0xf0) >> 3) | ((c & 0xf0) >> 7);
        o.b = ((c & 0xe) << 1) | ((c & 0xe) >> 2); o.a = (c & 0x7000) >> 11;
    }
    return o;
}
static PvC pv_col_b(uint32_t c, int ii)
{
    PvC o;
    if (c & 0x80000000u) {
        o.r = (c & 0x7c000000u) >> 26; o.g = (c & 0x3e00000u) >> 21; o.b = (c & 0x1f0000u) >> 16; o.a = 15;
    } else {
        o.r = ((c & 0xf000000u) >> 23) | ((c & 0xf000000u) >> 27); o.g = ((c & 0xf00000u) >> 19) | ((c & 0xf00000u) >> 23);
        o.b = ((c & 0xf0000u) >> 15) | ((c & 0xf0000u) >> 19); o.a = ((c & 0x70000000u) >> 27) | (uint32_t)(ii & 1);
    }
    return o;
}
/* 5-bit/4-bit endpoint -> 8-bit scale, same rounding as the interpolated path */
static PvC pv_expand(PvC c) { PvC o; o.r = (c.r >> 2) + 8 * c.r; o.g = (c.g >> 2) + 8 * c.g; o.b = (c.b >> 2) + 8 * c.b; o.a = 17 * c.a; return o; }

enum { PAL_AP, PAL_BP, PAL_AQ, PAL_BQ, PAL_AR, PAL_BR, PAL_AS, PAL_BS };
static const uint8_t pv_pal[16][4] = {   /* PVRTC-II 4bpp hard-transition palette, [pixel (xq*4+yq)][modulation 0..3] */
    { 0, 0, 0, 0 },  /* 0: gradient between AP and BP */
    { PAL_AP, PAL_BP, PAL_AQ, PAL_BQ }, { PAL_AP, PAL_BP, PAL_AQ, PAL_BQ }, { PAL_AP, PAL_BP, PAL_AQ, PAL_BQ },
    { PAL_AP, PAL_BP, PAL_AR, PAL_BR }, { PAL_AP, PAL_BP, PAL_AQ, PAL_BR }, { PAL_AP, PAL_BP, PAL_AQ, PAL_BQ }, { PAL_AS, PAL_BP, PAL_AQ, PAL_BQ },
    { PAL_AP, PAL_BP, PAL_AR, PAL_BR }, { PAL_AP, PAL_BP, PAL_AR, PAL_BR }, { PAL_AP, PAL_BS, PAL_AR, PAL_BQ }, { PAL_AS, PAL_BS, PAL_AQ, PAL_BQ },
    { PAL_AP, PAL_BP, PAL_AR, PAL_BR }, { PAL_AP, PAL_BS, PAL_AR, PAL_BR }, { PAL_AS, PAL_BS, PAL_AR, PAL_BR }, { PAL_AS, PAL_BS, PAL_AR, PAL_BQ },
};

#define PV_FLAG_PUNCH 10    /* + this: punch-through alpha */
#define PV_FLAG_BASE  20    /* + this: non-interpolated base colour of the quarter */
#define PV_FLAG_PAL   30    /* + this: palette */

/* modulation grid of the quad, g[x][y] with x < 2*bw, y < 8 (2bpp) */
static void pv_unpack2(const PvBlk *w, int ox, int oy, uint32_t hard, int ii, int32_t val[16][8], int32_t mode[16][8])
{
    uint32_t wm = w->col & 1u, mb = w->mod;
    if (wm) {
        if (mb & 1u) {
            if (mb & (1u << 20)) wm = 3; else wm = 2;
            if (mb & (1u << 21)) mb |= 1u << 20; else mb &= ~(1u << 20);
        }
        if (mb & 2u) mb |= 1u; else mb &= ~1u;
    }
    for (int y = 0; y < 4; y++) for (int x = 0; x < 8; x++) {
        mode[x + ox][y + oy] = (int32_t)wm;
        if (wm) { if (((x ^ y) & 1) == 0) { val[x + ox][y + oy] = (int32_t)(mb & 3u); mb >>= 2; } else val[x + ox][y + oy] = 0; }
        else { val[x + ox][y + oy] = (mb & 1u) ? 3 : 0; mb >>= 1; }
        if (ii && hard && (y + oy >= 2) && (y + oy <= 5) && (x + ox >= 6) && (x + ox <= 9)) mode[x + ox][y + oy] += PV_FLAG_BASE;
    }
}
/* 4bpp: values for the block's 16 pixels, v[x][y] (x = column, y = row of the block; modulation bits run along rows) */
static void pv_unpack4(const PvBlk *w, int ox, int oy, uint32_t hard, int ii, int32_t val[16][8])
{
    uint32_t wm = w->col & 1u, mb = w->mod;
    for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
        int32_t v = (int32_t)(mb & 3u); int centre = ii && hard && (y + oy >= 2) && (y + oy <= 5) && (x + ox >= 2) && (x + ox <= 5);
        if (wm) {
            if (centre) v += PV_FLAG_PAL; else if (v == 1) v = 4; else if (v == 2) v = 4 + PV_FLAG_PUNCH; else if (v == 3) v = 8;
        } else {
            v *= 3; if (v > 3) v -= 1;
            if (centre) v += PV_FLAG_BASE;
        }
        val[x + ox][y + oy] = v; mb >>= 2;
    }
}

static int32_t pv_mod2(int32_t val[16][8], int32_t mode[16][8], int x, int y)
{
    static const int rep[4] = { 0, 3, 5, 8 };
    int real = mode[x][y] % 10, flag = mode[x][y] - real;
    if (real == 0) return rep[val[x][y]] + flag;
    if (((x ^ y) & 1) == 0) return rep[val[x][y]] + flag;
    if (real == 1) return (rep[val[x][y - 1]] + rep[val[x][y + 1]] + rep[val[x - 1][y]] + rep[val[x + 1][y]] + 2) / 4 + flag;
    if (real == 2) return (rep[val[x - 1][y]] + rep[val[x + 1][y]] + 1) / 2 + flag;
    return (rep[val[x][y - 1]] + rep[val[x][y + 1]] + 1) / 2 + flag;
}

/* decode one quad into out[xq + yq*bw] RGBA8 */
static void pv_quad(const PvBlk *P, const PvBlk *Q, const PvBlk *R, const PvBlk *S, int bpp2, int ii, uint8_t *out)
{
    const int bw = bpp2 ? 8 : 4, bh = 4;
    int32_t val[16][8], mode[16][8]; memset(val, 0, sizeof val); memset(mode, 0, sizeof mode);
    const uint32_t hard = P->col & (1u << 15);
    if (bpp2) { pv_unpack2(P, 0, 0, hard, ii, val, mode); pv_unpack2(Q, bw, 0, hard, ii, val, mode); pv_unpack2(R, 0, bh, hard, ii, val, mode); pv_unpack2(S, bw, bh, hard, ii, val, mode); }
    else { pv_unpack4(P, 0, 0, hard, ii, val); pv_unpack4(Q, bw, 0, hard, ii, val); pv_unpack4(R, 0, bh, hard, ii, val); pv_unpack4(S, bw, bh, hard, ii, val); }
    const PvBlk *blk[4] = { P, Q, R, S };
    PvC ca[4], cb[4], ea[4], eb[4];
    for (int i = 0; i < 4; i++) { ca[i] = pv_col_a(blk[i]->col, ii); cb[i] = pv_col_b(blk[i]->col, ii); ea[i] = pv_expand(ca[i]); eb[i] = pv_expand(cb[i]); }
    for (int yq = 0; yq < bh; yq++) for (int xq = 0; xq < bw; xq++) {
        int32_t m = bpp2 ? pv_mod2(val, mode, xq + bw / 2, yq + bh / 2) : val[xq + bw / 2][yq + bh / 2];
        int punch = 0, usepal = 0, base = -1;
        if (m >= PV_FLAG_PAL) { usepal = 1; m -= PV_FLAG_PAL; }
        else if (m >= PV_FLAG_BASE) { base = bpp2 ? ((xq < bw / 2) ? (yq < bh / 2 ? 0 : 1) : (yq < bh / 2 ? 2 : 3))   /* 2bpp: as the reference decoder (SW/NE swapped) */
                                  : ((yq < bh / 2) ? (xq < bw / 2 ? 0 : 1) : (xq < bw / 2 ? 2 : 3)); m -= PV_FLAG_BASE; }
        else if (m > PV_FLAG_PUNCH) { punch = 1; m -= PV_FLAG_PUNCH; }
        PvC A, B;
        if (base >= 0) { A = ea[base]; B = eb[base]; }
        else {
            int32_t wx0 = bw - xq, wx1 = xq, wy0 = bh - yq, wy1 = yq;
#define LERP2(v0, v1, v2, v3) (wy0 * (wx0 * (v0) + wx1 * (v1)) + wy1 * (wx0 * (v2) + wx1 * (v3)))
#define LC(c, F) LERP2(c[0].F, c[1].F, c[2].F, c[3].F)
            int32_t Ar = LC(ca, r), Ag = LC(ca, g), Ab = LC(ca, b), Aa = LC(ca, a), Br = LC(cb, r), Bg = LC(cb, g), Bb = LC(cb, b), Ba = LC(cb, a);
#undef LC
#undef LERP2
            if (bpp2) { A.r = (Ar >> 7) + (Ar >> 2); A.g = (Ag >> 7) + (Ag >> 2); A.b = (Ab >> 7) + (Ab >> 2); A.a = (Aa >> 5) + (Aa >> 1);
                        B.r = (Br >> 7) + (Br >> 2); B.g = (Bg >> 7) + (Bg >> 2); B.b = (Bb >> 7) + (Bb >> 2); B.a = (Ba >> 5) + (Ba >> 1); }
            else { A.r = (Ar >> 6) + (Ar >> 1); A.g = (Ag >> 6) + (Ag >> 1); A.b = (Ab >> 6) + (Ab >> 1); A.a = (Aa >> 4) + Aa;
                   B.r = (Br >> 6) + (Br >> 1); B.g = (Bg >> 6) + (Bg >> 1); B.b = (Bb >> 6) + (Bb >> 1); B.a = (Ba >> 4) + Ba; }
        }
        PvC res;
        if (usepal) {
            int pos = xq * 4 + yq; PvC pe[8] = { ea[0], eb[0], ea[1], eb[1], ea[2], eb[2], ea[3], eb[3] };
            if (pos == 0) {   /* NW pixel: gradient between P's endpoints */
                PvC a = pe[PAL_AP], b = pe[PAL_BP]; int wa = m == 0 ? 8 : m == 1 ? 5 : m == 2 ? 3 : 0;
                res.r = (a.r * wa + b.r * (8 - wa)) / 8; res.g = (a.g * wa + b.g * (8 - wa)) / 8; res.b = (a.b * wa + b.b * (8 - wa)) / 8; res.a = (a.a * wa + b.a * (8 - wa)) / 8;
            } else res = pe[pv_pal[pos][m]];
        } else {
            res.r = (A.r * (8 - m) + B.r * m) / 8; res.g = (A.g * (8 - m) + B.g * m) / 8; res.b = (A.b * (8 - m) + B.b * m) / 8;
            res.a = punch ? 0 : (A.a * (8 - m) + B.a * m) / 8;
        }
        uint8_t *o = out + (size_t)(yq * bw + xq) * 4; o[0] = (uint8_t)res.r; o[1] = (uint8_t)res.g; o[2] = (uint8_t)res.b; o[3] = (uint8_t)res.a;
    }
}

void gxm_pvrtc_decode2(const uint8_t *src, int width, int height, int is_2bpp, int is_ii, uint8_t *dst_rgba)
{
    if (!dst_rgba || width < 1 || height < 1) return;
    const int bw = is_2bpp ? 8 : 4, bh = 4;
    int tw = width < (is_2bpp ? 16 : 8) ? (is_2bpp ? 16 : 8) : width, th = height < 8 ? 8 : height;
    int nbx = tw / bw, nby = th / bh;
    if (!src || (tw & (tw - 1)) || (th & (th - 1))) { memset(dst_rgba, 0, (size_t)width * height * 4); return; }
    uint8_t *full = (tw != width || th != height) ? (uint8_t *)malloc((size_t)tw * th * 4) : dst_rgba;
    if (!full) { memset(dst_rgba, 0, (size_t)width * height * 4); return; }
    uint8_t q[8 * 4 * 4];
    for (int wy = -1; wy < nby - 1; wy++) for (int wx = -1; wx < nbx - 1; wx++) {
        int xs[2] = { (wx + nbx) % nbx, (wx + 1 + nbx) % nbx }, ys[2] = { (wy + nby) % nby, (wy + 1 + nby) % nby };
        PvBlk b[4];
        for (int i = 0; i < 4; i++) {
            const uint8_t *p = src + (size_t)pv_twiddle((unsigned)nbx, (unsigned)nby, (unsigned)xs[i & 1], (unsigned)ys[i >> 1]) * 8;
            b[i].mod = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            b[i].col = (uint32_t)p[4] | ((uint32_t)p[5] << 8) | ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
        }
        pv_quad(&b[0], &b[1], &b[2], &b[3], is_2bpp, is_ii, q);
        /* quad pixel (xq,yq) -> image pixel (wx*bw + bw/2 + xq, wy*bh + bh/2 + yq) (wrapped) */
        for (int yq = 0; yq < bh; yq++) for (int xq = 0; xq < bw; xq++) {
            int px = (wx * bw + bw / 2 + xq + tw) % tw, py = (wy * bh + bh / 2 + yq + th) % th;
            memcpy(full + ((size_t)py * tw + px) * 4, q + (size_t)(yq * bw + xq) * 4, 4);
        }
    }
    if (full != dst_rgba) { for (int y = 0; y < height; y++) memcpy(dst_rgba + (size_t)y * width * 4, full + (size_t)y * tw * 4, (size_t)width * 4); free(full); }
}
void gxm_pvrtc_decode(const uint8_t *src, int width, int height, int is_2bpp, uint8_t *dst_rgba) { gxm_pvrtc_decode2(src, width, height, is_2bpp, 0, dst_rgba); }
