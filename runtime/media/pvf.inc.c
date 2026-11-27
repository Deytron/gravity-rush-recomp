/* pvf.inc.c — ScePvf (Sony's vector font library) on stb_truetype.
 *
 * The game only opens its own TTF/OTF files from memory (scePvfOpenUserMemory) and renders glyphs into its own
 * 8-bit buffers, so a TrueType rasteriser is a faithful stand-in. No font is bundled: all fonts come from the game data
 * (font/*.ttf|otf in Gravite.psarc). Float arguments are soft-float (core registers), prototypes follow vita-headers.
 *
 * Size model (FreeType style): char size in points, resolution in dpi -> em square in pixels = pt * dpi / 72.
 * Guest structs: ScePvfCharInfo {bitmapWidth@0 bitmapHeight@4 bitmapPitch@8 bitmapLeft@c bitmapTop@10 metrics@14 (10 x s32, 26.6)}
 *                ScePvfUserImageBufferRec {pixelFormat@0 xPos64@4 yPos64@8 rect{u16 w,u16 h}@c bytesPerLine@10 buffer@14}.
 */
#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/stb/stb_truetype.h"

#define PVF_E_NOMEMORY 0x80460001
#define PVF_E_LIBID    0x80460002
#define PVF_E_ARG      0x80460003
#define PVF_E_NOFILE   0x80460004
#define PVF_E_DATA     0x8046000B
#define PVF_E_NOGLYPH  0x8046000F

#define PVF_MAX_LIB 4
#define PVF_MAX_FONT 24
typedef struct { int used; float hres, vres, em; uint32_t alt; } PvfLib;
typedef struct {
    int used, lib; stbtt_fontinfo fi; uint8_t *own; int has_own;
    float hsize, vsize;          /* points */
    float sx, sy;                /* stb scale (em -> pixels) */
    int ascent, descent, linegap;
} PvfFont;
static PvfLib g_pvf_lib[PVF_MAX_LIB];
static PvfFont g_pvf_font[PVF_MAX_FONT];
static pthread_mutex_t g_pvf_lock = PTHREAD_MUTEX_INITIALIZER;

static PvfLib *pvf_lib(uint32_t id) { int i = (int)id - 0x7000; return (i >= 0 && i < PVF_MAX_LIB && g_pvf_lib[i].used) ? &g_pvf_lib[i] : NULL; }
static PvfFont *pvf_font(uint32_t id) { int i = (int)id - 0x7100; return (i >= 0 && i < PVF_MAX_FONT && g_pvf_font[i].used) ? &g_pvf_font[i] : NULL; }

static void pvf_update_scale(PvfFont *f) {
    PvfLib *l = &g_pvf_lib[f->lib];
    float px = f->hsize * l->hres / 72.0f, py = f->vsize * l->vres / 72.0f;
    if (px < 1) px = 1; if (py < 1) py = 1;
    f->sx = stbtt_ScaleForMappingEmToPixels(&f->fi, px);
    f->sy = stbtt_ScaleForMappingEmToPixels(&f->fi, py);
}

static void pvf_NewLib(GuestCtx *c) {
    uint32_t perr = ARG(1); int id = -1;
    pthread_mutex_lock(&g_pvf_lock);
    for (int i = 0; i < PVF_MAX_LIB; i++) if (!g_pvf_lib[i].used) { id = i; break; }
    if (id >= 0) { PvfLib *l = &g_pvf_lib[id]; memset(l, 0, sizeof *l); l->used = 1; l->hres = l->vres = 128.0f; l->em = 1.0f; }
    pthread_mutex_unlock(&g_pvf_lock);
    if (perr) GW32(c, perr, id >= 0 ? 0 : PVF_E_NOMEMORY);
    RET(id >= 0 ? 0x7000 + id : 0);
}
static void pvf_DoneLib(GuestCtx *c) {
    PvfLib *l = pvf_lib(ARG(0)); if (!l) { RET(PVF_E_LIBID); return; }
    int li = (int)(l - g_pvf_lib);
    pthread_mutex_lock(&g_pvf_lock);
    for (int i = 0; i < PVF_MAX_FONT; i++) if (g_pvf_font[i].used && g_pvf_font[i].lib == li) { free(g_pvf_font[i].own); memset(&g_pvf_font[i], 0, sizeof g_pvf_font[i]); }
    l->used = 0; pthread_mutex_unlock(&g_pvf_lock); RET(0);
}
static void pvf_SetResolution(GuestCtx *c) {
    PvfLib *l = pvf_lib(ARG(0)); if (!l) { RET(PVF_E_LIBID); return; }
    l->hres = c->vfp.f[0]; l->vres = c->vfp.f[1]; if (l->hres <= 0) l->hres = 72; if (l->vres <= 0) l->vres = 72;
    int li = (int)(l - g_pvf_lib);
    for (int i = 0; i < PVF_MAX_FONT; i++) if (g_pvf_font[i].used && g_pvf_font[i].lib == li) pvf_update_scale(&g_pvf_font[i]);
    RET(0);
}
static void pvf_SetEM(GuestCtx *c) {
    PvfLib *l = pvf_lib(ARG(0)); if (!l) { RET(PVF_E_LIBID); return; }
    l->em = c->vfp.f[0]; RET(0);
}

static int pvf_open(GuestCtx *c, PvfLib *l, const uint8_t *data, uint8_t *own, uint32_t sub, uint32_t perr) {
    int fid = -1;
    pthread_mutex_lock(&g_pvf_lock);
    for (int i = 0; i < PVF_MAX_FONT; i++) if (!g_pvf_font[i].used) { fid = i; break; }
    if (fid >= 0) {
        PvfFont *f = &g_pvf_font[fid]; memset(f, 0, sizeof *f);
        int off = stbtt_GetFontOffsetForIndex(data, (int)sub);
        if (off < 0 || !stbtt_InitFont(&f->fi, data, off)) { fid = -2; }
        else {
            f->used = 1; f->lib = (int)(l - g_pvf_lib); f->own = own; f->hsize = f->vsize = 12.0f;
            stbtt_GetFontVMetrics(&f->fi, &f->ascent, &f->descent, &f->linegap);
            pvf_update_scale(f);
        }
    }
    pthread_mutex_unlock(&g_pvf_lock);
    if (fid < 0) { free(own); if (perr) GW32(c, perr, fid == -1 ? PVF_E_NOMEMORY : PVF_E_DATA); MLOGE("scePvfOpen: cannot open font (%d)", fid); return 0; }
    if (perr) GW32(c, perr, 0);
    return 0x7100 + fid;
}
static void pvf_OpenUserMemory(GuestCtx *c) {
    PvfLib *l = pvf_lib(ARG(0)); uint32_t addr = ARG(1), size = ARG(2), perr = ARG(3);
    if (!l) { RET(0); if (perr) GW32(c, perr, PVF_E_LIBID); return; }
    if (!addr || !size) { RET(0); if (perr) GW32(c, perr, PVF_E_ARG); return; }
    RET(pvf_open(c, l, (const uint8_t *)G2H(addr), NULL, 0, perr));
}
static void pvf_OpenUserMemorySub(GuestCtx *c) {
    PvfLib *l = pvf_lib(ARG(0)); uint32_t addr = ARG(1), size = ARG(2), sub = ARG(3), perr = ARG(4);
    if (!l || !addr || !size) { RET(0); if (perr) GW32(c, perr, PVF_E_ARG); return; }
    RET(pvf_open(c, l, (const uint8_t *)G2H(addr), NULL, sub, perr));
}
static void pvf_OpenUserFile(GuestCtx *c) {
    PvfLib *l = pvf_lib(ARG(0)); const char *path = G2HS(ARG(1)); uint32_t perr = ARG(3);
    if (!l || !path) { RET(0); if (perr) GW32(c, perr, PVF_E_ARG); return; }
    MFile *f = mfile_open(path);
    if (!f) { RET(0); if (perr) GW32(c, perr, PVF_E_NOFILE); return; }
    uint64_t sz = mfile_size(f); uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || mfile_read(f, 0, buf, sz) != (int64_t)sz) { free(buf); mfile_close(f); RET(0); if (perr) GW32(c, perr, PVF_E_NOFILE); return; }
    mfile_close(f);
    RET(pvf_open(c, l, buf, buf, 0, perr));
}
static void pvf_Close(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); if (!f) { RET(PVF_E_ARG); return; }
    pthread_mutex_lock(&g_pvf_lock); free(f->own); memset(f, 0, sizeof *f); pthread_mutex_unlock(&g_pvf_lock); RET(0);
}
static void pvf_SetCharSize(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); if (!f) { RET(PVF_E_ARG); return; }
    f->hsize = c->vfp.f[0]; f->vsize = c->vfp.f[1]; if (f->vsize <= 0) f->vsize = f->hsize;
    pvf_update_scale(f); RET(0);
}

typedef struct { int gi, x0, y0, x1, y1, adv, lsb; } PvfGlyph;
static int pvf_glyph(PvfFont *f, uint32_t cp, PvfGlyph *g) {
    g->gi = stbtt_FindGlyphIndex(&f->fi, (int)cp);
    stbtt_GetGlyphBitmapBox(&f->fi, g->gi, f->sx, f->sy, &g->x0, &g->y0, &g->x1, &g->y1);
    stbtt_GetGlyphHMetrics(&f->fi, g->gi, &g->adv, &g->lsb);
    return 0;
}

static void pvf_GetCharInfo(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); uint32_t cp = ARG(1) & 0xffff, out = ARG(2);
    if (!f || !out) { RET(PVF_E_ARG); return; }
    PvfGlyph g; pvf_glyph(f, cp, &g);
    int bw = g.x1 - g.x0, bh = g.y1 - g.y0;
    memset(G2H(out), 0, 0x40);
    GW32(c, out, bw); GW32(c, out + 4, bh); GW32(c, out + 8, bw);
    GW32(c, out + 0xc, g.x0); GW32(c, out + 0x10, -g.y0);
    int asc = (int)lroundf(f->ascent * f->sy * 64.f), desc = (int)lroundf(f->descent * f->sy * 64.f);
    uint32_t m = out + 0x14;
    GW32(c, m + 0x00, (uint32_t)(bw * 64)); GW32(c, m + 0x04, (uint32_t)(bh * 64));
    GW32(c, m + 0x08, asc); GW32(c, m + 0x0c, desc);
    GW32(c, m + 0x10, (uint32_t)(int)lroundf(g.lsb * f->sx * 64.f)); GW32(c, m + 0x14, (uint32_t)(-g.y0 * 64));
    GW32(c, m + 0x18, (uint32_t)(-bw * 32)); GW32(c, m + 0x1c, 0);
    GW32(c, m + 0x20, (uint32_t)(int)lroundf(g.adv * f->sx * 64.f)); GW32(c, m + 0x24, (uint32_t)(asc - desc));
    RET(0);
}
static void pvf_GetCharImageRect(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); uint32_t cp = ARG(1) & 0xffff, out = ARG(2);
    if (!f || !out) { RET(PVF_E_ARG); return; }
    PvfGlyph g; pvf_glyph(f, cp, &g);
    GW16(c, out, g.x1 - g.x0); GW16(c, out + 2, g.y1 - g.y0);
    RET(0);
}
static int pvf_draw(GuestCtx *c, PvfFont *f, uint32_t cp, uint32_t rec, int clip, int cx, int cy, int cw, int ch) {
    if (!rec) return (int)PVF_E_ARG;
    uint32_t fmt = GR32(c, rec); int32_t xp = (int32_t)GR32(c, rec + 4), yp = (int32_t)GR32(c, rec + 8);
    int bw = GR16(c, rec + 0xc), bh = GR16(c, rec + 0xe), pitch = GR16(c, rec + 0x10); uint32_t buf = GR32(c, rec + 0x14);
    if (!buf) return (int)PVF_E_ARG;
    PvfGlyph g; pvf_glyph(f, cp, &g);
    float fx = (float)(xp & 63) / 64.0f;
    int sx0, sy0, sx1, sy1;
    stbtt_GetGlyphBitmapBoxSubpixel(&f->fi, g.gi, f->sx, f->sy, fx, 0.0f, &sx0, &sy0, &sx1, &sy1);
    g.x0 = sx0; g.y0 = sy0; g.x1 = sx1; g.y1 = sy1;
    int gw = g.x1 - g.x0, gh = g.y1 - g.y0;
    if (gw <= 0 || gh <= 0) return 0;
    uint8_t *tmp = (uint8_t *)calloc((size_t)gw * gh, 1);
    if (!tmp) return (int)PVF_E_NOMEMORY;
    stbtt_MakeGlyphBitmapSubpixel(&f->fi, tmp, gw, gh, gw, f->sx, f->sy, fx, 0.0f, g.gi);
    int ox = (xp >> 6) + g.x0, oy = (yp >> 6) + g.y0;      /* top-left of the glyph bitmap inside the user buffer */
    uint8_t *dst = (uint8_t *)G2H(buf);
    for (int y = 0; y < gh; y++) {
        int py = oy + y; if (py < 0 || py >= bh) continue;
        if (clip && (py < cy || py >= cy + ch)) continue;
        for (int x = 0; x < gw; x++) {
            int px = ox + x; if (px < 0 || px >= bw) continue;
            if (clip && (px < cx || px >= cx + cw)) continue;
            uint8_t v = tmp[(size_t)y * gw + x];
            if (!v) continue;
            if (fmt == 0) {                                   /* 4-bit luminance, two pixels per byte (even x = low nibble) */
                uint8_t *p = dst + (size_t)py * pitch + px / 2; uint8_t n = (uint8_t)(v >> 4);
                if (px & 1) { if ((*p >> 4) < n) *p = (uint8_t)((*p & 0x0f) | (n << 4)); }
                else { if ((*p & 15) < n) *p = (uint8_t)((*p & 0xf0) | n); }
            } else {                                          /* 8-bit */
                uint8_t *p = dst + (size_t)py * pitch + px; if (*p < v) *p = v;
            }
        }
    }
    free(tmp);
    return 0;
}
static void pvf_GetCharGlyphImage(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); if (!f) { RET(PVF_E_ARG); return; }
    RET(pvf_draw(c, f, ARG(1) & 0xffff, ARG(2), 0, 0, 0, 0, 0));
}
static void pvf_GetCharGlyphImageClip(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); if (!f) { RET(PVF_E_ARG); return; }
    RET(pvf_draw(c, f, ARG(1) & 0xffff, ARG(2), 1, (int)ARG(3), (int)ARG(4), (int)ARG(5), (int)ARG(6)));
}
static void pvf_IsElement(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); if (!f) { RET(0); return; }
    RET(stbtt_FindGlyphIndex(&f->fi, (int)(ARG(1) & 0xffff)) != 0);
}
static void pvf_GetKerningInfo(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); uint32_t out = ARG(3);
    if (!f || !out) { RET(PVF_E_ARG); return; }
    int k = stbtt_GetCodepointKernAdvance(&f->fi, (int)(ARG(1) & 0xffff), (int)(ARG(2) & 0xffff));
    GW32(c, out, (uint32_t)(int)lroundf(k * f->sx * 64.f)); GW32(c, out + 4, 0);
    GW32(c, out + 8, rt_f2u(k * f->sx)); GW32(c, out + 12, 0);
    RET(0);
}
static void pvf_GetFontInfo(GuestCtx *c) {
    PvfFont *f = pvf_font(ARG(0)); uint32_t out = ARG(1);
    if (!f || !out) { RET(PVF_E_ARG); return; }
    memset(G2H(out), 0, 0x100);
    GW32(c, out + 0x68, (uint32_t)f->fi.numGlyphs);       /* numChars (approximation: glyph count) */
    RET(0);
}
static void pvf_PointToPixelH(GuestCtx *c) { PvfLib *l = pvf_lib(ARG(0)); if (ARG(1)) GW32(c, ARG(1), l ? 0 : PVF_E_LIBID); c->vfp.f[0] = c->vfp.f[0] * (l ? l->hres : 72.f) / 72.f; }
static void pvf_PointToPixelV(GuestCtx *c) { PvfLib *l = pvf_lib(ARG(0)); if (ARG(1)) GW32(c, ARG(1), l ? 0 : PVF_E_LIBID); c->vfp.f[0] = c->vfp.f[0] * (l ? l->vres : 72.f) / 72.f; }
static void pvf_PixelToPointH(GuestCtx *c) { PvfLib *l = pvf_lib(ARG(0)); if (ARG(1)) GW32(c, ARG(1), l ? 0 : PVF_E_LIBID); c->vfp.f[0] = c->vfp.f[0] * 72.f / (l ? l->hres : 72.f); }
static void pvf_PixelToPointV(GuestCtx *c) { PvfLib *l = pvf_lib(ARG(0)); if (ARG(1)) GW32(c, ARG(1), l ? 0 : PVF_E_LIBID); c->vfp.f[0] = c->vfp.f[0] * 72.f / (l ? l->vres : 72.f); }
static void pvf_SetAlt(GuestCtx *c) { PvfLib *l = pvf_lib(ARG(0)); if (l) l->alt = ARG(1); RET(l ? 0 : PVF_E_LIBID); }
static void pvf_ret0(GuestCtx *c) { RET(0); }
static void pvf_open_nofile(GuestCtx *c) { if (ARG(3)) GW32(c, ARG(3), PVF_E_NOFILE); RET(0); }   /* system fonts: not available */
static void pvf_default_nofile(GuestCtx *c) { if (ARG(1)) GW32(c, ARG(1), PVF_E_NOFILE); RET(0); }

#define PVF_EXPORTS \
    E(scePvfNewLib, pvf_NewLib), E(scePvfDoneLib, pvf_DoneLib), E(scePvfSetResolution, pvf_SetResolution), E(scePvfSetEM, pvf_SetEM), \
    E(scePvfOpenUserMemory, pvf_OpenUserMemory), E(scePvfOpenUserMemoryWithSubfontIndex, pvf_OpenUserMemorySub), \
    E(scePvfOpenUserFile, pvf_OpenUserFile), E(scePvfClose, pvf_Close), E(scePvfSetCharSize, pvf_SetCharSize), \
    E(scePvfGetCharInfo, pvf_GetCharInfo), E(scePvfGetCharImageRect, pvf_GetCharImageRect), \
    E(scePvfGetCharGlyphImage, pvf_GetCharGlyphImage), E(scePvfGetCharGlyphImage_Clip, pvf_GetCharGlyphImageClip), \
    E(scePvfIsElement, pvf_IsElement), E(scePvfGetKerningInfo, pvf_GetKerningInfo), E(scePvfGetFontInfo, pvf_GetFontInfo), \
    E(scePvfPointToPixelH, pvf_PointToPixelH), E(scePvfPointToPixelV, pvf_PointToPixelV), \
    E(scePvfPixelToPointH, pvf_PixelToPointH), E(scePvfPixelToPointV, pvf_PixelToPointV), \
    E(scePvfSetAltCharacterCode, pvf_SetAlt), E(scePvfFlush, pvf_ret0), E(scePvfSetEmboldenRate, pvf_ret0), E(scePvfSetSkewValue, pvf_ret0), \
    E(scePvfOpen, pvf_open_nofile), E(scePvfOpenDefaultJapaneseFontOnSharedMemory, pvf_default_nofile), E(scePvfOpenDefaultLatinFontOnSharedMemory, pvf_default_nofile),
