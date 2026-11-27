#ifndef GR_H264_SHIM_H
#define GR_H264_SHIM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { int width, height; const uint8_t *y, *u, *v; int stride_y, stride_c; } H264Frame;
void *h264_create(void);
void  h264_destroy(void *h);
int   h264_decode(void *h, const uint8_t *data, int len);   /* Annex-B access unit; returns openh264 state (0 ok) */
int   h264_flush(void *h);                                  /* drain delayed frames into the queue; returns queue size */
int   h264_pending(void *h);
int   h264_pop(void *h, H264Frame *out);                    /* next frame in display order; planes valid until next pop */
void  h264_reset(void *h);
#ifdef __cplusplus
}
#endif
#endif
