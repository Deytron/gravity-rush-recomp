#ifndef RT_HOSTFIBER_H
#define RT_HOSTFIBER_H
#include <stddef.h>
typedef struct HostFiber HostFiber;
HostFiber *hf_thread(void);                                        /* the calling thread's own context */
HostFiber *hf_create(size_t stack, void (*fn)(void *), void *arg); /* fn must never return */
void       hf_switch(HostFiber *from, HostFiber *to);
void       hf_destroy(HostFiber *f);
#endif
