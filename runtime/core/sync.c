/* sync.c — semaphores, event flags, mutexes, condition variables, lightweight mutex/cond.
 * All state is protected by g_klock; each object has a condvar waiters sleep on. */
#include "rt.h"
#include <stdlib.h>

typedef struct { char name[32]; uint32_t attr; int32_t count, max; pthread_cond_t cv; int deleted; } KSema;
typedef struct { char name[32]; uint32_t attr; uint32_t bits; pthread_cond_t cv; int deleted, waiters; } KEvf;
typedef struct { char name[32]; uint32_t attr; KThread *owner; int32_t count; pthread_cond_t cv; int deleted;
                 uint32_t work; /* lwmutex work area or 0 */ } KMutex;
typedef struct { char name[32]; uint32_t attr; KMutex *mutex; int waiters, tokens; pthread_cond_t cv; int deleted;
                 uint32_t work; } KCond;

static inline void wk(const char *k, const void *o) { KThread *t = kthread_self(); if (t) { t->wait_kind = k; t->wait_obj = (uint32_t)(uintptr_t)o; } }
static void name_copy(char *dst, GuestCtx *c, uint32_t p) { snprintf(dst, 32, "%s", p ? (const char *)G2H(p) : ""); }

/* ---------------- semaphores ---------------- */
static void s_CreateSema(GuestCtx *c) {
    KSema *s = (KSema *)calloc(1, sizeof *s);
    name_copy(s->name, c, ARG(0));
    s->attr = ARG(1); s->count = (int32_t)ARG(2); s->max = (int32_t)ARG(3);
    pthread_cond_init(&s->cv, NULL);
    RET(rt_uid_alloc(s, UID_SEMA));
}
static void s_DeleteSema(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KSema *s = (KSema *)rt_uid_get((int32_t)ARG(0), UID_SEMA);
    if (!s) { pthread_mutex_unlock(&g_klock); RET(SCE_KERNEL_ERROR_UNKNOWN_UID); return; }
    s->deleted = 1; pthread_cond_broadcast(&s->cv);
    rt_uid_free((int32_t)ARG(0));
    pthread_mutex_unlock(&g_klock);   /* ponytail: object leaked so late waiters don't touch freed memory */
    RET(0);
}
static void s_SignalSema(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KSema *s = (KSema *)rt_uid_get((int32_t)ARG(0), UID_SEMA);
    int32_t n = (int32_t)ARG(1);
    uint32_t r = 0;
    if (!s) r = SCE_KERNEL_ERROR_UNKNOWN_UID;
    else if (s->count + n > s->max) r = SCE_KERNEL_ERROR_SEMA_OVF;
    else { s->count += n; pthread_cond_broadcast(&s->cv); }
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void s_WaitSema(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KSema *s = (KSema *)rt_uid_get((int32_t)ARG(0), UID_SEMA);
    int32_t need = (int32_t)ARG(1); if (need < 1) need = 1;
    uint32_t r = 0; uint64_t dl = 0;
    if (!s) r = SCE_KERNEL_ERROR_UNKNOWN_UID;
    else {
        wk(s->name[0] ? s->name : "sema", (void *)(uintptr_t)ARG(0));
        while (s->count < need && !s->deleted) if (kwait(&s->cv, ARG(2), c, &dl)) { r = SCE_KERNEL_ERROR_WAIT_TIMEOUT; break; }
        wk(NULL, NULL);
        if (s->deleted) r = SCE_KERNEL_ERROR_WAIT_DELETE;
        else if (!r) s->count -= need;
    }
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void s_PollSema(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KSema *s = (KSema *)rt_uid_get((int32_t)ARG(0), UID_SEMA);
    int32_t need = (int32_t)ARG(1);
    uint32_t r = 0;
    if (!s) r = SCE_KERNEL_ERROR_UNKNOWN_UID;
    else if (s->count < need) r = SCE_KERNEL_ERROR_SEMA_ZERO;
    else s->count -= need;
    pthread_mutex_unlock(&g_klock);
    RET(r);
}

/* ---------------- event flags ---------------- */
#define EVF_WAITMODE_OR        1
#define EVF_WAITMODE_CLEAR_ALL 2
#define EVF_WAITMODE_CLEAR_PAT 4
static void e_Create(GuestCtx *c) {
    KEvf *e = (KEvf *)calloc(1, sizeof *e);
    name_copy(e->name, c, ARG(0));
    e->attr = ARG(1); e->bits = ARG(2);
    pthread_cond_init(&e->cv, NULL);
    RET(rt_uid_alloc(e, UID_EVF));
}
static void e_Delete(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KEvf *e = (KEvf *)rt_uid_get((int32_t)ARG(0), UID_EVF);
    if (e) { e->deleted = 1; pthread_cond_broadcast(&e->cv); rt_uid_free((int32_t)ARG(0)); }
    pthread_mutex_unlock(&g_klock);
    RET(e ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static void e_Set(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KEvf *e = (KEvf *)rt_uid_get((int32_t)ARG(0), UID_EVF);
    if (e) { e->bits |= ARG(1); pthread_cond_broadcast(&e->cv); }
    pthread_mutex_unlock(&g_klock);
    RET(e ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static void e_Clear(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KEvf *e = (KEvf *)rt_uid_get((int32_t)ARG(0), UID_EVF);
    if (e) e->bits &= ARG(1);
    pthread_mutex_unlock(&g_klock);
    RET(e ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static int evf_match(uint32_t bits, uint32_t pat, uint32_t mode) {
    return (mode & EVF_WAITMODE_OR) ? (bits & pat) != 0 : (bits & pat) == pat;
}
static void evf_wait_common(GuestCtx *c, int poll) {
    pthread_mutex_lock(&g_klock);
    KEvf *e = (KEvf *)rt_uid_get((int32_t)ARG(0), UID_EVF);
    uint32_t pat = ARG(1), mode = ARG(2), outp = ARG(3), to = poll ? 0 : ARG(4);
    uint32_t r = 0; uint64_t dl = 0;
    if (!e) r = SCE_KERNEL_ERROR_UNKNOWN_UID;
    else {
        e->waiters++; wk(e->name[0] ? e->name : "evf", (void *)(uintptr_t)ARG(0));
        while (!evf_match(e->bits, pat, mode) && !e->deleted) {
            if (poll) { r = SCE_KERNEL_ERROR_EVF_COND; break; }
            if (kwait(&e->cv, to, c, &dl)) { r = SCE_KERNEL_ERROR_WAIT_TIMEOUT; break; }
        }
        e->waiters--; wk(NULL, NULL);
        if (e->deleted) r = SCE_KERNEL_ERROR_WAIT_DELETE;
        if (outp) W32(c, outp, e->bits);
        if (!r) {
            if (mode & EVF_WAITMODE_CLEAR_ALL) e->bits = 0;
            else if (mode & EVF_WAITMODE_CLEAR_PAT) e->bits &= ~pat;
        }
    }
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void e_Wait(GuestCtx *c) { evf_wait_common(c, 0); }
static void e_Poll(GuestCtx *c) { evf_wait_common(c, 1); }

/* ---------------- mutexes ---------------- */
#define MUTEX_ATTR_RECURSIVE 0x02
static uint32_t mutex_lock(KMutex *m, int32_t count, uint32_t to, GuestCtx *c, int try_only, int lw) {
    KThread *self = kthread_self();
    uint64_t dl = 0;
    if (count < 1) count = 1;
    if (m->owner == self) {
        if (!(m->attr & MUTEX_ATTR_RECURSIVE)) return lw ? SCE_KERNEL_ERROR_LW_MUTEX_RECURSIVE : SCE_KERNEL_ERROR_MUTEX_RECURSIVE;
        m->count += count;
        return 0;
    }
    if (m->owner) wk(m->name[0] ? m->name : "mutex", m->work ? (void *)(uintptr_t)m->work : (void *)m);
    while (m->owner && !m->deleted) {
        if (try_only) return lw ? SCE_KERNEL_ERROR_LW_MUTEX_FAILED_TO_OWN : SCE_KERNEL_ERROR_MUTEX_FAILED_TO_OWN;
        if (kwait(&m->cv, to, c, &dl)) return SCE_KERNEL_ERROR_WAIT_TIMEOUT;
    }
    wk(NULL, NULL);
    if (m->deleted) return SCE_KERNEL_ERROR_WAIT_DELETE;
    m->owner = self; m->count = count;
    return 0;
}
static uint32_t mutex_unlock(KMutex *m, int32_t count, int lw) {
    if (count < 1) count = 1;
    if (m->owner != kthread_self()) return lw ? SCE_KERNEL_ERROR_LW_MUTEX_NOT_OWNED : SCE_KERNEL_ERROR_MUTEX_NOT_OWNED;
    if (m->count < count) return lw ? SCE_KERNEL_ERROR_LW_MUTEX_UNLOCK_UDF : SCE_KERNEL_ERROR_MUTEX_UNLOCK_UDF;
    m->count -= count;
    if (!m->count) { m->owner = NULL; pthread_cond_broadcast(&m->cv); }
    return 0;
}
static void lw_sync(GuestCtx *c, KMutex *m) {
    if (!m->work) return;
    W32(c, m->work + 0, m->owner ? (uint32_t)m->owner->uid : 0);
    W32(c, m->work + 8, (uint32_t)m->count);
}

static void m_Create(GuestCtx *c) {
    KMutex *m = (KMutex *)calloc(1, sizeof *m);
    name_copy(m->name, c, ARG(0));
    m->attr = ARG(1);
    pthread_cond_init(&m->cv, NULL);
    if ((int32_t)ARG(2) > 0) { m->owner = kthread_self(); m->count = (int32_t)ARG(2); }
    RET(rt_uid_alloc(m, UID_MUTEX));
}
static void m_Delete(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KMutex *m = (KMutex *)rt_uid_get((int32_t)ARG(0), UID_MUTEX);
    if (m) { m->deleted = 1; pthread_cond_broadcast(&m->cv); rt_uid_free((int32_t)ARG(0)); }
    pthread_mutex_unlock(&g_klock);
    RET(m ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static void m_Lock(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KMutex *m = (KMutex *)rt_uid_get((int32_t)ARG(0), UID_MUTEX);
    uint32_t r = m ? mutex_lock(m, (int32_t)ARG(1), ARG(2), c, 0, 0) : SCE_KERNEL_ERROR_UNKNOWN_UID;
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void m_TryLock(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KMutex *m = (KMutex *)rt_uid_get((int32_t)ARG(0), UID_MUTEX);
    uint32_t r = m ? mutex_lock(m, (int32_t)ARG(1), 0, c, 1, 0) : SCE_KERNEL_ERROR_UNKNOWN_UID;
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void m_Unlock(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KMutex *m = (KMutex *)rt_uid_get((int32_t)ARG(0), UID_MUTEX);
    uint32_t r = m ? mutex_unlock(m, (int32_t)ARG(1), 0) : SCE_KERNEL_ERROR_UNKNOWN_UID;
    pthread_mutex_unlock(&g_klock);
    RET(r);
}

/* ---------------- condition variables ---------------- */
static uint32_t cond_wait(KCond *cv, uint32_t to, GuestCtx *c, int lw) {
    KMutex *m = cv->mutex;
    if (!m || m->owner != kthread_self()) return lw ? SCE_KERNEL_ERROR_LW_MUTEX_NOT_OWNED : SCE_KERNEL_ERROR_MUTEX_NOT_OWNED;
    int32_t saved = m->count;
    m->owner = NULL; m->count = 0; pthread_cond_broadcast(&m->cv);
    if (lw) lw_sync(c, m);
    uint32_t r = 0; uint64_t dl = 0;
    cv->waiters++; wk(cv->name[0] ? cv->name : "cond", cv->work ? (void *)(uintptr_t)cv->work : (void *)cv);
    while (!cv->tokens && !cv->deleted) if (kwait(&cv->cv, to, c, &dl)) { r = SCE_KERNEL_ERROR_WAIT_TIMEOUT; break; }
    if (cv->tokens && !r) cv->tokens--;
    cv->waiters--; wk(NULL, NULL);
    if (cv->deleted) r = SCE_KERNEL_ERROR_WAIT_DELETE;
    /* re-acquire (no timeout, as on the Vita the mutex re-lock is part of the wait) */
    while (m->owner && !m->deleted) pthread_cond_wait(&m->cv, &g_klock);
    m->owner = kthread_self(); m->count = saved;
    if (lw) lw_sync(c, m);
    return r;
}
static void cond_signal(KCond *cv, int all) {
    if (all) cv->tokens = cv->waiters;
    else if (cv->tokens < cv->waiters) cv->tokens++;
    pthread_cond_broadcast(&cv->cv);
}
static void c_Create(GuestCtx *c) {
    KCond *cv = (KCond *)calloc(1, sizeof *cv);
    name_copy(cv->name, c, ARG(0));
    cv->attr = ARG(1);
    cv->mutex = (KMutex *)rt_uid_get((int32_t)ARG(2), UID_MUTEX);
    pthread_cond_init(&cv->cv, NULL);
    RET(rt_uid_alloc(cv, UID_COND));
}
static void c_Delete(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KCond *cv = (KCond *)rt_uid_get((int32_t)ARG(0), UID_COND);
    if (cv) { cv->deleted = 1; pthread_cond_broadcast(&cv->cv); rt_uid_free((int32_t)ARG(0)); }
    pthread_mutex_unlock(&g_klock);
    RET(cv ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static void c_Wait(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KCond *cv = (KCond *)rt_uid_get((int32_t)ARG(0), UID_COND);
    uint32_t r = cv ? cond_wait(cv, ARG(1), c, 0) : SCE_KERNEL_ERROR_UNKNOWN_UID;
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void c_Signal(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KCond *cv = (KCond *)rt_uid_get((int32_t)ARG(0), UID_COND);
    if (cv) cond_signal(cv, 0);
    pthread_mutex_unlock(&g_klock);
    RET(cv ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static void c_SignalAll(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KCond *cv = (KCond *)rt_uid_get((int32_t)ARG(0), UID_COND);
    if (cv) cond_signal(cv, 1);
    pthread_mutex_unlock(&g_klock);
    RET(cv ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}

/* ---------------- lightweight mutex (SceKernelLwMutexWork, 32 bytes, guest memory) ----------------
 * +0 owner thread uid, +4 waitCount, +8 lockCount, +0xC attr, +0x10 uid  (runtime keeps the truth) */
static KMutex *lwm_get(GuestCtx *c, uint32_t work) {
    if (!work) return NULL;
    return (KMutex *)rt_uid_get((int32_t)R32(c, work + 0x10), UID_LWMUTEX);
}
static void lwm_Create(GuestCtx *c) {
    uint32_t work = ARG(0);
    KMutex *m = (KMutex *)calloc(1, sizeof *m);
    name_copy(m->name, c, ARG(1));
    m->attr = ARG(2); m->work = work;
    pthread_cond_init(&m->cv, NULL);
    if ((int32_t)ARG(3) > 0) { m->owner = kthread_self(); m->count = (int32_t)ARG(3); }
    int32_t uid = rt_uid_alloc(m, UID_LWMUTEX);
    memset(G2H(work), 0, 32);
    W32(c, work + 0xC, m->attr);
    W32(c, work + 0x10, (uint32_t)uid);
    lw_sync(c, m);
    RET(0);
}
static void lwm_Delete(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KMutex *m = lwm_get(c, ARG(0));
    if (m) { m->deleted = 1; pthread_cond_broadcast(&m->cv); rt_uid_free((int32_t)R32(c, ARG(0) + 0x10)); W32(c, ARG(0) + 0x10, 0); }
    pthread_mutex_unlock(&g_klock);
    RET(m ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static void lwm_Lock(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KMutex *m = lwm_get(c, ARG(0));
    uint32_t r = m ? mutex_lock(m, (int32_t)ARG(1), ARG(2), c, 0, 1) : SCE_KERNEL_ERROR_UNKNOWN_UID;
    if (m) lw_sync(c, m);
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void lwm_TryLock(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KMutex *m = lwm_get(c, ARG(0));
    uint32_t r = m ? mutex_lock(m, (int32_t)ARG(1), 0, c, 1, 1) : SCE_KERNEL_ERROR_UNKNOWN_UID;
    if (m) lw_sync(c, m);
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void lwm_Unlock(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KMutex *m = lwm_get(c, ARG(0));
    uint32_t r = m ? mutex_unlock(m, (int32_t)ARG(1), 1) : SCE_KERNEL_ERROR_UNKNOWN_UID;
    if (m) lw_sync(c, m);
    pthread_mutex_unlock(&g_klock);
    RET(r);
}

/* ---------------- lightweight cond (SceKernelLwCondWork, 16 bytes): +0 uid, +4 lwmutex uid ---------------- */
static KCond *lwc_get(GuestCtx *c, uint32_t work) {
    if (!work) return NULL;
    return (KCond *)rt_uid_get((int32_t)R32(c, work), UID_LWCOND);
}
static void lwc_Create(GuestCtx *c) {
    uint32_t work = ARG(0);
    KCond *cv = (KCond *)calloc(1, sizeof *cv);
    name_copy(cv->name, c, ARG(1));
    cv->attr = ARG(2); cv->work = work;
    cv->mutex = lwm_get(c, ARG(3));
    pthread_cond_init(&cv->cv, NULL);
    int32_t uid = rt_uid_alloc(cv, UID_LWCOND);
    memset(G2H(work), 0, 16);
    W32(c, work, (uint32_t)uid);
    W32(c, work + 4, ARG(3) ? R32(c, ARG(3) + 0x10) : 0);
    RET(0);
}
static void lwc_Delete(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KCond *cv = lwc_get(c, ARG(0));
    if (cv) { cv->deleted = 1; pthread_cond_broadcast(&cv->cv); rt_uid_free((int32_t)R32(c, ARG(0))); W32(c, ARG(0), 0); }
    pthread_mutex_unlock(&g_klock);
    RET(cv ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static void lwc_Wait(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KCond *cv = lwc_get(c, ARG(0));
    uint32_t r = cv ? cond_wait(cv, ARG(1), c, 1) : SCE_KERNEL_ERROR_UNKNOWN_UID;
    pthread_mutex_unlock(&g_klock);
    RET(r);
}
static void lwc_Signal(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KCond *cv = lwc_get(c, ARG(0));
    if (cv) cond_signal(cv, 0);
    pthread_mutex_unlock(&g_klock);
    RET(cv ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}
static void lwc_SignalAll(GuestCtx *c) {
    pthread_mutex_lock(&g_klock);
    KCond *cv = lwc_get(c, ARG(0));
    if (cv) cond_signal(cv, 1);
    pthread_mutex_unlock(&g_klock);
    RET(cv ? 0 : SCE_KERNEL_ERROR_UNKNOWN_UID);
}

const RtExport rt_exports_core_sync[] = {
    E(sceKernelCreateSema, s_CreateSema),
    E(sceKernelCreateSema_16XX, s_CreateSema),
    E(sceKernelDeleteSema, s_DeleteSema),
    E(sceKernelSignalSema, s_SignalSema),
    E(sceKernelWaitSema, s_WaitSema),
    E(sceKernelWaitSemaCB, s_WaitSema),
    E(sceKernelPollSema, s_PollSema),
    E(sceKernelCreateEventFlag, e_Create),
    E(sceKernelDeleteEventFlag, e_Delete),
    E(sceKernelSetEventFlag, e_Set),
    E(sceKernelClearEventFlag, e_Clear),
    E(sceKernelWaitEventFlag, e_Wait),
    E(sceKernelWaitEventFlagCB, e_Wait),
    E(sceKernelPollEventFlag, e_Poll),
    E(sceKernelCreateMutex, m_Create),
    E(sceKernelDeleteMutex, m_Delete),
    E(sceKernelCloseMutex, m_Delete),
    E(sceKernelLockMutex, m_Lock),
    E(sceKernelLockMutexCB, m_Lock),
    E(sceKernelTryLockMutex, m_TryLock),
    E(sceKernelUnlockMutex, m_Unlock),
    E(sceKernelCreateCond, c_Create),
    E(sceKernelDeleteCond, c_Delete),
    E(sceKernelWaitCond, c_Wait),
    E(sceKernelWaitCondCB, c_Wait),
    E(sceKernelSignalCond, c_Signal),
    E(sceKernelSignalCondAll, c_SignalAll),
    E(sceKernelCreateLwMutex, lwm_Create),
    E(sceKernelDeleteLwMutex, lwm_Delete),
    E(sceKernelLockLwMutex, lwm_Lock),
    E(sceKernelLockLwMutexCB, lwm_Lock),
    E(sceKernelTryLockLwMutex, lwm_TryLock),
    E(sceKernelUnlockLwMutex, lwm_Unlock),
    E(sceKernelCreateLwCond, lwc_Create),
    E(sceKernelDeleteLwCond, lwc_Delete),
    E(sceKernelWaitLwCond, lwc_Wait),
    E(sceKernelWaitLwCondCB, lwc_Wait),
    E(sceKernelSignalLwCond, lwc_Signal),
    E(sceKernelSignalLwCondAll, lwc_SignalAll),
    { 0, 0, 0 }
};
