/*
 * aac_faad2_adapter.c — Drop-in FDK-AAC API adapter backed by FAAD2 (2.11.4).
 *
 * Implements the exact aacDecoder_* subset used by runtime/media/audiodec.inc.c:
 *   - aacDecoder_Open / aacDecoder_Close
 *   - aacDecoder_ConfigRaw (AudioSpecificConfig for TT_MP4_RAW)
 *   - aacDecoder_SetParam (AAC_PCM_MAX_OUTPUT_CHANNELS, AAC_PCM_MIN_OUTPUT_CHANNELS,
 *                          AAC_TPDEC_CLEAR_BUFFER, ...)
 *   - aacDecoder_GetFreeBytes
 *   - aacDecoder_Fill (internal input FIFO matching FDK-AAC bytesValid semantics)
 *   - aacDecoder_DecodeFrame (16-bit interleaved PCM, TT_MP4_RAW and TT_MP4_ADTS)
 *   - aacDecoder_GetStreamInfo (per-channel frameSize, numChannels, sampleRate)
 *
 * Licensed under GPL-2.0-or-later.
 * Code from FAAD2 is copyright (c) Nero AG, www.nero.com.
 */
#include "aacdecoder_lib.h"
#include "neaacdec.h"

#include <stdlib.h>
#include <string.h>

/* Internal bitstream FIFO capacity: comfortably exceeds FAAD_MIN_STREAMSIZE * 8 (6144 B)
 * and the Vita SceAudiodec maxEsSize (1536 B), while keeping per-instance footprint small. */
#define ADAPTER_INBUF_CAP 16384u

struct AAC_DECODER_INSTANCE {
    NeAACDecHandle dec;
    TRANSPORT_TYPE transport;
    int initialized;

    /* Configuration / channel constraints */
    int max_out_ch;   /* <= 0 means no downmix cap */
    int min_out_ch;   /* <= 0 means no upmix floor */

    /* Saved raw ASC so we can re-init cleanly if SetParam changes downMatrix */
    uint8_t asc[64];
    uint32_t asc_len;
    int config_dirty;

    /* Internal input bitstream buffer */
    uint8_t inbuf[ADAPTER_INBUF_CAP];
    uint32_t inbuf_len;

    /* Last decoded frame metadata */
    CStreamInfo info;
};

static void apply_faad_config(struct AAC_DECODER_INSTANCE *s) {
    NeAACDecConfigurationPtr cfg = NeAACDecGetCurrentConfiguration(s->dec);
    if (!cfg) return;
    cfg->outputFormat = FAAD_FMT_16BIT;
    cfg->defObjectType = LC;
    cfg->defSampleRate = 48000;
    /* Downmix 5.0 / 5.1 to stereo natively in FAAD2 when capped to 2 channels.
     * Note: FAAD2's downMatrix only activates for 5/6-channel streams; mono/stereo are untouched. */
    cfg->downMatrix = (s->max_out_ch == 2) ? 1 : 0;
    /* Avoid forcing 2x upsampling on pure AAC-LC <= 24 kHz streams without SBR payload;
     * explicit/implicit SBR payloads in the bitstream are still decoded when present. */
    cfg->dontUpSampleImplicitSBR = 1;
    NeAACDecSetConfiguration(s->dec, cfg);
}

static int reinit_raw_asc(struct AAC_DECODER_INSTANCE *s) {
    if (!s->asc_len) return -1;
    if (s->dec) {
        NeAACDecClose(s->dec);
        s->dec = NULL;
    }
    s->dec = NeAACDecOpen();
    if (!s->dec) return -1;
    apply_faad_config(s);

    unsigned long rate = 0;
    unsigned char ch = 0;
    if (NeAACDecInit2(s->dec, s->asc, (unsigned long)s->asc_len, &rate, &ch) < 0) {
        return -1;
    }
    /* Match FDK-AAC / Vita sceAudiodec 1:1 frame output: FAAD2 suppresses hInfo.samples on
     * frame 0 when hDecoder->frame == 0; setting frame = 1 yields PCM on the first frame too. */
    NeAACDecPostSeekReset(s->dec, 1);
    s->initialized = 1;
    s->config_dirty = 0;
    s->info.sampleRate = (INT)rate;
    s->info.aacSampleRate = (INT)rate;
    s->info.numChannels = (INT)ch;
    s->info.aacNumChannels = (INT)ch;
    s->info.channelConfig = (INT)ch;
    s->info.frameSize = 1024;
    s->info.aacSamplesPerFrame = 1024;
    s->info.aot = AOT_AAC_LC;
    s->info.profile = -1;
    return 0;
}

static int find_adts_sync(const uint8_t *buf, uint32_t len) {
    if (len < 7) return -1;
    for (uint32_t i = 0; i + 7 <= len; i++) {
        if (buf[i] == 0xFF && (buf[i + 1] & 0xF6) == 0xF0) {
            return (int)i;
        }
    }
    return -1;
}

static inline int16_t clamp_s16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

HANDLE_AACDECODER aacDecoder_Open(TRANSPORT_TYPE transportFmt, UINT nrOfLayers) {
    if (nrOfLayers > 1) return NULL;
    if (transportFmt != TT_MP4_RAW && transportFmt != TT_MP4_ADTS && transportFmt != TT_MP4_ADIF) {
        return NULL;
    }

    struct AAC_DECODER_INSTANCE *s =
        (struct AAC_DECODER_INSTANCE *)calloc(1, sizeof(struct AAC_DECODER_INSTANCE));
    if (!s) return NULL;

    s->dec = NeAACDecOpen();
    if (!s->dec) {
        free(s);
        return NULL;
    }

    s->transport = transportFmt;
    s->max_out_ch = 0;
    s->min_out_ch = 0;
    s->info.profile = -1;
    s->info.aot = AOT_AAC_LC;
    apply_faad_config(s);
    return s;
}

void aacDecoder_Close(HANDLE_AACDECODER self) {
    if (!self) return;
    if (self->dec) {
        NeAACDecClose(self->dec);
        self->dec = NULL;
    }
    free(self);
}

AAC_DECODER_ERROR aacDecoder_ConfigRaw(HANDLE_AACDECODER self,
                                       UCHAR *conf[],
                                       const UINT length[]) {
    if (!self || !self->dec) return AAC_DEC_INVALID_HANDLE;
    if (!conf || !conf[0] || !length || length[0] == 0) return AAC_DEC_UNSUPPORTED_FORMAT;
    if (length[0] > sizeof(self->asc)) return AAC_DEC_UNSUPPORTED_FORMAT;

    memcpy(self->asc, conf[0], length[0]);
    self->asc_len = length[0];
    self->inbuf_len = 0;

    if (reinit_raw_asc(self) != 0) {
        self->initialized = 0;
        return AAC_DEC_UNSUPPORTED_FORMAT;
    }
    return AAC_DEC_OK;
}

AAC_DECODER_ERROR aacDecoder_SetParam(const HANDLE_AACDECODER self,
                                      const AACDEC_PARAM param,
                                      const INT value) {
    if (!self || !self->dec) return AAC_DEC_INVALID_HANDLE;

    switch (param) {
    case AAC_PCM_MAX_OUTPUT_CHANNELS:
        if (value < -1 || value > 8) return AAC_DEC_SET_PARAM_FAIL;
        if (self->max_out_ch != value) {
            self->max_out_ch = value;
            apply_faad_config(self);
            if (self->initialized && self->transport == TT_MP4_RAW && self->asc_len > 0) {
                /* Defer re-init until next DecodeFrame only if downMatrix actually matters,
                 * or re-init immediately before any frames have been decoded. */
                if (self->info.numTotalAccessUnits == 0) {
                    if (reinit_raw_asc(self) != 0) return AAC_DEC_SET_PARAM_FAIL;
                } else {
                    self->config_dirty = 1;
                }
            }
        }
        return AAC_DEC_OK;

    case AAC_PCM_MIN_OUTPUT_CHANNELS:
        if (value < -1 || value > 8) return AAC_DEC_SET_PARAM_FAIL;
        self->min_out_ch = value;
        return AAC_DEC_OK;

    case AAC_TPDEC_CLEAR_BUFFER:
        if (value) {
            self->inbuf_len = 0;
            if (self->initialized) NeAACDecPostSeekReset(self->dec, 1);
        }
        return AAC_DEC_OK;

    case AAC_PCM_OUTPUT_CHANNEL_MAPPING:
    case AAC_PCM_DUAL_CHANNEL_OUTPUT_MODE:
    case AAC_PCM_LIMITER_ENABLE:
    case AAC_CONCEAL_METHOD:
    case AAC_DRC_BOOST_FACTOR:
    case AAC_DRC_ATTENUATION_FACTOR:
    case AAC_DRC_REFERENCE_LEVEL:
        /* Accepted as no-op for API compatibility. */
        return AAC_DEC_OK;

    default:
        return AAC_DEC_SET_PARAM_FAIL;
    }
}

AAC_DECODER_ERROR aacDecoder_GetFreeBytes(const HANDLE_AACDECODER self,
                                          UINT *pFreeBytes) {
    if (!self) return AAC_DEC_INVALID_HANDLE;
    if (!pFreeBytes) return AAC_DEC_UNKNOWN;
    *pFreeBytes = (UINT)(ADAPTER_INBUF_CAP - self->inbuf_len);
    return AAC_DEC_OK;
}

AAC_DECODER_ERROR aacDecoder_Fill(HANDLE_AACDECODER self,
                                  UCHAR *pBuffer[],
                                  const UINT bufferSize[],
                                  UINT *bytesValid) {
    if (!self) return AAC_DEC_INVALID_HANDLE;
    if (!pBuffer || !bufferSize || !bytesValid) return AAC_DEC_UNKNOWN;

    UINT valid = *bytesValid;
    if (valid == 0) return AAC_DEC_OK;
    if (!pBuffer[0] || valid > bufferSize[0]) return AAC_DEC_UNKNOWN;

    /* For packet-based raw AAC, each Fill supplies a fresh access unit. */
    if (self->transport == TT_MP4_RAW) {
        self->inbuf_len = 0;
    }

    UINT free_space = (UINT)(ADAPTER_INBUF_CAP - self->inbuf_len);
    UINT to_copy = valid < free_space ? valid : free_space;
    if (to_copy > 0) {
        UINT offset = bufferSize[0] - valid;
        memcpy(self->inbuf + self->inbuf_len, pBuffer[0] + offset, to_copy);
        self->inbuf_len += to_copy;
        *bytesValid = valid - to_copy;
        self->info.numTotalBytes += (INT64)to_copy;
    }
    return AAC_DEC_OK;
}

AAC_DECODER_ERROR aacDecoder_DecodeFrame(HANDLE_AACDECODER self,
                                         INT_PCM *pTimeData,
                                         const INT timeDataSize,
                                         const UINT flags) {
    if (!self || !self->dec) return AAC_DEC_INVALID_HANDLE;
    if (!pTimeData || timeDataSize <= 0) return AAC_DEC_OUTPUT_BUFFER_TOO_SMALL;

    if (flags & (AACDEC_CLRHIST | AACDEC_INTR)) {
        if (self->initialized) NeAACDecPostSeekReset(self->dec, 1);
    }
    if (flags & AACDEC_FLUSH) {
        self->inbuf_len = 0;
        return AAC_DEC_NOT_ENOUGH_BITS;
    }
    if (flags & AACDEC_CONCEAL) {
        INT ch = self->info.numChannels > 0 ? self->info.numChannels : 2;
        INT fs = self->info.frameSize > 0 ? self->info.frameSize : 1024;
        INT tot = ch * fs;
        if (tot > timeDataSize) return AAC_DEC_OUTPUT_BUFFER_TOO_SMALL;
        memset(pTimeData, 0, (size_t)tot * sizeof(INT_PCM));
        return AAC_DEC_OK;
    }

    if (self->inbuf_len == 0) {
        return AAC_DEC_NOT_ENOUGH_BITS;
    }

    /* Lazy initialization for ADTS / ADIF streams */
    if (!self->initialized) {
        if (self->transport == TT_MP4_RAW) {
            return AAC_DEC_UNSUPPORTED_FORMAT;
        }
        if (self->transport == TT_MP4_ADTS) {
            int sync = find_adts_sync(self->inbuf, self->inbuf_len);
            if (sync < 0) {
                /* Keep last 6 bytes in case syncword straddles a chunk boundary */
                if (self->inbuf_len > 6) {
                    memmove(self->inbuf, self->inbuf + (self->inbuf_len - 6), 6);
                    self->inbuf_len = 6;
                }
                return AAC_DEC_TRANSPORT_SYNC_ERROR;
            }
            if (sync > 0) {
                memmove(self->inbuf, self->inbuf + sync, self->inbuf_len - (uint32_t)sync);
                self->inbuf_len -= (uint32_t)sync;
            }
        }
        apply_faad_config(self);
        unsigned long rate = 0;
        unsigned char ch = 0;
        long consumed = NeAACDecInit(self->dec, self->inbuf, (unsigned long)self->inbuf_len, &rate, &ch);
        if (consumed < 0) {
            return AAC_DEC_TRANSPORT_SYNC_ERROR;
        }
        /* Match FDK-AAC 1:1 frame output on the first decoded ADTS frame too. */
        NeAACDecPostSeekReset(self->dec, 1);
        if (consumed > 0) {
            uint32_t c = (uint32_t)consumed;
            if (c >= self->inbuf_len) {
                self->inbuf_len = 0;
                return AAC_DEC_NOT_ENOUGH_BITS;
            }
            memmove(self->inbuf, self->inbuf + c, self->inbuf_len - c);
            self->inbuf_len -= c;
        }
        self->initialized = 1;
        self->info.sampleRate = (INT)rate;
        self->info.numChannels = (INT)ch;
        self->info.channelConfig = (INT)ch;
    } else if (self->transport == TT_MP4_ADTS) {
        /* Resync on ADTS header if needed */
        int sync = find_adts_sync(self->inbuf, self->inbuf_len);
        if (sync < 0) {
            if (self->inbuf_len > 6) {
                memmove(self->inbuf, self->inbuf + (self->inbuf_len - 6), 6);
                self->inbuf_len = 6;
            }
            return AAC_DEC_NOT_ENOUGH_BITS;
        }
        if (sync > 0) {
            memmove(self->inbuf, self->inbuf + sync, self->inbuf_len - (uint32_t)sync);
            self->inbuf_len -= (uint32_t)sync;
        }
        /* Check ADTS frame_length field (13 bits across bytes 3..5) so we don't feed a truncated frame */
        uint32_t adts_len = (((uint32_t)(self->inbuf[3] & 0x03)) << 11) |
                            (((uint32_t)self->inbuf[4]) << 3) |
                            (((uint32_t)self->inbuf[5]) >> 5);
        if (adts_len < 7 || adts_len > self->inbuf_len) {
            return AAC_DEC_NOT_ENOUGH_BITS;
        }
    }

    if (self->config_dirty && self->transport == TT_MP4_RAW && self->asc_len > 0) {
        if (reinit_raw_asc(self) != 0) return AAC_DEC_DECODE_FRAME_ERROR;
    }

    NeAACDecFrameInfo fi;
    memset(&fi, 0, sizeof(fi));
    void *pcm = NeAACDecDecode(self->dec, &fi, self->inbuf, (unsigned long)self->inbuf_len);

    /* Consume input bytes according to transport type */
    if (self->transport == TT_MP4_RAW) {
        /* Packet-based: discard entire access unit after decode attempt (matches FDK-AAC TT_MP4_RAW) */
        self->inbuf_len = 0;
    } else {
        uint32_t used = (uint32_t)fi.bytesconsumed;
        if (used == 0 && fi.error != 0) {
            /* Advance past bad sync byte to avoid infinite loop on corrupt ADTS */
            used = 1;
        }
        if (used >= self->inbuf_len) {
            self->inbuf_len = 0;
        } else if (used > 0) {
            memmove(self->inbuf, self->inbuf + used, self->inbuf_len - used);
            self->inbuf_len -= used;
        }
    }

    self->info.numTotalAccessUnits++;

    if (fi.error != 0 || !pcm || fi.samples == 0 || fi.channels == 0) {
        self->info.numBadAccessUnits++;
        return AAC_DEC_DECODE_FRAME_ERROR;
    }

    const int16_t *src = (const int16_t *)pcm;
    INT src_ch = (INT)fi.channels;
    INT frame_samples = (INT)(fi.samples / (unsigned long)fi.channels);
    INT dst_ch = src_ch;

    if (self->max_out_ch > 0 && dst_ch > self->max_out_ch) {
        dst_ch = self->max_out_ch;
    }
    if (self->min_out_ch > 0 && dst_ch < self->min_out_ch) {
        dst_ch = self->min_out_ch;
    }

    INT out_total = frame_samples * dst_ch;
    if (out_total > timeDataSize) {
        return AAC_DEC_OUTPUT_BUFFER_TOO_SMALL;
    }

    if (dst_ch == src_ch) {
        memcpy(pTimeData, src, (size_t)out_total * sizeof(INT_PCM));
    } else if (dst_ch == 1 && src_ch >= 2) {
        /* Downmix multi-channel -> mono */
        for (INT i = 0; i < frame_samples; i++) {
            int32_t sum = 0;
            for (INT c = 0; c < src_ch; c++) sum += src[i * src_ch + c];
            pTimeData[i] = clamp_s16(sum / src_ch);
        }
    } else if (dst_ch == 2 && src_ch == 1) {
        /* Duplicate mono -> stereo */
        for (INT i = 0; i < frame_samples; i++) {
            pTimeData[i * 2 + 0] = src[i];
            pTimeData[i * 2 + 1] = src[i];
        }
    } else if (dst_ch == 2 && src_ch > 2) {
        /* Fallback multi-channel -> stereo when FAAD2 downMatrix didn't trigger */
        for (INT i = 0; i < frame_samples; i++) {
            pTimeData[i * 2 + 0] = src[i * src_ch + 0];
            pTimeData[i * 2 + 1] = src[i * src_ch + 1];
        }
    } else {
        /* General channel copy / zero-pad */
        for (INT i = 0; i < frame_samples; i++) {
            for (INT c = 0; c < dst_ch; c++) {
                pTimeData[i * dst_ch + c] = (c < src_ch) ? src[i * src_ch + c] : 0;
            }
        }
    }

    /* Populate CStreamInfo with FDK-AAC conventions (frameSize = samples PER CHANNEL) */
    self->info.sampleRate = (INT)fi.samplerate;
    self->info.frameSize = frame_samples;
    self->info.numChannels = dst_ch;
    self->info.aacNumChannels = src_ch;
    self->info.channelConfig = src_ch;
    self->info.aot = (AUDIO_OBJECT_TYPE)fi.object_type;
    self->info.extAot = fi.ps ? AOT_PS : (fi.sbr ? AOT_SBR : AOT_NULL_OBJECT);
    self->info.aacSampleRate = (fi.sbr == SBR_UPSAMPLED) ? (INT)(fi.samplerate / 2) : (INT)fi.samplerate;
    self->info.aacSamplesPerFrame = (fi.sbr == SBR_UPSAMPLED) ? (frame_samples / 2) : frame_samples;
    self->info.extSamplingRate = (fi.sbr == SBR_UPSAMPLED) ? (INT)fi.samplerate : 0;

    return AAC_DEC_OK;
}

CStreamInfo *aacDecoder_GetStreamInfo(HANDLE_AACDECODER self) {
    if (!self) return NULL;
    return &self->info;
}
