/* Used only when runtime/guest.h (owned by the recompiler) does not exist yet.
 * Must stay layout-identical to the DESIGN.md GuestCtx contract. */
#ifndef GUEST_FALLBACK_H
#define GUEST_FALLBACK_H
#include <stdint.h>

typedef struct GuestCtx {
    uint32_t r[16];
    uint32_t n, z, c, v, q;
    uint32_t ge;
    union { uint32_t s[64]; uint64_t d[32]; float f[64]; double fd[32]; } vfp;
    uint32_t fpscr;
    uint8_t *mem;
    void *thread;
    uint32_t tls;
    uint32_t excl_addr; int excl_valid;
} GuestCtx;
typedef void (*GuestFn)(GuestCtx *);
struct GuestFnEntry { uint32_t addr; GuestFn fn; };
#endif
