/* Stubs of the core/platform services used by media+input, for the standalone harness. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include <pthread.h>
#include "../../core/rt_export.h"
#include "../../platform.h"

void rt_log(int level, const char *fmt, ...) {
    static const char *lv[] = { "D", "I", "W", "E" };
    if (level < 1 && !getenv("TEST_VERBOSE")) return;
    va_list ap; va_start(ap, fmt); fprintf(stderr, "[%s] ", lv[level & 3]); vfprintf(stderr, fmt, ap); fputc('\n', stderr); va_end(ap);
}
void rt_fatal(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); exit(2); }
uint64_t rt_time_us(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000; }

const char *io_app_root(void) { const char *e = getenv("GR_APP_ROOT"); return e ? e : "ux0/app/PCSA00011"; }
bool io_translate(const char *g, char *host, size_t cap) {
    const char *c = strchr(g, ':'); const char *rest = c ? c + 1 : g; while (*rest == '/') rest++;
    snprintf(host, cap, "%s/%s", io_app_root(), rest); return true;
}

/* audio device: a thread pulling 48 kHz stereo in real time and writing a WAV file (TEST_WAV) */
static PlatAudioCb g_cb; static void *g_user; static FILE *g_wav; static uint32_t g_wav_bytes;
static void *audio_thread(void *a) {
    (void)a; int16_t buf[480 * 2];
    for (;;) {
        struct timespec ts = { 0, 10 * 1000000L }; nanosleep(&ts, NULL);
        g_cb(g_user, buf, 480);
        if (g_wav) { fwrite(buf, 4, 480, g_wav); g_wav_bytes += 480 * 4; }
    }
    return NULL;
}
int plat_audio_open(int rate, int channels, PlatAudioCb cb, void *user) {
    (void)rate; (void)channels; g_cb = cb; g_user = user;
    const char *w = getenv("TEST_WAV"); if (w) { g_wav = fopen(w, "wb"); uint8_t hdr[44] = {0}; fwrite(hdr, 1, 44, g_wav); }
    pthread_t t; pthread_create(&t, NULL, audio_thread, NULL); pthread_detach(t); return 0;
}
void plat_audio_close(void) {
    if (!g_wav) return;
    uint8_t h[44]; memcpy(h, "RIFF", 4); uint32_t v = 36 + g_wav_bytes; memcpy(h + 4, &v, 4); memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4); uint16_t s = 1; memcpy(h + 20, &s, 2); s = 2; memcpy(h + 22, &s, 2);
    v = 48000; memcpy(h + 24, &v, 4); v = 48000 * 4; memcpy(h + 28, &v, 4); s = 4; memcpy(h + 32, &s, 2); s = 16; memcpy(h + 34, &s, 2);
    memcpy(h + 36, "data", 4); memcpy(h + 40, &g_wav_bytes, 4); fseek(g_wav, 0, SEEK_SET); fwrite(h, 1, 44, g_wav); fclose(g_wav); g_wav = NULL;
}

PlatInput g_test_input;
void plat_get_input(PlatInput *out) { *out = g_test_input; }
