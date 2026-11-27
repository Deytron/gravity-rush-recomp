// h264_shim.cpp — thin C interface over OpenH264's decoder (BSD, bundled in third_party/openh264).
// Frames are returned in display order as tightly packed I420 copies owned by the shim.
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
#include "wels/codec_api.h"
#include "h264_shim.h"

struct H264Dec {
    ISVCDecoder *dec = nullptr;
    std::deque<std::vector<uint8_t>> frames;     // [w,h as 2 x int32][Y][U][V]
    int w = 0, h = 0;
    std::vector<uint8_t> cur;
};

static void store(H264Dec *d, unsigned char *const pd[3], const SBufferInfo &bi) {
    int w = bi.UsrData.sSystemBuffer.iWidth, h = bi.UsrData.sSystemBuffer.iHeight;
    int sy = bi.UsrData.sSystemBuffer.iStride[0], sc = bi.UsrData.sSystemBuffer.iStride[1];
    if (w <= 0 || h <= 0 || !pd[0]) return;
    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    std::vector<uint8_t> f(8 + (size_t)w * h + 2 * (size_t)cw * ch);
    memcpy(f.data(), &w, 4); memcpy(f.data() + 4, &h, 4);
    uint8_t *o = f.data() + 8;
    for (int y = 0; y < h; y++) { memcpy(o, pd[0] + (size_t)y * sy, (size_t)w); o += w; }
    for (int y = 0; y < ch; y++) { memcpy(o, pd[1] + (size_t)y * sc, (size_t)cw); o += cw; }
    for (int y = 0; y < ch; y++) { memcpy(o, pd[2] + (size_t)y * sc, (size_t)cw); o += cw; }
    d->frames.push_back(std::move(f));
}

extern "C" void *h264_create(void) {
    H264Dec *d = new H264Dec();
    if (WelsCreateDecoder(&d->dec) != 0 || !d->dec) { delete d; return nullptr; }
    SDecodingParam p; memset(&p, 0, sizeof p);
    p.sVideoProperty.size = sizeof(p.sVideoProperty);
    p.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    p.eEcActiveIdc = ERROR_CON_SLICE_COPY;
    if (d->dec->Initialize(&p) != 0) { WelsDestroyDecoder(d->dec); delete d; return nullptr; }
    int trace = 0; d->dec->SetOption(DECODER_OPTION_TRACE_LEVEL, &trace);
    return d;
}
extern "C" void h264_destroy(void *h) {
    H264Dec *d = (H264Dec *)h; if (!d) return;
    d->dec->Uninitialize(); WelsDestroyDecoder(d->dec); delete d;
}
extern "C" int h264_decode(void *h, const uint8_t *data, int len) {
    H264Dec *d = (H264Dec *)h;
    unsigned char *pd[3] = { 0, 0, 0 }; SBufferInfo bi; memset(&bi, 0, sizeof bi);
    DECODING_STATE st = d->dec->DecodeFrame2(data, len, pd, &bi);
    if (bi.iBufferStatus == 1) store(d, pd, bi);
    return (int)st;
}
extern "C" int h264_flush(void *h) {
    H264Dec *d = (H264Dec *)h;
    { int eos = 1; d->dec->SetOption(DECODER_OPTION_END_OF_STREAM, &eos); }
    for (int i = 0; i < 64; i++) {
        unsigned char *pd[3] = { 0, 0, 0 }; SBufferInfo bi; memset(&bi, 0, sizeof bi);
        d->dec->FlushFrame(pd, &bi);
        if (bi.iBufferStatus != 1) break;
        store(d, pd, bi);
    }
    { int eos = 0; d->dec->SetOption(DECODER_OPTION_END_OF_STREAM, &eos); }
    return (int)d->frames.size();
}
extern "C" int h264_pending(void *h) { return (int)((H264Dec *)h)->frames.size(); }
extern "C" int h264_pop(void *h, H264Frame *out) {
    H264Dec *d = (H264Dec *)h;
    if (d->frames.empty()) return 0;
    d->cur = std::move(d->frames.front()); d->frames.pop_front();
    int w, hh; memcpy(&w, d->cur.data(), 4); memcpy(&hh, d->cur.data() + 4, 4);
    int cw = (w + 1) / 2, ch = (hh + 1) / 2;
    out->width = w; out->height = hh;
    out->y = d->cur.data() + 8; out->u = out->y + (size_t)w * hh; out->v = out->u + (size_t)cw * ch;
    out->stride_y = w; out->stride_c = cw;
    return 1;
}
extern "C" void h264_reset(void *h) {
    H264Dec *d = (H264Dec *)h; d->frames.clear();
    d->dec->Uninitialize();
    SDecodingParam p; memset(&p, 0, sizeof p);
    p.sVideoProperty.size = sizeof(p.sVideoProperty); p.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC; p.eEcActiveIdc = ERROR_CON_SLICE_COPY;
    d->dec->Initialize(&p);
}
