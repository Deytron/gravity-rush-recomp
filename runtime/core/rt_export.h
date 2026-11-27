/* rt_export.h — native import registration + helpers shared by all runtime subsystems.
 * Owner: runtime core. Contract (see DESIGN.md "Runtime conventions"):
 *   each subsystem defines   const RtExport rt_exports_<sub>[] = { {nid,"name",fn}, ..., {0,0,0} };
 *   core merges core/gxm/media/input tables at startup (later tables override core entries).
 */
#ifndef RT_EXPORT_H
#define RT_EXPORT_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if defined(__has_include)
#  if __has_include("../guest.h")
#    include "../guest.h"
#    define RT_HAVE_GUEST_H 1
#  endif
#endif
#ifndef RT_HAVE_GUEST_H
#  include "guest_fallback.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*RtImportFn)(GuestCtx *c);
typedef struct RtExport { uint32_t nid; const char *name; RtImportFn fn; } RtExport;

/* ---- guest memory access (runtime side; never collide with guest.h) ---- */
static inline uint8_t  rt_r8 (const GuestCtx *c, uint32_t a) { return c->mem[a]; }
static inline uint16_t rt_r16(const GuestCtx *c, uint32_t a) { uint16_t v; memcpy(&v, c->mem + a, 2); return v; }
static inline uint32_t rt_r32(const GuestCtx *c, uint32_t a) { uint32_t v; memcpy(&v, c->mem + a, 4); return v; }
static inline uint64_t rt_r64(const GuestCtx *c, uint32_t a) { uint64_t v; memcpy(&v, c->mem + a, 8); return v; }
static inline void rt_w8 (GuestCtx *c, uint32_t a, uint8_t v)  { c->mem[a] = v; }
static inline void rt_w16(GuestCtx *c, uint32_t a, uint16_t v) { memcpy(c->mem + a, &v, 2); }
static inline void rt_w32(GuestCtx *c, uint32_t a, uint32_t v) { memcpy(c->mem + a, &v, 4); }
static inline void rt_w64(GuestCtx *c, uint32_t a, uint64_t v) { memcpy(c->mem + a, &v, 8); }

#ifndef R32
#define R8(c, a)      rt_r8((c), (uint32_t)(a))
#define R16(c, a)     rt_r16((c), (uint32_t)(a))
#define R32(c, a)     rt_r32((c), (uint32_t)(a))
#define R64(c, a)     rt_r64((c), (uint32_t)(a))
#define W8(c, a, v)   rt_w8((c), (uint32_t)(a), (uint8_t)(v))
#define W16(c, a, v)  rt_w16((c), (uint32_t)(a), (uint16_t)(v))
#define W32(c, a, v)  rt_w32((c), (uint32_t)(a), (uint32_t)(v))
#define W64(c, a, v)  rt_w64((c), (uint32_t)(a), (uint64_t)(v))
#endif

#define ARG(i)   ((i) < 4 ? c->r[i] : rt_r32(c, c->r[13] + 4u * ((i) - 4)))
#define ARG64(i) ((uint64_t)ARG(i) | ((uint64_t)ARG((i) + 1) << 32))   /* i must be even (AAPCS) */
#define G2H(a)   ((void *)(c->mem + (uint32_t)(a)))   /* guest -> host pointer */
#define G2HS(a)  ((a) ? (const char *)(c->mem + (uint32_t)(a)) : (const char *)0)
#define RET(v)   (c->r[0] = (uint32_t)(v))
#define RET64(v) (c->r[0] = (uint32_t)(uint64_t)(v), c->r[1] = (uint32_t)((uint64_t)(v) >> 32))

/* softfp float/double helpers for imports */
static inline float    rt_u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t rt_f2u(float f)    { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline double   rt_u2d(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static inline uint64_t rt_d2u(double d)   { uint64_t u; memcpy(&u, &d, 8); return u; }

/* ---- core services every subsystem may use ---- */
enum { RT_LOG_DEBUG = 0, RT_LOG_INFO = 1, RT_LOG_WARN = 2, RT_LOG_ERROR = 3 };
void rt_log(int level, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
#define RT_LOGI(...) rt_log(RT_LOG_INFO, __VA_ARGS__)
#define RT_LOGW(...) rt_log(RT_LOG_WARN, __VA_ARGS__)
#define RT_LOGE(...) rt_log(RT_LOG_ERROR, __VA_ARGS__)
#define RT_LOGD(...) rt_log(RT_LOG_DEBUG, __VA_ARGS__)
void rt_fatal(const char *fmt, ...);

/* recompiler-facing entry points (declared in guest.h too) */
void rt_import(GuestCtx *c, uint32_t nid);
void rt_call(GuestCtx *c, uint32_t target);
void rt_bad_return(GuestCtx *c, uint32_t pc);
void rt_trap(GuestCtx *c, uint32_t addr);

/* call guest code from native code: up to 4 args in regs, the rest on the guest stack.
 * Preserves all guest registers except r0/r1 (the result). */
uint32_t rt_call_guest(GuestCtx *c, uint32_t addr, int nargs, ...);
uint64_t rt_call_guest64(GuestCtx *c, uint32_t addr, int nargs, ...);

/* guest memory */
extern uint8_t *g_mem;                                  /* guest base, 4GB reserved */
uint32_t rt_galloc(uint32_t size, uint32_t align);      /* runtime-internal guest heap (never freed by guest) */
void     rt_gfree(uint32_t addr);
uint32_t rt_gstrdup(const char *s);
GuestCtx *rt_current_ctx(void);                         /* this host thread's GuestCtx (NULL if none) */
uint64_t rt_time_us(void);                              /* monotonic µs since process start */

/* native thunks: guest-callable addresses that dispatch to a host function
 * (used for vtables / function pointers the runtime hands to the game). */
uint32_t rt_make_thunk(RtImportFn fn, const char *name);

/* SceUID helpers for subsystems that need kernel-style object ids */
int32_t rt_uid_alloc(void *obj, int type);
void   *rt_uid_get(int32_t uid, int type);
void    rt_uid_free(int32_t uid);

#ifdef __cplusplus
}
#endif
#endif
