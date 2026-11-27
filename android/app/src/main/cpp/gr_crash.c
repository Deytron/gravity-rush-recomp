#define _GNU_SOURCE
#include "gr_crash.h"
#include "gr_log.h"

#include <android/log.h>
#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <unwind.h>

#define GR_CRASH_TAG "GravityPortCrash"
#define GR_ALTSTACK_SIZE (64 * 1024)
#define GR_MAX_FRAMES 48

static uint8_t g_alt_stack[GR_ALTSTACK_SIZE];
static volatile sig_atomic_t g_crashing = 0;

static const int g_crash_signals[] = {
    SIGSEGV,
    SIGBUS,
    SIGILL,
    SIGABRT,
    SIGFPE,
};

static const char *sig_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS:  return "SIGBUS";
    case SIGILL:  return "SIGILL";
    case SIGABRT: return "SIGABRT";
    case SIGFPE:  return "SIGFPE";
    default:      return "UNKNOWN";
    }
}

typedef struct CrashBuf {
    char data[4096];
    size_t len;
} CrashBuf;

static void cb_append(CrashBuf *b, const char *s) {
    if (!s) return;
    while (*s && b->len + 1 < sizeof(b->data)) {
        b->data[b->len++] = *s++;
    }
    b->data[b->len] = '\0';
}

static void cb_append_char(CrashBuf *b, char c) {
    if (b->len + 1 < sizeof(b->data)) {
        b->data[b->len++] = c;
        b->data[b->len] = '\0';
    }
}

static void cb_append_u64_dec(CrashBuf *b, uint64_t v) {
    char tmp[24];
    int n = 0;
    if (v == 0) {
        cb_append_char(b, '0');
        return;
    }
    while (v > 0 && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0) {
        cb_append_char(b, tmp[--n]);
    }
}

static void cb_append_i64_dec(CrashBuf *b, int64_t v) {
    if (v < 0) {
        cb_append_char(b, '-');
        cb_append_u64_dec(b, (uint64_t)(-(v + 1)) + 1ULL);
    } else {
        cb_append_u64_dec(b, (uint64_t)v);
    }
}

static void cb_append_hex(CrashBuf *b, uintptr_t v, int width) {
    static const char hex[] = "0123456789abcdef";
    cb_append(b, "0x");
    char tmp[2 * sizeof(uintptr_t)];
    int n = 0;
    do {
        tmp[n++] = hex[v & 0xf];
        v >>= 4;
    } while (v > 0 && n < (int)sizeof(tmp));
    while (n < width && n < (int)sizeof(tmp)) {
        tmp[n++] = '0';
    }
    while (n > 0) {
        cb_append_char(b, tmp[--n]);
    }
}

static void emit_raw_line(const char *line) {
    __android_log_write(ANDROID_LOG_FATAL, GR_CRASH_TAG, line);
    int fd = gr_log_get_fd();
    if (fd >= 0) {
        size_t len = strlen(line);
        size_t off = 0;
        while (off < len) {
            ssize_t w = write(fd, line + off, len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        const char nl = '\n';
        (void)write(fd, &nl, 1);
    }
}

typedef struct UnwindState {
    uintptr_t pcs[GR_MAX_FRAMES];
    int count;
} UnwindState;

static _Unwind_Reason_Code unwind_cb(struct _Unwind_Context *ctx, void *arg) {
    UnwindState *st = (UnwindState *)arg;
    uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc != 0) {
        if (st->count > 0 && st->pcs[st->count - 1] == pc) {
            return _URC_END_OF_STACK;
        }
        st->pcs[st->count++] = pc;
        if (st->count >= GR_MAX_FRAMES) {
            return _URC_END_OF_STACK;
        }
    }
    return _URC_NO_REASON;
}

static void crash_signal_handler(int sig, siginfo_t *info, void *ucontext) {
    (void)ucontext;

    if (g_crashing) {
        signal(sig, SIG_DFL);
        raise(sig);
        return;
    }
    g_crashing = 1;

    char tname[32] = {0};
    prctl(PR_GET_NAME, tname, 0, 0, 0);

    CrashBuf hdr;
    hdr.len = 0;
    hdr.data[0] = '\0';
    cb_append(&hdr, "=== FATAL NATIVE CRASH ===");
    emit_raw_line(hdr.data);

    hdr.len = 0;
    hdr.data[0] = '\0';
    cb_append(&hdr, "signal=");
    cb_append(&hdr, sig_name(sig));
    cb_append(&hdr, "(");
    cb_append_i64_dec(&hdr, sig);
    cb_append(&hdr, ") si_code=");
    cb_append_i64_dec(&hdr, info ? info->si_code : 0);
    cb_append(&hdr, " fault_addr=");
    cb_append_hex(&hdr, info ? (uintptr_t)info->si_addr : 0, (int)(sizeof(uintptr_t) * 2));
    cb_append(&hdr, " pid=");
    cb_append_i64_dec(&hdr, (int64_t)getpid());
    cb_append(&hdr, " tid=");
    cb_append_i64_dec(&hdr, (int64_t)gettid());
    if (tname[0]) {
        cb_append(&hdr, " thread=");
        cb_append(&hdr, tname);
    }
    emit_raw_line(hdr.data);

    UnwindState st;
    st.count = 0;
    _Unwind_Backtrace(unwind_cb, &st);

    emit_raw_line("backtrace:");
    for (int i = 0; i < st.count; i++) {
        uintptr_t pc = st.pcs[i];
        Dl_info dl;
        memset(&dl, 0, sizeof(dl));
        int ok = dladdr((void *)pc, &dl);

        CrashBuf line;
        line.len = 0;
        line.data[0] = '\0';
        cb_append(&line, "  #");
        if (i < 10) cb_append_char(&line, '0');
        cb_append_i64_dec(&line, i);
        cb_append(&line, " pc ");
        if (ok && dl.dli_fbase) {
            cb_append_hex(&line, pc - (uintptr_t)dl.dli_fbase, (int)(sizeof(uintptr_t) * 2));
        } else {
            cb_append_hex(&line, pc, (int)(sizeof(uintptr_t) * 2));
        }
        cb_append(&line, "  ");
        cb_append(&line, (ok && dl.dli_fname) ? dl.dli_fname : "<unknown>");
        if (ok && dl.dli_sname) {
            cb_append(&line, " (");
            cb_append(&line, dl.dli_sname);
            if (dl.dli_saddr && pc >= (uintptr_t)dl.dli_saddr) {
                cb_append(&line, "+");
                cb_append_hex(&line, pc - (uintptr_t)dl.dli_saddr, 0);
            }
            cb_append(&line, ")");
        }
        emit_raw_line(line.data);
    }

    int fd = gr_log_get_fd();
    if (fd >= 0) {
        fsync(fd);
    }

    /* Restore default handler and re-raise so Android debuggerd writes tombstone. */
    signal(sig, SIG_DFL);
    raise(sig);
}

void gr_crash_install(void) {
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = g_alt_stack;
    ss.ss_size = sizeof(g_alt_stack);
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) != 0) {
        gr_log(GR_LOG_WARN, "sigaltstack failed");
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;

    for (size_t i = 0; i < sizeof(g_crash_signals) / sizeof(g_crash_signals[0]); i++) {
        if (sigaction(g_crash_signals[i], &sa, NULL) != 0) {
            gr_log(GR_LOG_WARN, "sigaction failed for signal %d", g_crash_signals[i]);
        }
    }
    gr_log(GR_LOG_INFO, "Native crash signal handlers installed (SIGSEGV/SIGBUS/SIGILL/SIGABRT/SIGFPE)");
}
