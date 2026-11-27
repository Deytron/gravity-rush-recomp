#ifndef GR_CRASH_H
#define GR_CRASH_H

#ifdef __cplusplus
extern "C" {
#endif

/* Install sigaction crash handlers (SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE)
 * on an alternate signal stack to log signal info + native backtrace. */
void gr_crash_install(void);

#ifdef __cplusplus
}
#endif

#endif /* GR_CRASH_H */
