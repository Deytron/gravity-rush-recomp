#ifndef GFMT_H
#define GFMT_H
#include "rt_export.h"
/* Guest variadic argument source: either the call's own registers/stack (starting at ARG(i)),
 * or an ARM va_list (a guest pointer to the argument area). */
enum { GVA_REGS = 0, GVA_LIST = 1 };
typedef struct { GuestCtx *c; int mode; uint32_t i; uint32_t p; } GuestVa;
static inline GuestVa gva_regs(GuestCtx *c, uint32_t first) { GuestVa v = { c, GVA_REGS, first, 0 }; return v; }
static inline GuestVa gva_list(GuestCtx *c, uint32_t ap) { GuestVa v = { c, GVA_LIST, 0, ap }; return v; }
/* returns malloc'd host string (caller frees) */
char *gfmt_format(GuestCtx *c, const char *fmt, GuestVa *va, size_t *outlen);
int   gfmt_scan(GuestCtx *c, const char *str, const char *fmt, GuestVa *va);
#endif
