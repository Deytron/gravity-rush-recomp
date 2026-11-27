/* rt_setjmp.h — guest setjmp/longjmp support for recompiled code.
 *
 * The recompiler emits, for a direct call to the SceLibc `setjmp` import stub (NID 0x50B326CE, see
 * gen/imports.h; any call whose import NID == RT_NID_SETJMP):
 *
 *     <flush register locals to c>      // as for any import call (c->r[14] = return address)
 *     RT_GUEST_SETJMP(c);               // instead of rt_import(c, RT_NID_SETJMP)
 *     <reload register locals from c>   // r0 holds 0 (direct) or the longjmp value
 *
 * longjmp stays a normal rt_import: the runtime restores the guest registers saved by setjmp
 * (r4-r11, sp, lr, d8-d15, fpscr) and __builtin_longjmp()s back into the generated function's frame.
 * __builtin_setjmp must run in the generated function itself (that frame must be live at longjmp),
 * hence a macro. If the recompiler does not do this, rt_import(setjmp) still saves guest state and
 * returns 0; a later longjmp then fails with a fatal log naming the jmp_buf.
 */
#ifndef RT_SETJMP_H
#define RT_SETJMP_H
#include <stdint.h>

#define RT_NID_SETJMP  0x50B326CEu   /* checked against nid_ids.h in libc.c */
#define RT_NID_LONGJMP 0x2D81C8C8u

#ifdef __cplusplus
extern "C" {
#endif
struct GuestCtx;
/* saves guest callee-saved state keyed by the guest jmp_buf in r0; returns a host buffer of 5 pointers */
intptr_t *rt_setjmp_slot(struct GuestCtx *c);
#ifdef __cplusplus
}
#endif

/* host setjmp primitive for guest setjmp / thread exit. GCC and clang-x86_64 have __builtin_setjmp (5 words);
 * clang-aarch64 (Android NDK) does not, so use bionic's _setjmp with a full jmp_buf (<= 40 words). */
#ifndef RT_SJ_WORDS
#if defined(__aarch64__) && defined(__clang__)
#include <setjmp.h>
#define RT_SJ_WORDS 40
#define RT_SJ_SET(buf)  _setjmp(*(jmp_buf *)(buf))
#define RT_SJ_LONG(buf) _longjmp(*(jmp_buf *)(buf), 1)
#else
#define RT_SJ_WORDS 5
#define RT_SJ_SET(buf)  __builtin_setjmp((void **)(buf))
#define RT_SJ_LONG(buf) __builtin_longjmp((void **)(buf), 1)
#endif
#endif
#ifndef RT_GUEST_SETJMP
#define RT_GUEST_SETJMP(c) do { intptr_t *rt__hb = rt_setjmp_slot(c); if (RT_SJ_SET(rt__hb) == 0) (c)->r[0] = 0; } while (0)
#endif

#endif
