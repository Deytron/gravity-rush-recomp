/* audiodec.inc.c — SceAudiodecUser (ATRAC9 via LibAtrac9, AAC via FDK-AAC) + SceCodecEngineUser (guest memory blocks).
 *
 * Codecs the game uses: ATRAC9 (type 0x1003, sxd sound banks, created with sceAudiodecCreateDecoder) and AAC
 * (type 0x1005, cutscene audio, created with sceAudiodecCreateDecoderExternal on a codec-engine memory block).
 * Struct layouts (guest, 32-bit):
 *   SceAudiodecCtrl  size@0 handle@4 pEs@8 inputEsSize@c maxEsSize@10 pPcm@14 outputPcmSize@18 maxPcmSize@1c wordLength@20 pInfo@24
 *   AT9 info         size@0 configData[4]@4 ch@8 bitRate@c samplingRate@10 superFrameSize@14 framesInSuperFrame@18
 *   AAC info         size@0 isAdts@4 ch@8 samplingRate@c isSbr@10
 * One sceAudiodecDecode() call decodes exactly one codec frame.
 */
#include "third_party/libatrac9/libatrac9.h"
#include "third_party/libatrac9/error_codes.h"
#include "third_party/libatrac9/structures.h"   /* Atrac9Handle: resync of the superframe index */
#include "../media_aac_new/aacdecoder_lib.h"   /* FDK-API shim over FAAD2 (GPL-2.0+); FDK-AAC no longer compiled */

#define AD_TYPE_AT9  0x1003
#define AD_TYPE_MP3  0x1004
#define AD_TYPE_AAC  0x1005
#define AD_MAX_DEC   64
#define AD_E_API_FAIL        0x807F0000
#define AD_E_INVALID_TYPE    0x807F0001
#define AD_E_NOT_INIT        0x807F0005
#define AD_E_INVALID_PTR     0x807F0008
#define AD_E_INVALID_HANDLE  0x807F0009
#define AD_E_INVALID_SIZE    0x807F000D
#define AD_E_AT9_CONFIG      0x807F2000

typedef struct {
    int used, type;
    void *at9; Atrac9CodecInfo ai;
    HANDLE_AACDECODER aac; int ch, rate, adts, sbr;
    uint8_t cfg[4]; uint32_t nok; int sf_idx, sf_left;   /* AT9: frame index / bytes left in current superframe */
} AdDec;
static AdDec g_ad[AD_MAX_DEC];
static pthread_mutex_t g_ad_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_ad_inited;

static AdDec *ad_get(int handle) {
    int i = handle - 0x4000;
    return (i >= 0 && i < AD_MAX_DEC && g_ad[i].used) ? &g_ad[i] : NULL;
}

static void ad_destroy(AdDec *d) {
    if (d->at9) Atrac9ReleaseHandle(d->at9);
    if (d->aac) aacDecoder_Close(d->aac);
    memset(d, 0, sizeof *d);
}

static const int g_aac_rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };

static int aac_open(AdDec *d) {
    if (d->aac) { aacDecoder_Close(d->aac); d->aac = NULL; }
    d->aac = aacDecoder_Open(d->adts ? TT_MP4_ADTS : TT_MP4_RAW, 1);
    if (!d->aac) return -1;
    if (!d->adts) {
        int sfi = 4; for (int i = 0; i < 13; i++) if (g_aac_rates[i] == d->rate) sfi = i;
        int ch = d->ch < 1 ? 2 : d->ch;
        UCHAR asc[2] = { (UCHAR)((2 << 3) | (sfi >> 1)), (UCHAR)(((sfi & 1) << 7) | (ch << 3)) };   /* AOT 2 (LC) */
        UCHAR *p = asc; UINT sz = 2;
        if (aacDecoder_ConfigRaw(d->aac, &p, &sz) != AAC_DEC_OK) return -1;
    }
    aacDecoder_SetParam(d->aac, AAC_PCM_MAX_OUTPUT_CHANNELS, d->ch < 1 ? 2 : d->ch);
    return 0;
}

static int ad_create(GuestCtx *c, uint32_t ctrl, int type) {
    if (!ctrl) return (int)AD_E_INVALID_PTR;
    if (GR32(c, ctrl) != 0x28) return (int)AD_E_INVALID_SIZE;
    uint32_t info = GR32(c, ctrl + 0x24);
    if (!info) return (int)AD_E_INVALID_PTR;
    pthread_mutex_lock(&g_ad_lock);
    int idx = -1; for (int i = 0; i < AD_MAX_DEC; i++) if (!g_ad[i].used) { idx = i; break; }
    if (idx < 0) { pthread_mutex_unlock(&g_ad_lock); return 0x807F0007; }
    AdDec *d = &g_ad[idx]; memset(d, 0, sizeof *d); d->used = 1; d->type = type;
    int rc = 0;
    if (type == AD_TYPE_AT9) {
        memcpy(d->cfg, G2H(info + 4), 4);
        d->at9 = Atrac9GetHandle();
        if (!d->at9 || Atrac9InitDecoder(d->at9, d->cfg) != 0 || Atrac9GetCodecInfo(d->at9, &d->ai) != 0) rc = (int)AD_E_AT9_CONFIG;
        else {
            GW32(c, info + 8, d->ai.channels); GW32(c, info + 0x10, d->ai.samplingRate);
            GW32(c, info + 0x14, d->ai.superframeSize); GW32(c, info + 0x18, d->ai.framesInSuperframe);
            GW32(c, info + 0xc, (uint32_t)((uint64_t)d->ai.superframeSize * 8 * d->ai.samplingRate / (d->ai.frameSamples * d->ai.framesInSuperframe)));
            d->sf_idx = 0; d->sf_left = d->ai.superframeSize;
            GW32(c, ctrl + 0x10, d->ai.superframeSize < 1024 ? d->ai.superframeSize : 1024);
            GW32(c, ctrl + 0x1c, d->ai.frameSamples * d->ai.channels * 2);
        }
    } else if (type == AD_TYPE_AAC) {
        d->adts = (int)GR32(c, info + 4); d->ch = (int)GR32(c, info + 8); d->rate = (int)GR32(c, info + 0xc); d->sbr = (int)GR32(c, info + 0x10);
        if (aac_open(d) != 0) rc = (int)AD_E_API_FAIL;
        GW32(c, ctrl + 0x10, 1536); GW32(c, ctrl + 0x1c, 2048 * (d->ch < 1 ? 2 : d->ch) * (d->sbr ? 2 : 1));
    } else rc = (int)AD_E_INVALID_TYPE;      /* MP3 / CELP are not used by the game */
    if (rc) { ad_destroy(d); pthread_mutex_unlock(&g_ad_lock); MLOGE("audiodec: create type 0x%x failed 0x%x", type, rc); return rc; }
    GW32(c, ctrl + 4, 0x4000 + idx);
    pthread_mutex_unlock(&g_ad_lock);
    MLOGI("audiodec: decoder %d type 0x%x created", 0x4000 + idx, type);
    return 0;
}

static void ad_InitLibrary(GuestCtx *c) { g_ad_inited = 1; RET(0); }
static void ad_TermLibrary(GuestCtx *c) { RET(0); }
static void ad_GetContextSize(GuestCtx *c) { RET(0x2000); }
static void ad_CreateDecoder(GuestCtx *c) { RET(ad_create(c, ARG(0), (int)ARG(1))); }
static void ad_CreateDecoderExternal(GuestCtx *c) { RET(ad_create(c, ARG(0), (int)ARG(1))); }   /* context memory is not needed */

static void ad_Delete(GuestCtx *c) {
    uint32_t ctrl = ARG(0); if (!ctrl) { RET(AD_E_INVALID_PTR); return; }
    pthread_mutex_lock(&g_ad_lock);
    AdDec *d = ad_get((int)GR32(c, ctrl + 4));
    if (d) ad_destroy(d);
    pthread_mutex_unlock(&g_ad_lock);
    GW32(c, ctrl + 4, 0);
    RET(d ? 0 : AD_E_INVALID_HANDLE);
}
static void ad_DeleteExternal(GuestCtx *c) {
    uint32_t pctx = ARG(1);
    ad_Delete(c);
    if (pctx) GW32(c, pctx, 0);
}
static void ad_ClearContext(GuestCtx *c) {
    uint32_t ctrl = ARG(0); if (!ctrl) { RET(AD_E_INVALID_PTR); return; }
    pthread_mutex_lock(&g_ad_lock);
    AdDec *d = ad_get((int)GR32(c, ctrl + 4)); int rc = d ? 0 : (int)AD_E_INVALID_HANDLE;
    if (d && d->type == AD_TYPE_AT9) { Atrac9InitDecoder(d->at9, d->cfg); d->sf_idx = 0; d->sf_left = d->ai.superframeSize; }
    else if (d && d->type == AD_TYPE_AAC) rc = aac_open(d);
    pthread_mutex_unlock(&g_ad_lock);
    RET(rc);
}
static void ad_GetInternalError(GuestCtx *c) { uint32_t p = ARG(1); if (p) GW32(c, p, 0); RET(0); }

static int ad_decode_one(GuestCtx *c, uint32_t ctrl) {
    if (!ctrl) return (int)AD_E_INVALID_PTR;
    if (GR32(c, ctrl) != 0x28) return (int)AD_E_INVALID_SIZE;
    pthread_mutex_lock(&g_ad_lock);
    AdDec *d = ad_get((int)GR32(c, ctrl + 4));
    if (!d) { pthread_mutex_unlock(&g_ad_lock); return (int)AD_E_INVALID_HANDLE; }
    if (d->type == AD_TYPE_AAC && !d->aac) { pthread_mutex_unlock(&g_ad_lock); return (int)AD_E_API_FAIL; }
    uint32_t es = GR32(c, ctrl + 8), pcm = GR32(c, ctrl + 0x14);
    uint32_t es_in = GR32(c, ctrl + 0xc), es_max = GR32(c, ctrl + 0x10);
    int rc = 0;
    if (!es || !pcm) { pthread_mutex_unlock(&g_ad_lock); return (int)AD_E_INVALID_PTR; }
    if (d->type == AD_TYPE_AT9) {
        int used = 0;
        int r = Atrac9Decode(d->at9, (const unsigned char *)G2H(es), (short *)G2H(pcm), &used);
        if (r == (int)ERR_UNPACK_SUPERFRAME_FLAG_INVALID && ((Atrac9Handle *)d->at9)->Frame.IndexInSuperframe != 0) {
            /* a superframe starts here although we are mid-superframe (the game restarted/seeked without ClearContext):
             * the hardware decoder resyncs on the superframe flag, so do the same */
            ((Atrac9Handle *)d->at9)->Frame.IndexInSuperframe = 0; d->sf_idx = 0; d->sf_left = d->ai.superframeSize;
            r = Atrac9Decode(d->at9, (const unsigned char *)G2H(es), (short *)G2H(pcm), &used);
        }
        if (r != 0) { rc = (int)AD_E_API_FAIL; MLOGW("audiodec: ATRAC9 decode error 0x%x after %u ok frames (cfg %02x%02x%02x%02x ch %d frameBytes? sf %d x%d, es %02x %02x %02x %02x)", r, d->nok, d->cfg[0], d->cfg[1], d->cfg[2], d->cfg[3], d->ai.channels, d->ai.superframeSize, d->ai.framesInSuperframe, ((uint8_t*)G2H(es))[0], ((uint8_t*)G2H(es))[1], ((uint8_t*)G2H(es))[2], ((uint8_t*)G2H(es))[3]); }
        else {
            /* Frames inside a superframe are packed back to back (variable length); the game advances its source pointer by
             * inputEsSize. After the last frame of a superframe the unused tail of the superframe is added (hardware behaviour). */
            d->nok++;
            uint32_t consumed = (uint32_t)used;
            d->sf_left -= used; d->sf_idx++;
            if (d->sf_idx >= d->ai.framesInSuperframe) { if (d->sf_left > 0) consumed += (uint32_t)d->sf_left; d->sf_idx = 0; d->sf_left = d->ai.superframeSize; }
            GW32(c, ctrl + 0xc, consumed); GW32(c, ctrl + 0x18, d->ai.frameSamples * d->ai.channels * 2);
        }
    } else {
        UINT size = au_hist_find(es);   /* ctrl.inputEsSize is an output (bytes consumed), never an input */
        if (!size) size = es_max ? es_max : 1536;
        UINT valid;
        UCHAR *bp = (UCHAR *)G2H(es);
        valid = size;
        AAC_DECODER_ERROR e = aacDecoder_Fill(d->aac, &bp, &size, &valid);
        INT_PCM tmp[2048 * 2 * 2];
        if (e == AAC_DEC_OK) e = aacDecoder_DecodeFrame(d->aac, tmp, (INT)(sizeof tmp / sizeof tmp[0]), 0);
        if (e != AAC_DEC_OK) {
            rc = (int)AD_E_API_FAIL; MLOGW("audiodec: AAC decode error 0x%x (handle %d type 0x%x es_in %u size %u ch %d rate %d adts %d es %02x %02x %02x %02x %02x %02x)", (unsigned)e, (int)GR32(c, ctrl + 4), d->type, es_in, size, d->ch, d->rate, d->adts, bp[0], bp[1], bp[2], bp[3], bp[4], bp[5]); }
        else {
            CStreamInfo *si = aacDecoder_GetStreamInfo(d->aac);
            int n = si->frameSize * si->numChannels;
            memcpy(G2H(pcm), tmp, (size_t)n * sizeof(INT_PCM));
            GW32(c, ctrl + 0xc, size - valid); GW32(c, ctrl + 0x18, n * 2);
        }
    }
    pthread_mutex_unlock(&g_ad_lock);
    return rc;
}
static void ad_Decode(GuestCtx *c) { RET(ad_decode_one(c, ARG(0))); }
static void ad_DecodeNFrames(GuestCtx *c) {
    uint32_t ctrl = ARG(0); uint32_t n = ARG(1);
    uint32_t es = GR32(c, ctrl + 8), pcm = GR32(c, ctrl + 0x14), es_tot = 0, pcm_tot = 0; int rc = 0;
    for (uint32_t i = 0; i < n && !rc; i++) {
        GW32(c, ctrl + 8, es + es_tot); GW32(c, ctrl + 0x14, pcm + pcm_tot);
        rc = ad_decode_one(c, ctrl);
        es_tot += GR32(c, ctrl + 0xc); pcm_tot += GR32(c, ctrl + 0x18);
    }
    GW32(c, ctrl + 8, es); GW32(c, ctrl + 0x14, pcm); GW32(c, ctrl + 0xc, es_tot); GW32(c, ctrl + 0x18, pcm_tot);
    RET(rc);
}

/* ---------------- SceCodecEngineUser: "unmap memory blocks" = sub-allocators over guest memory ---------------- */
#define CE_MAX 16
static struct { int used; uint32_t base, size, top; } g_ce[CE_MAX];
static pthread_mutex_t g_ce_lock = PTHREAD_MUTEX_INITIALIZER;

static void ce_Open(GuestCtx *c) {
    uint32_t base = ARG(0), size = ARG(1); int h = -1;
    if (!base || !size) { RET(0x80670001); return; }
    pthread_mutex_lock(&g_ce_lock);
    for (int i = 0; i < CE_MAX; i++) if (!g_ce[i].used) { g_ce[i].used = 1; g_ce[i].base = base; g_ce[i].size = size; g_ce[i].top = 0; h = i + 1; break; }
    pthread_mutex_unlock(&g_ce_lock);
    RET(h > 0 ? h : 0x80670002);
}
static void ce_Close(GuestCtx *c) {
    int h = (int)ARG(0);
    if (h < 1 || h > CE_MAX || !g_ce[h - 1].used) { RET(0x80670001); return; }
    g_ce[h - 1].used = 0; RET(0);
}
static void ce_Alloc(GuestCtx *c) {
    int h = (int)ARG(0); uint32_t size = ARG(1), align = ARG(2);
    if (h < 1 || h > CE_MAX || !g_ce[h - 1].used) { RET(0); return; }
    pthread_mutex_lock(&g_ce_lock);
    uint32_t a = g_ce[h - 1].base + g_ce[h - 1].top;
    if (align > 1) a = (a + align - 1) & ~(align - 1);
    uint32_t r = 0;
    if ((uint64_t)a + size <= (uint64_t)g_ce[h - 1].base + g_ce[h - 1].size) { r = a; g_ce[h - 1].top = a + size - g_ce[h - 1].base; }
    else MLOGW("codecengine: block %d exhausted (need 0x%x align 0x%x, used 0x%x of 0x%x)", h, size, align, g_ce[h - 1].top, g_ce[h - 1].size);
    pthread_mutex_unlock(&g_ce_lock);
    RET(r);
}
static void ce_Free(GuestCtx *c) { RET(0); }   /* bump allocator: memory is reclaimed when the block is closed */

#define AUDIODEC_EXPORTS \
    E(sceAudiodecInitLibrary, ad_InitLibrary), E(sceAudiodecTermLibrary, ad_TermLibrary), \
    E(sceAudiodecGetContextSize, ad_GetContextSize), E(sceAudiodecCreateDecoder, ad_CreateDecoder), \
    E(sceAudiodecCreateDecoderExternal, ad_CreateDecoderExternal), E(sceAudiodecDeleteDecoder, ad_Delete), \
    E(sceAudiodecDeleteDecoderExternal, ad_DeleteExternal), E(sceAudiodecDecode, ad_Decode), \
    E(sceAudiodecDecodeNFrames, ad_DecodeNFrames), E(sceAudiodecClearContext, ad_ClearContext), \
    E(sceAudiodecGetInternalError, ad_GetInternalError), \
    E(sceCodecEngineOpenUnmapMemBlock, ce_Open), E(sceCodecEngineCloseUnmapMemBlock, ce_Close), \
    E(sceCodecEngineAllocMemoryFromUnmapMemBlock, ce_Alloc), E(sceCodecEngineFreeMemoryFromUnmapMemBlock, ce_Free),
