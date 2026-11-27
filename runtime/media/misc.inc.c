/* misc.inc.c — SceJpegUser (stb_image) and SceScreenShot (no-op).
 *
 * The game (meta/decomp/decomp_016.c FUN_813d73b4/e4) calls
 *   sceJpegGetOutputInfo(jpeg, size, format=0 (RGBA8888), decodeMode=0, SceJpegOutputInfo*)
 *   sceJpegDecodeMJpeg(jpeg, size, out, outSize, decodeMode, temp, tempSize, coef, coefSize)
 * and reads imageWidth/imageHeight/outputBufferSize/tempBufferSize out of the info. Output rows are padded to a multiple
 * of 16 pixels (hardware MCU alignment): pitch[0] = {alignedWidth*4, alignedHeight}; the return value of Decode is
 * (alignedWidth << 16) | alignedHeight.
 * SceJpegOutputInfo: colorSpace@0 imageWidth@4(u16) imageHeight@6(u16) outputBufferSize@8 tempBufferSize@c coefBufferSize@10 pitch[4]@14 {u16 x,y}
 */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "third_party/stb/stb_image.h"

#define JPEG_E_INVALID_POINTER 0x80650003
#define JPEG_E_FORMAT          0x80650001
static int g_jpeg_inited;

static uint32_t jp_align(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

static void jpeg_Init(GuestCtx *c) { g_jpeg_inited = 1; RET(0); }
static void jpeg_Finish(GuestCtx *c) { g_jpeg_inited = 0; RET(0); }

static void jpeg_GetOutputInfo(GuestCtx *c) {
    uint32_t jp = ARG(0), sz = ARG(1), info = ARG(4); int fmt = (int)ARG(2);
    if (!jp || !info || !sz) { RET(JPEG_E_INVALID_POINTER); return; }
    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory((const stbi_uc *)G2H(jp), (int)sz, &w, &h, &comp)) { RET(JPEG_E_FORMAT); return; }
    uint32_t aw = jp_align((uint32_t)w, 16), ah = jp_align((uint32_t)h, 16);
    memset(G2H(info), 0, 0x34);
    GW32(c, info, comp == 1 ? 0x10101 : 0x20202);
    GW16(c, info + 4, w); GW16(c, info + 6, h);
    if (fmt == -1) {                                   /* no colour conversion: planar YCbCr 4:2:0 sized */
        uint32_t tot = aw * ah * 3 / 2;
        GW32(c, info + 8, jp_align(tot, 256)); GW32(c, info + 0xc, 0);
        GW16(c, info + 0x14, aw); GW16(c, info + 0x16, ah);
    } else {
        GW32(c, info + 8, jp_align(aw * 4 * ah, 256)); GW32(c, info + 0xc, jp_align(aw * ah * 3 / 2, 256));
        GW16(c, info + 0x14, aw * 4); GW16(c, info + 0x16, ah);
    }
    GW32(c, info + 0x10, 0x100);
    RET(0);
}

static void jpeg_Decode(GuestCtx *c) {
    uint32_t jp = ARG(0), sz = ARG(1), out = ARG(2), osz = ARG(3);
    if (!jp || !out) { RET(JPEG_E_INVALID_POINTER); return; }
    int w, h, comp;
    stbi_uc *px = stbi_load_from_memory((const stbi_uc *)G2H(jp), (int)sz, &w, &h, &comp, 4);
    if (!px) { MLOGE("sceJpegDecodeMJpeg: decode failed (%s)", stbi_failure_reason()); RET(JPEG_E_FORMAT); return; }
    uint32_t aw = jp_align((uint32_t)w, 16), ah = jp_align((uint32_t)h, 16);
    if ((uint64_t)aw * 4 * ah > osz && osz) { MLOGW("sceJpegDecodeMJpeg: output buffer %u < %u", osz, aw * 4 * ah); }
    uint8_t *dst = (uint8_t *)G2H(out);
    for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * aw * 4, px + (size_t)y * w * 4, (size_t)w * 4);
    stbi_image_free(px);
    RET((aw << 16) | ah);
}

static void ss_ret0(GuestCtx *c) { RET(0); }

#define MISC_EXPORTS \
    E(sceJpegInitMJpeg, jpeg_Init), E(sceJpegFinishMJpeg, jpeg_Finish), E(sceJpegGetOutputInfo, jpeg_GetOutputInfo), \
    E(sceJpegDecodeMJpeg, jpeg_Decode), \
    E(sceScreenShotEnable, ss_ret0), E(sceScreenShotDisable, ss_ret0), E(sceScreenShotSetParam, ss_ret0), \
    E(sceScreenShotSetOverlayImage, ss_ret0),
