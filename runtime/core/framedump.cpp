/* framedump.cpp — debug: dump displayed frames to PNG (GR_DUMP_FRAMES="8,12,20" seconds after boot,
 * GR_DUMP_DIR = output dir, default <port>/meta/shots). Hooks sceDisplaySetFrameBuf via the core
 * override table and reads the frame back through runtime/gxm's gxm_debug_readback. Also logs a
 * once-per-second frame/brightness summary when GR_FRAME_STATS=1. */
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
extern "C" {
#include "rt.h"
}
#ifdef RT_HAVE_GXM
bool gxm_debug_readback(uint32_t data_addr, std::vector<uint8_t> *rgba, uint32_t *w, uint32_t *h);
#endif

static uint32_t crc_tab[256];
static uint32_t crc32_upd(uint32_t c, const uint8_t *p, size_t n) {
    if (!crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t k = i; for (int j = 0; j < 8; j++) k = (k & 1) ? 0xEDB88320u ^ (k >> 1) : k >> 1; crc_tab[i] = k; }
    c = ~c; while (n--) c = crc_tab[(c ^ *p++) & 0xff] ^ (c >> 8); return ~c;
}
static void put32be(std::vector<uint8_t> &v, uint32_t x) { v.push_back(x >> 24); v.push_back(x >> 16); v.push_back(x >> 8); v.push_back(x); }
static void chunk(FILE *f, const char *type, const std::vector<uint8_t> &d) {
    std::vector<uint8_t> b; put32be(b, (uint32_t)d.size()); b.insert(b.end(), type, type + 4); b.insert(b.end(), d.begin(), d.end());
    put32be(b, crc32_upd(0, b.data() + 4, b.size() - 4)); fwrite(b.data(), 1, b.size(), f);
}
/* PNG with stored (uncompressed) deflate blocks: simple and dependency-free */
static bool write_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    FILE *f = fopen(path, "wb"); if (!f) return false;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    std::vector<uint8_t> ih; put32be(ih, w); put32be(ih, h); ih.push_back(8); ih.push_back(2); ih.push_back(0); ih.push_back(0); ih.push_back(0);
    chunk(f, "IHDR", ih);
    std::vector<uint8_t> raw; raw.reserve((size_t)h * (w * 3 + 1));
    for (uint32_t y = 0; y < h; y++) { raw.push_back(0); for (uint32_t x = 0; x < w; x++) { const uint8_t *p = rgba + ((size_t)y * w + x) * 4; raw.push_back(p[0]); raw.push_back(p[1]); raw.push_back(p[2]); } }
    std::vector<uint8_t> z; z.push_back(0x78); z.push_back(0x01);
    uint32_t a = 1, b2 = 0;
    for (size_t i = 0; i < raw.size(); i++) { a = (a + raw[i]) % 65521; b2 = (b2 + a) % 65521; }
    for (size_t off = 0; off < raw.size();) {
        size_t n = raw.size() - off; if (n > 65535) n = 65535;
        z.push_back(off + n == raw.size() ? 1 : 0); z.push_back(n & 0xff); z.push_back(n >> 8); z.push_back(~n & 0xff); z.push_back((~n >> 8) & 0xff);
        z.insert(z.end(), raw.begin() + off, raw.begin() + off + n); off += n;
    }
    put32be(z, (b2 << 16) | a);
    chunk(f, "IDAT", z); chunk(f, "IEND", {});
    fclose(f); return true;
}

static std::vector<double> g_times; static size_t g_next; static int g_inited, g_stats;
static uint64_t g_frames, g_stat_t;
static void dump_frame(uint32_t base, const char *tag);
extern "C" void framedump_all_surfaces(void);
static void log_scene_stats(void);
static void init_once() {
    if (g_inited) return; g_inited = 1;
    if (const char *e = getenv("GR_DUMP_FRAMES")) { for (const char *p = e; *p;) { g_times.push_back(atof(p)); const char *q = strchr(p, ','); if (!q) break; p = q + 1; } }
    g_stats = getenv("GR_FRAME_STATS") ? 1 : 0;
}

static void dump_frame(uint32_t base, const char *tag) {
#ifdef RT_HAVE_GXM
    std::vector<uint8_t> px; uint32_t w = 0, h = 0;
    if (!gxm_debug_readback(base, &px, &w, &h)) { RT_LOGW("framedump: no readable surface at %08x", base); return; }
    uint64_t sum = 0; uint32_t mx = 0;
    for (size_t i = 0; i < px.size(); i += 4) { uint32_t v = px[i] > px[i + 1] ? px[i] : px[i + 1]; if (px[i + 2] > v) v = px[i + 2]; sum += v; if (v > mx) mx = v; }
    char path[1200];
    const char *dir = getenv("GR_DUMP_DIR");
    if (tag) {
        if (dir) snprintf(path, sizeof path, "%s/frame_%s.png", dir, tag); else snprintf(path, sizeof path, "%s/shots/frame_%s.png", rt_meta_dir(), tag);
        write_png(path, px.data(), w, h);
    }
    RT_LOGI("framedump: fb %08x %ux%u max %u mean %.2f%s%s", base, w, h, mx, (double)sum / (px.size() / 4 ? px.size() / 4 : 1), tag ? " -> " : "", tag ? path : "");
#else
    (void)base; (void)tag;
#endif
}

static void ov_SetFrameBuf(GuestCtx *c) {
    init_once();
    uint32_t fb = ARG(0), base = fb ? R32(c, fb + 4) : 0;
    g_frames++;
    double t = (rt_time_us() - 10000000ull) / 1e6;
    if (base && g_next < g_times.size() && t >= g_times[g_next]) {
        char tag[32]; snprintf(tag, sizeof tag, "t%05.1fs", t); g_next++;
        dump_frame(base, tag);
    } else if (base && g_stats && rt_time_us() - g_stat_t > 1000000) {
        g_stat_t = rt_time_us();
        RT_LOGI("frames: %llu", (unsigned long long)g_frames);
        log_scene_stats();
        dump_frame(base, nullptr);
        static int once; if (!once && g_frames > 150) { once = 1; framedump_all_surfaces(); }
    }
    if (RtImportFn prev = rt_import_prev(NID_sceDisplaySetFrameBuf)) prev(c); else RET(0);
}

/* remember every color surface the game creates (to read back render targets other than the fb) */
static uint32_t g_surf[64]; static uint32_t g_surf_w[64], g_surf_h[64]; static int g_nsurf;
static void ov_ColorSurfaceInit(GuestCtx *c) {
    /* (surface, colorFormat, surfaceType, scaleMode, outputRegisterSize, width, height, strideInPixels, data) */
    uint32_t w = ARG(5), h = ARG(6), data = ARG(8);
    RT_LOGI("ColorSurfaceInit fmt %08x type %x %ux%u stride %u data %08x", ARG(1), ARG(2), w, h, ARG(7), data);
    int k; for (k = 0; k < g_nsurf && g_surf[k] != data; k++) {}
    if (k == g_nsurf && g_nsurf < 64) { g_surf[g_nsurf] = data; g_surf_w[k] = w; g_surf_h[k] = h; g_nsurf++; }
    if (RtImportFn prev = rt_import_prev(NID_sceGxmColorSurfaceInit)) prev(c); else RET(0);
}
/* per-surface scene / draw counters (GR_FRAME_STATS) */
static uint32_t g_cur_surf; static struct { uint32_t data, scenes, draws; } g_sc[64]; static int g_nsc;
static void ov_BeginScene(GuestCtx *c) {
    /* (context, flags, renderTarget, validRegion, vertexSync, fragmentSync, colorSurface*, depthStencil*) */
    uint32_t cs = ARG(6);
    g_cur_surf = cs ? R32(c, cs) : 0;   /* gxm keeps data address in word 0 of its private surface layout */
    int k; for (k = 0; k < g_nsc && g_sc[k].data != g_cur_surf; k++) {}
    if (k == g_nsc && g_nsc < 64) { g_sc[k].data = g_cur_surf; g_nsc++; }
    if (k < 64) g_sc[k].scenes++;
    if (RtImportFn prev = rt_import_prev(NID_sceGxmBeginScene)) prev(c); else RET(0);
}
static void ov_Draw(GuestCtx *c) {
    for (int k = 0; k < g_nsc; k++) if (g_sc[k].data == g_cur_surf) { g_sc[k].draws++; break; }
    if (RtImportFn prev = rt_import_prev(NID_sceGxmDraw)) prev(c); else RET(0);
}
static void log_scene_stats(void) {
    char b[1024]; int n = 0;
    for (int k = 0; k < g_nsc && n < 900; k++) n += snprintf(b + n, sizeof b - n, " %08x:%u/%u", g_sc[k].data, g_sc[k].scenes, g_sc[k].draws);
    RT_LOGI("scenes/draws per color surface:%s", b);
}
extern "C" void framedump_all_surfaces(void) {
    for (int i = 0; i < g_nsurf; i++) { char tag[48]; snprintf(tag, sizeof tag, "surf_%08x", g_surf[i]); dump_frame(g_surf[i], getenv("GR_DUMP_SURFACES") ? tag : nullptr); }
}
extern "C" const RtExport rt_exports_core_framedump[] = {
    { NID_sceDisplaySetFrameBuf, "sceDisplaySetFrameBuf", ov_SetFrameBuf },
    { NID_sceGxmColorSurfaceInit, "sceGxmColorSurfaceInit", ov_ColorSurfaceInit },
    { NID_sceGxmBeginScene, "sceGxmBeginScene", ov_BeginScene },
    { NID_sceGxmDraw, "sceGxmDraw", ov_Draw },
    { 0, 0, 0 }
};
