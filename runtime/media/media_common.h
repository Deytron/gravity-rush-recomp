/* media_common.h — shared by runtime/media sources (unity build: media_all.c includes the .inc.c files). */
#ifndef GR_MEDIA_COMMON_H
#define GR_MEDIA_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <pthread.h>
#ifdef _WIN32
#  include <windows.h>
#else
#  include <unistd.h>
#  include <time.h>
#endif

#include "../core/rt_export.h"
#include "../core/nid_ids.h"
#include "../platform.h"

#define E(name, fn)        { NID_##name, #name, fn }
#define EN(nid, name, fn)  { (nid), name, fn }     /* NID not in nid_ids.h (unnamed imports) */

#define MLOGI(...) rt_log(RT_LOG_INFO, __VA_ARGS__)
#define MLOGW(...) rt_log(RT_LOG_WARN, __VA_ARGS__)
#define MLOGE(...) rt_log(RT_LOG_ERROR, __VA_ARGS__)

static inline void media_sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

/* ---- guest-visible file access (host file, or an entry of the game archive) ---- */
typedef struct MFile MFile;
MFile   *mfile_open(const char *guest_path);               /* NULL if not found */
uint64_t mfile_size(MFile *f);
int64_t  mfile_read(MFile *f, uint64_t pos, void *dst, uint64_t len);   /* bytes read or -1 */
void     mfile_close(MFile *f);

/* ---- small guest-memory helpers ---- */
#define GW8(c, a, v)   rt_w8((c), (uint32_t)(a), (uint8_t)(v))
#define GW16(c, a, v)  rt_w16((c), (uint32_t)(a), (uint16_t)(v))
#define GW32(c, a, v)  rt_w32((c), (uint32_t)(a), (uint32_t)(v))
#define GW64(c, a, v)  rt_w64((c), (uint32_t)(a), (uint64_t)(v))
#define GR32(c, a)     rt_r32((c), (uint32_t)(a))
#define GR16(c, a)     rt_r16((c), (uint32_t)(a))
#define GR8(c, a)      rt_r8((c), (uint32_t)(a))

#endif
