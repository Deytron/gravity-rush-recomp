/*
 * aacdecoder_lib.h — Drop-in GPL-compatible replacement header for FDK-AAC's
 *                    aacDecoder_* API, backed by FAAD2 (GPL-2.0-or-later).
 *
 * Provides the exact types, constants, and function signatures consumed by
 * runtime/media/audiodec.inc.c so FDK-AAC can be swapped out with minimal edits.
 *
 * Code from FAAD2 is copyright (c) Nero AG, www.nero.com (GPL-2.0-or-later).
 */
#ifndef GR_MEDIA_AAC_DECODER_LIB_H
#define GR_MEDIA_AAC_DECODER_LIB_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Basic FDK-compatible integer / sample typedefs (guarded to avoid Windows/header clashes) */
#ifndef FDK_MACHINE_TYPE_COMPAT
#define FDK_MACHINE_TYPE_COMPAT
typedef unsigned char UCHAR;
typedef signed char   SCHAR;
typedef int           INT;
typedef unsigned int  UINT;
typedef int64_t       INT64;
typedef int16_t       INT_PCM;
#endif

/* Transport type identifiers (subset matching FDK_audio.h values) */
typedef enum {
    TT_UNKNOWN       = -1,
    TT_MP4_RAW       = 0,  /* Raw AAC access units (packet-based, configured via ASC) */
    TT_MP4_ADIF      = 1,  /* ADIF bitstream */
    TT_MP4_ADTS      = 2,  /* ADTS framed stream */
    TT_MP4_LATM_MCP1 = 6,
    TT_MP4_LATM_MCP0 = 7,
    TT_MP4_LOAS      = 10,
    TT_DRM           = 12
} TRANSPORT_TYPE;

/* Audio Object Type identifiers (subset matching FDK_audio.h) */
typedef enum {
    AOT_NONE        = -1,
    AOT_NULL_OBJECT = 0,
    AOT_AAC_MAIN    = 1,
    AOT_AAC_LC      = 2,
    AOT_AAC_SSR     = 3,
    AOT_AAC_LTP     = 4,
    AOT_SBR         = 5,
    AOT_ER_AAC_LC   = 17,
    AOT_ER_AAC_LTP  = 19,
    AOT_ER_AAC_LD   = 23,
    AOT_PS          = 29
} AUDIO_OBJECT_TYPE;

/* Decoder error codes (matching FDK-AAC numeric ranges) */
typedef enum {
    AAC_DEC_OK                         = 0x0000,
    AAC_DEC_OUT_OF_MEMORY              = 0x0002,
    AAC_DEC_UNKNOWN                    = 0x0005,

    aac_dec_sync_error_start           = 0x1000,
    AAC_DEC_TRANSPORT_SYNC_ERROR       = 0x1001,
    AAC_DEC_NOT_ENOUGH_BITS            = 0x1002,
    aac_dec_sync_error_end             = 0x1FFF,

    aac_dec_init_error_start           = 0x2000,
    AAC_DEC_INVALID_HANDLE             = 0x2001,
    AAC_DEC_UNSUPPORTED_AOT            = 0x2002,
    AAC_DEC_UNSUPPORTED_FORMAT         = 0x2003,
    AAC_DEC_UNSUPPORTED_MULTILAYER     = 0x2006,
    AAC_DEC_UNSUPPORTED_CHANNELCONFIG  = 0x2007,
    AAC_DEC_UNSUPPORTED_SAMPLINGRATE   = 0x2008,
    AAC_DEC_SET_PARAM_FAIL             = 0x200A,
    AAC_DEC_OUTPUT_BUFFER_TOO_SMALL    = 0x200C,
    aac_dec_init_error_end             = 0x2FFF,

    aac_dec_decode_error_start         = 0x4000,
    AAC_DEC_TRANSPORT_ERROR            = 0x4001,
    AAC_DEC_PARSE_ERROR                = 0x4002,
    AAC_DEC_DECODE_FRAME_ERROR         = 0x4004,
    aac_dec_decode_error_end           = 0x4FFF
} AAC_DECODER_ERROR;

#define IS_INIT_ERROR(err)   ((((err) >= aac_dec_init_error_start) && ((err) <= aac_dec_init_error_end)) ? 1 : 0)
#define IS_DECODE_ERROR(err) ((((err) >= aac_dec_decode_error_start) && ((err) <= aac_dec_decode_error_end)) ? 1 : 0)
#define IS_OUTPUT_VALID(err) (((err) == AAC_DEC_OK) || IS_DECODE_ERROR(err))

/* Decoder parameters (matching FDK-AAC values) */
typedef enum {
    AAC_PCM_DUAL_CHANNEL_OUTPUT_MODE = 0x0002,
    AAC_PCM_OUTPUT_CHANNEL_MAPPING   = 0x0003,
    AAC_PCM_LIMITER_ENABLE           = 0x0004,
    AAC_PCM_MIN_OUTPUT_CHANNELS      = 0x0011,
    AAC_PCM_MAX_OUTPUT_CHANNELS      = 0x0012,
    AAC_CONCEAL_METHOD               = 0x0100,
    AAC_DRC_BOOST_FACTOR             = 0x0200,
    AAC_DRC_ATTENUATION_FACTOR       = 0x0201,
    AAC_DRC_REFERENCE_LEVEL          = 0x0202,
    AAC_TPDEC_CLEAR_BUFFER           = 0x0603
} AACDEC_PARAM;

/* Flags for aacDecoder_DecodeFrame() */
#define AACDEC_CONCEAL 1
#define AACDEC_FLUSH   2
#define AACDEC_INTR    4
#define AACDEC_CLRHIST 8

/* Stream metadata returned by aacDecoder_GetStreamInfo() */
typedef struct {
    INT   sampleRate;          /* Output sample rate in Hz (post-SBR if active) */
    INT   frameSize;           /* Output samples PER CHANNEL (e.g. 1024 LC, 2048 HE-AAC) */
    INT   numChannels;         /* Number of output channels after downmix/upmix */
    INT   aacSampleRate;       /* Core AAC sample rate in Hz */
    INT   profile;             /* -1 for MPEG-4 */
    AUDIO_OBJECT_TYPE aot;     /* Audio Object Type (e.g. AOT_AAC_LC = 2) */
    INT   channelConfig;       /* Channel configuration */
    INT   bitRate;             /* Instantaneous / estimated bitrate */
    INT   aacSamplesPerFrame;  /* Core AAC samples per frame */
    INT   aacNumChannels;      /* Core AAC channel count before rendering */
    AUDIO_OBJECT_TYPE extAot;  /* Extension AOT (AOT_SBR / AOT_PS if active) */
    INT   extSamplingRate;     /* Extension sample rate */
    UINT  outputDelay;         /* Decoder delay in samples */
    UINT  flags;               /* Informational flags */
    INT64 numTotalBytes;
    INT64 numBadBytes;
    INT64 numTotalAccessUnits;
    INT64 numBadAccessUnits;
} CStreamInfo;

typedef struct AAC_DECODER_INSTANCE *HANDLE_AACDECODER;

HANDLE_AACDECODER aacDecoder_Open(TRANSPORT_TYPE transportFmt, UINT nrOfLayers);

void aacDecoder_Close(HANDLE_AACDECODER self);

AAC_DECODER_ERROR aacDecoder_ConfigRaw(HANDLE_AACDECODER self,
                                       UCHAR *conf[],
                                       const UINT length[]);

AAC_DECODER_ERROR aacDecoder_SetParam(const HANDLE_AACDECODER self,
                                      const AACDEC_PARAM param,
                                      const INT value);

AAC_DECODER_ERROR aacDecoder_GetFreeBytes(const HANDLE_AACDECODER self,
                                          UINT *pFreeBytes);

AAC_DECODER_ERROR aacDecoder_Fill(HANDLE_AACDECODER self,
                                  UCHAR *pBuffer[],
                                  const UINT bufferSize[],
                                  UINT *bytesValid);

AAC_DECODER_ERROR aacDecoder_DecodeFrame(HANDLE_AACDECODER self,
                                         INT_PCM *pTimeData,
                                         const INT timeDataSize,
                                         const UINT flags);

CStreamInfo *aacDecoder_GetStreamInfo(HANDLE_AACDECODER self);

#ifdef __cplusplus
}
#endif

#endif /* GR_MEDIA_AAC_DECODER_LIB_H */
