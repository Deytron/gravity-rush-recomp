/* test_main.c — standalone harness. Drives the exported import handlers through a fake guest memory exactly like
 * recompiled game code would (r0-r3 + stack args, results in r0/r1).
 *   media_test mp4   <game path e.g. app0:/mp4/ep0103.mp4>
 *   media_test video <game path> <out.nv12> [maxframes]      full cutscene video loop (demux -> avcdec), writes NV12 frames
 *   media_test audio <game path> <out.wav>                    AAC track -> WAV (sceAudiodec)
 *   media_test aout  <out.wav>                                 sine through sceAudioOut ports (pacing check)
 *   media_test pvf   <game path of ttf/otf> <out.pgm>         render "Gravity Rush 123" with the PVF layer
 *   media_test jpeg  <game path or host path of jpg>
 *   media_test input                                           ctrl/touch/motion smoke test
 *   media_test at9   <config hex4> <raw file>                  decode raw ATRAC9 frames (if you have a stream)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <time.h>
#include "../../core/rt_export.h"
#include "../../platform.h"
#include "../../input/input.h"

extern const RtExport rt_exports_media[];
extern const RtExport rt_exports_input[];
extern PlatInput g_test_input;
void media_audio_set_master_volume(float v);
bool io_translate(const char *g, char *h, size_t c);

#define MEMSZ (256u << 20)
static GuestCtx g_c;
static uint32_t g_brk = 0x10000;

static uint32_t galloc(uint32_t n, uint32_t al) { g_brk = (g_brk + al - 1) & ~(al - 1); uint32_t r = g_brk; g_brk += n; if (g_brk >= MEMSZ - 0x100000) { fprintf(stderr, "guest oom\n"); exit(2); } return r; }
static void *H(uint32_t a) { return g_c.mem + a; }
static uint32_t gstr(const char *s) { uint32_t a = galloc((uint32_t)strlen(s) + 1, 4); strcpy((char *)H(a), s); return a; }
static void w32(uint32_t a, uint32_t v) { memcpy(H(a), &v, 4); }
static uint32_t r32(uint32_t a) { uint32_t v; memcpy(&v, H(a), 4); return v; }
static uint16_t r16(uint32_t a) { uint16_t v; memcpy(&v, H(a), 2); return v; }

static const RtExport *find(const char *name) {
    for (const RtExport *e = rt_exports_media; e->fn; e++) if (!strcmp(e->name, name)) return e;
    for (const RtExport *e = rt_exports_input; e->fn; e++) if (!strcmp(e->name, name)) return e;
    fprintf(stderr, "no export %s\n", name); exit(2);
}
static uint32_t call(const char *name, int n, ...) {
    const RtExport *e = find(name); va_list ap; va_start(ap, n);
    uint32_t sp = 0x8000;                     /* scratch stack area, grows down; stack args at sp.. */
    memset(g_c.r, 0, sizeof g_c.r); g_c.r[13] = sp;
    for (int i = 0; i < n; i++) { uint32_t v = va_arg(ap, uint32_t); if (i < 4) g_c.r[i] = v; else w32(sp + 4 * (i - 4), v); }
    va_end(ap); e->fn(&g_c); return g_c.r[0];
}
static uint64_t call64(const char *name, int n, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { (void)n; call(name, 4, a0, a1, a2, a3); return (uint64_t)g_c.r[0] | ((uint64_t)g_c.r[1] << 32); }

static void init(void) {
    g_c.mem = (uint8_t *)calloc(MEMSZ, 1);
    if (!g_c.mem) { fprintf(stderr, "no mem\n"); exit(2); }
}

static void write_wav(const char *path, const int16_t *pcm, size_t frames, int ch, int rate) {
    FILE *f = fopen(path, "wb"); uint8_t h[44]; uint32_t bytes = (uint32_t)(frames * ch * 2), v;
    memcpy(h, "RIFF", 4); v = 36 + bytes; memcpy(h + 4, &v, 4); memcpy(h + 8, "WAVEfmt ", 8); v = 16; memcpy(h + 16, &v, 4);
    uint16_t s = 1; memcpy(h + 20, &s, 2); s = (uint16_t)ch; memcpy(h + 22, &s, 2); v = (uint32_t)rate; memcpy(h + 24, &v, 4);
    v = (uint32_t)(rate * ch * 2); memcpy(h + 28, &v, 4); s = (uint16_t)(ch * 2); memcpy(h + 32, &s, 2); s = 16; memcpy(h + 34, &s, 2);
    memcpy(h + 36, "data", 4); memcpy(h + 40, &bytes, 4); fwrite(h, 1, 44, f); fwrite(pcm, 1, bytes, f); fclose(f);
}

/* ---- common: open an mp4 like the game does ---- */
typedef struct { uint32_t h, nstreams; int vidx, aidx; uint32_t vw, vh, vprof, vlevel, vref, arate, ach; uint64_t dur; } Mp4Ctx;
static int open_mp4(const char *path, Mp4Ctx *m) {
    memset(m, 0, sizeof *m); m->vidx = m->aidx = -1;
    uint32_t alloc = galloc(20, 4), io = galloc(12, 4), buf = galloc(0x1000, 16);
    m->h = call("sceMp4OpenFile", 7, gstr(path), alloc, io, buf, 0xc0000, 0, 2);
    if (!m->h) return -1;
    uint32_t pn = galloc(4, 4), pd = galloc(8, 8);
    if ((int)call("sceMp4StartFileStreaming", 3, m->h, pn, pd) < 0) return -1;
    m->nstreams = r32(pn); m->dur = (uint64_t)r32(pd) | ((uint64_t)r32(pd + 4) << 32);
    uint32_t info = galloc(0x158, 8);
    for (uint32_t i = 0; i < m->nstreams; i++) {
        call("sceMp4GetStreamInfo", 3, m->h, i, info);
        uint32_t type = r32(info);
        if (type == 0 && m->vidx < 0) { m->vidx = (int)i; m->vw = r32(info + 8); m->vh = r32(info + 0xc); m->vprof = r16(info + 0x10); m->vlevel = r16(info + 0x14); m->vref = *(uint8_t *)H(info + 0x18); }
        if (type == 1 && m->aidx < 0) { m->aidx = (int)i; m->arate = r32(info + 0x38); m->ach = r16(info + 0x4c); }
    }
    return 0;
}

static int cmd_mp4(const char *path) {
    Mp4Ctx m; if (open_mp4(path, &m)) { printf("open failed\n"); return 1; }
    printf("streams %u dur %llu ms; video %d %ux%u prof %u lvl %u ref %u; audio %d %u Hz %u ch\n", m.nstreams, (unsigned long long)m.dur, m.vidx, m.vw, m.vh, m.vprof, m.vlevel, m.vref, m.aidx, m.arate, m.ach);
    for (uint32_t i = 0; i < m.nstreams; i++) call("sceMp4EnableStream", 3, m.h, i, 1);
    uint32_t U = galloc(0x40, 8), buf = galloc(1 << 20, 16); int nv = 0, na = 0; uint64_t bv = 0, ba = 0, lastv = 0, lasta = 0;
    while (call("sceMp4GetNextUnit", 2, m.h, U) == 0) {
        uint32_t sz = r32(U + 8), sid = r32(U + 0x2c); uint64_t pts = (uint64_t)r32(U + 0x10) | ((uint64_t)r32(U + 0x14) << 32);
        call("sceMp4GetNextUnitData", 2, m.h, buf);
        if ((int)sid == m.vidx) { nv++; bv += sz; lastv = pts; if (nv <= 3) printf(" v au %u bytes pts %llu key %u first4 %02x%02x%02x%02x\n", sz, (unsigned long long)pts, r32(U + 0x28), *(uint8_t *)H(buf), *(uint8_t *)H(buf+1), *(uint8_t *)H(buf+2), *(uint8_t *)H(buf+3)); }
        else { na++; ba += sz; lasta = pts; }
    }
    printf("video AUs %d (%llu bytes, last pts %llu = %.3fs), audio AUs %d (%llu bytes, last pts %.3fs)\n", nv, (unsigned long long)bv, (unsigned long long)lastv, lastv / 90000.0, na, (unsigned long long)ba, lasta / 90000.0);
    return 0;
}

static int cmd_video(const char *path, const char *out, int maxf) {
    Mp4Ctx m; if (open_mp4(path, &m) || m.vidx < 0) { printf("open failed\n"); return 1; }
    call("sceMp4EnableStream", 3, m.h, (uint32_t)m.vidx, 1);
    uint32_t W = (m.vw + 15) & ~15u, Hh = (m.vh + 15) & ~15u;
    uint32_t qi = galloc(32, 4); w32(qi, 0x14); w32(qi + 4, W); w32(qi + 8, Hh); w32(qi + 12, m.vref); w32(qi + 16, 1);
    uint32_t szo = galloc(4, 4), szo2 = galloc(4, 4), q2 = galloc(12, 4);
    call("sceVideodecQueryMemSize", 3, 0x1001, qi, szo); w32(q2, W); w32(q2 + 4, Hh); w32(q2 + 8, m.vref); call("sceAvcdecQueryDecoderMemSize", 3, 0x1001, q2, szo2);
    uint32_t blk = galloc(0x600000, 0x100000);
    int ce = (int)call("sceCodecEngineOpenUnmapMemBlock", 2, blk, 0x600000);
    uint32_t fm1 = call("sceCodecEngineAllocMemoryFromUnmapMemBlock", 3, ce, r32(szo), 0x40000);
    uint32_t fm2 = call("sceCodecEngineAllocMemoryFromUnmapMemBlock", 3, ce, r32(szo2), 0x100000);
    if (!fm1 || !fm2) { printf("codec engine alloc failed\n"); return 1; }
    uint32_t ctx = galloc(0x14, 4); w32(ctx + 0xc, fm1); w32(ctx + 0x10, r32(szo));
    call("sceVideodecInitLibraryWithUnmapMem", 3, 0x1001, ctx, qi);
    uint32_t dec = galloc(12, 4); w32(dec + 4, fm2); w32(dec + 8, r32(szo2));
    if ((int)call("sceAvcdecCreateDecoder", 3, 0x1001, dec, q2) < 0) { printf("create failed\n"); return 1; }
    uint32_t frame = galloc(W * Hh * 3 / 2, 256), pic = galloc(0x68, 8), pics = galloc(4, 4), arr = galloc(12, 4), au = galloc(24, 4), U = galloc(0x40, 8), buf = galloc(1 << 20, 16);
    w32(pic, 100); w32(pic + 4, 0x20); w32(pic + 8, W); w32(pic + 0xc, W); w32(pic + 0x10, Hh); w32(pic + 0x3c, frame); w32(pic + 0x40, 0);
    w32(pics, pic); w32(arr + 4, 1); w32(arr + 8, pics);
    FILE *fo = fopen(out, "wb"); int nout = 0, nin = 0;
    uint64_t lastpts = 0; int ordered = 1;
    #define EMIT() do { uint64_t p = ((uint64_t)r32(pic + 0x5c) << 32) | r32(pic + 0x60); if (nout && p < lastpts) ordered = 0; lastpts = p; \
        for (uint32_t y = 0; y < m.vh; y++) fwrite((uint8_t *)H(frame) + (size_t)y * W, 1, m.vw, fo); \
        for (uint32_t y = 0; y < m.vh / 2; y++) fwrite((uint8_t *)H(frame) + (size_t)W * Hh + (size_t)y * W, 1, m.vw, fo); nout++; } while (0)
    while (call("sceMp4GetNextUnit", 2, m.h, U) == 0 && (maxf <= 0 || nin < maxf)) {
        uint32_t sz = r32(U + 8), sid = r32(U + 0x2c);
        call("sceMp4GetNextUnitData", 2, m.h, buf);
        if ((int)sid != m.vidx) continue;
        nin++;
        w32(au, r32(U + 0x14)); w32(au + 4, r32(U + 0x10)); w32(au + 8, r32(U + 0x1c)); w32(au + 12, r32(U + 0x18)); w32(au + 16, buf); w32(au + 20, sz);
        w32(arr, 0);
        if ((int)call("sceAvcdecDecode", 3, dec, au, arr) < 0) { printf("decode error\n"); break; }
        if (r32(arr)) EMIT();
    }
    for (int i = 0; i < 64; i++) { w32(arr, 0); call("sceAvcdecDecodeStop", 2, dec, arr); if (!r32(arr)) break; EMIT(); }
    fclose(fo);
    printf("video: %d AUs in, %d pictures out, pts ascending: %s -> %s (%ux%u nv12)\n", nin, nout, ordered ? "yes" : "NO", out, m.vw, m.vh);
    return nin == nout ? 0 : 3;
}

static int cmd_audio(const char *path, const char *out) {
    Mp4Ctx m; if (open_mp4(path, &m) || m.aidx < 0) { printf("open failed / no audio\n"); return 1; }
    call("sceMp4EnableStream", 3, m.h, (uint32_t)m.aidx, 1);
    uint32_t ctrl = galloc(0x28, 4), info = galloc(0x14, 4), es = galloc(4096, 16), pcm = galloc(16384, 16), U = galloc(0x40, 8);
    w32(ctrl, 0x28); w32(ctrl + 0x20, 16); w32(ctrl + 0x24, info); w32(info, 0x14); w32(info + 8, m.ach); w32(info + 0xc, m.arate);
    if ((int)call("sceAudiodecCreateDecoderExternal", 4, ctrl, 0x1005, galloc(0x2000, 256), 0x2000) < 0) { printf("create failed\n"); return 1; }
    size_t cap = 48000 * 4 * 600, n = 0; int16_t *all = (int16_t *)malloc(cap * sizeof(int16_t)); int frames = 0;
    while (call("sceMp4GetNextUnit", 2, m.h, U) == 0) {
        uint32_t sz = r32(U + 8), sid = r32(U + 0x2c);
        call("sceMp4GetNextUnitData", 2, m.h, es);
        if ((int)sid != m.aidx) continue;
        w32(ctrl + 8, es); w32(ctrl + 0x14, pcm); w32(ctrl + 0xc, getenv("EXACT") ? sz : 0);   /* the game never sets inputEsSize */
        int rc = (int)call("sceAudiodecDecode", 1, ctrl);
        if (rc < 0) { printf("decode rc 0x%x at frame %d\n", rc, frames); break; }
        uint32_t ob = r32(ctrl + 0x18); if (n + ob / 2 > cap) break;
        memcpy(all + n, H(pcm), ob); n += ob / 2; frames++;
    }
    write_wav(out, all, n / m.ach, (int)m.ach, (int)m.arate);
    printf("audio: %d frames, %zu samples/ch @%u Hz -> %s\n", frames, n / m.ach, m.arate, out);
    return 0;
}

static int cmd_aout(const char *out) {
    (void)out;
    uint32_t port = call("sceAudioOutOpenPort", 4, 0, 256, 48000, 1);
    printf("port %d\n", (int)port);
    uint32_t buf = galloc(256 * 4, 16); uint64_t t0 = rt_time_us(); double ph = 0;
    for (int g = 0; g < 200; g++) {
        int16_t *p = (int16_t *)H(buf);
        for (int i = 0; i < 256; i++) { int16_t v = (int16_t)(sin(ph) * 12000); ph += 2 * 3.14159265 * 440 / 48000; p[2*i] = v; p[2*i+1] = v; }
        call("sceAudioOutOutput", 2, port, buf);
    }
    call("sceAudioOutOutput", 2, port, 0);
    double el = (rt_time_us() - t0) / 1e6;
    printf("200 grains of 256 frames (%.3f s of audio) took %.3f s wall -> %s\n", 200 * 256 / 48000.0, el, fabs(el - 200 * 256 / 48000.0) < 0.15 ? "paced OK" : "PACING OFF");
    call("sceAudioOutReleasePort", 1, port); plat_audio_close();
    return 0;
}

static int cmd_pvf(const char *path, const char *out) {
    char host[1100]; (void)host;
    uint32_t err = galloc(4, 4);
    uint32_t lib = call("scePvfNewLib", 2, 0, err);
    union { float f; uint32_t u; } a, b; a.f = 220.f;
    g_c.vfp.f[0] = a.f; g_c.vfp.f[1] = a.f; call("scePvfSetResolution", 1, lib);
    /* load font bytes through the media vfs by asking scePvfOpenUserFile */
    uint32_t font = call("scePvfOpenUserFile", 4, lib, gstr(path), 0, err);
    if (!font) { printf("open font failed err 0x%x\n", r32(err)); return 1; }
    b.f = 30.0f * 72.0f / 220.0f; g_c.vfp.f[0] = b.f; g_c.vfp.f[1] = b.f; call("scePvfSetCharSize", 1, font);
    const char *txt = "Gravity Rush 123 gwy"; int W = 700, Hh = 60;
    uint32_t pix = galloc((uint32_t)(W * Hh), 16), rec = galloc(0x18, 4);
    w32(rec, 2); w32(rec + 0xc, (uint32_t)(W | (Hh << 16))); *(uint16_t *)H(rec + 0x10) = (uint16_t)W; w32(rec + 0x14, pix);
    int x = 10;
    for (const char *p = txt; *p; p++) {
        uint32_t ci = galloc(0x40, 4); call("scePvfGetCharInfo", 3, font, (uint32_t)*p, ci);
        int adv = (int)r32(ci + 0x14 + 0x20);
        w32(rec + 4, (uint32_t)(x * 64)); w32(rec + 8, (uint32_t)(42 * 64));
        call("scePvfGetCharGlyphImage", 3, font, (uint32_t)*p, rec);
        x += adv / 64;
    }
    FILE *f = fopen(out, "wb"); fprintf(f, "P5\n%d %d\n255\n", W, Hh); fwrite(H(pix), 1, (size_t)(W * Hh), f); fclose(f);
    printf("pvf: wrote %s (pen end x=%d)\n", out, x);
    return 0;
}

static int cmd_jpeg(const char *path) {
    char host[1100]; io_translate(path, host, sizeof host);
    FILE *f = fopen(host, "rb"); if (!f) { f = fopen(path, "rb"); } if (!f) { printf("no file\n"); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); uint32_t jb = galloc((uint32_t)n, 16); fread(H(jb), 1, (size_t)n, f); fclose(f);
    call("sceJpegInitMJpeg", 1, 0); uint32_t info = galloc(0x40, 4);
    int rc = (int)call("sceJpegGetOutputInfo", 5, jb, (uint32_t)n, 0, 0, info);
    printf("info rc %d: %ux%u out %u temp %u pitch %ux%u\n", rc, r16(info + 4), r16(info + 6), r32(info + 8), r32(info + 0xc), r16(info + 0x14), r16(info + 0x16));
    uint32_t out = galloc(r32(info + 8), 256), tmp = galloc(r32(info + 0xc), 256);
    int d = (int)call("sceJpegDecodeMJpeg", 9, jb, (uint32_t)n, out, r32(info + 8), 0, tmp, r32(info + 0xc), 0, 0);
    printf("decode -> 0x%08x ; first px %02x%02x%02x%02x\n", d, *(uint8_t *)H(out), *(uint8_t *)H(out+1), *(uint8_t *)H(out+2), *(uint8_t *)H(out+3));
    return 0;
}

static int cmd_input(void) {
    memset(&g_test_input, 0, sizeof g_test_input);
    g_test_input.buttons = PLAT_BTN_CROSS | PLAT_BTN_L1; g_test_input.lx = 255; g_test_input.ly = 0; g_test_input.rx = g_test_input.ry = 128;
    g_test_input.front_count = 2; g_test_input.front[0] = (PlatTouch){ 5, 0.5f, 0.5f }; g_test_input.front[1] = (PlatTouch){ 9, 0.1f, 0.95f };
    uint32_t d = galloc(32, 8);
    uint32_t cr = call("sceCtrlReadBufferPositive", 3, 0, d, 8);
    printf("ctrl ret %u buttons %08x lx %u ly %u\n", cr, r32(d + 8), *(uint8_t *)H(d + 12), *(uint8_t *)H(d + 13));
    call("sceTouchSetSamplingState", 2, 0, 1); call("sceTouchSetSamplingState", 2, 1, 1);
    uint32_t t = galloc(144, 8);
    call("sceTouchPeek", 3, 0, t, 8);
    printf("front touches %u: id %u (%d,%d) id %u (%d,%d)\n", r32(t + 12), *(uint8_t *)H(t + 16), (int16_t)r16(t + 18), (int16_t)r16(t + 20), *(uint8_t *)H(t + 32), (int16_t)r16(t + 34), (int16_t)r16(t + 36));
    float rr[1][4] = { { 0.0f, 0.8f, 0.3f, 1.0f } }; inp_set_rear_regions(rr, 1);
    call("sceTouchPeek", 3, 0, t, 8); printf("front with rear region: %u touches\n", r32(t + 12));
    call("sceTouchPeek", 3, 1, t, 8); printf("back: %u touches, y=%d\n", r32(t + 12), (int16_t)r16(t + 20));
    /* motion: device rotating about z at 1 rad/s for 0.5s */
    g_test_input.has_motion = 1; g_test_input.accel[2] = 1.0f; g_test_input.gyro[2] = 1.0f;
    call("sceMotionSetTiltCorrection", 1, 1); call("sceMotionStartSampling", 0); call("sceMotionReset", 0);
    struct timespec ts = { 0, 500 * 1000000L }; nanosleep(&ts, NULL);
    uint32_t ms = galloc(256, 8); int rc = (int)call("sceMotionGetState", 1, ms);
    float f[62]; memcpy(f, H(ms), sizeof f);
    printf("motion rc %d: accel %.2f %.2f %.2f gyro %.2f %.2f %.2f quat %.3f %.3f %.3f %.3f\n", rc, f[1], f[2], f[3], f[4], f[5], f[6], f[10], f[11], f[12], f[13]);
    return 0;
}

static int cmd_at9(const char *cfghex, const char *file) {
    unsigned c0, c1, c2, c3; sscanf(cfghex, "%2x%2x%2x%2x", &c0, &c1, &c2, &c3);
    uint32_t ctrl = galloc(0x28, 4), info = galloc(0x1c, 4);
    w32(ctrl, 0x28); w32(ctrl + 0x20, 16); w32(ctrl + 0x24, info); w32(info, 0x1c);
    uint8_t *ib = (uint8_t *)H(info + 4); ib[0] = (uint8_t)c0; ib[1] = (uint8_t)c1; ib[2] = (uint8_t)c2; ib[3] = (uint8_t)c3;
    int rc = (int)call("sceAudiodecCreateDecoder", 2, ctrl, 0x1003);
    printf("create rc 0x%x ch %u rate %u superframe %u frames/sf %u maxEs %u maxPcm %u\n", rc, r32(info + 8), r32(info + 0x10), r32(info + 0x14), r32(info + 0x18), r32(ctrl + 0x10), r32(ctrl + 0x1c));
    if (rc < 0) return 1;
    FILE *f = fopen(file, "rb"); if (!f) return 1; fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t es = galloc((uint32_t)n + 64, 16), pcm = galloc(8192 * 2, 16); fread(H(es), 1, (size_t)n, f); fclose(f);
    long pos = 0; int frames = 0; int16_t *all = (int16_t *)malloc(48000 * 4 * 120); size_t cnt = 0; uint32_t ch = r32(info + 8);
    while (pos < n) {
        w32(ctrl + 8, es + (uint32_t)pos); w32(ctrl + 0x14, pcm);
        rc = (int)call("sceAudiodecDecode", 1, ctrl); if (rc < 0) { printf("decode rc 0x%x at %ld\n", rc, pos); break; }
        uint32_t used = r32(ctrl + 0xc), ob = r32(ctrl + 0x18); if (!used) break; pos += used; memcpy(all + cnt, H(pcm), ob); cnt += ob / 2; frames++;
    }
    write_wav("at9_out.wav", all, cnt / ch, (int)ch, (int)r32(info + 0x10)); printf("at9: %d frames -> at9_out.wav\n", frames);
    return 0;
}

int main(int argc, char **argv) {
    init();
    if (argc < 2) { fprintf(stderr, "usage: media_test mp4|video|audio|aout|pvf|jpeg|input|at9 ...\n"); return 1; }
    if (!strcmp(argv[1], "mp4") && argc >= 3) return cmd_mp4(argv[2]);
    if (!strcmp(argv[1], "video") && argc >= 4) return cmd_video(argv[2], argv[3], argc > 4 ? atoi(argv[4]) : 0);
    if (!strcmp(argv[1], "audio") && argc >= 4) return cmd_audio(argv[2], argv[3]);
    if (!strcmp(argv[1], "aout")) return cmd_aout(argc > 2 ? argv[2] : "");
    if (!strcmp(argv[1], "pvf") && argc >= 4) return cmd_pvf(argv[2], argv[3]);
    if (!strcmp(argv[1], "jpeg") && argc >= 3) return cmd_jpeg(argv[2]);
    if (!strcmp(argv[1], "input")) return cmd_input();
    if (!strcmp(argv[1], "at9") && argc >= 4) return cmd_at9(argv[2], argv[3]);
    fprintf(stderr, "bad args\n"); return 1;
}
