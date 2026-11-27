/* vfs.inc.c — read-only access to guest paths for the media modules.
 * Order: host file (via core io_translate) -> entry of Gravite.psarc (the game archive in app0:, path suffix match).
 * The game's own sceMp4 reads files through the system's file layer, which on a real Vita cannot see inside an
 * archive; we resolve the same path ourselves so cutscenes work wherever the files live. */
#include "../core/psarc.h"

bool        io_translate(const char *guest_path, char *host, size_t hostsz);
const char *io_app_root(void);

struct MFile {
    FILE *f;
    Psarc *arc; int entry;
    uint64_t size;
    pthread_mutex_t lock;
};

static Psarc *g_vfs_arc; static int g_vfs_arc_tried; static pthread_mutex_t g_vfs_lock = PTHREAD_MUTEX_INITIALIZER;

static Psarc *vfs_archive(void) {
    pthread_mutex_lock(&g_vfs_lock);
    if (!g_vfs_arc_tried) {
        g_vfs_arc_tried = 1;
        const char *root = io_app_root(); char p[1100];
        const char *env = getenv("GR_PSARC");
        snprintf(p, sizeof p, "%s", env && *env ? env : "");
        if (!p[0]) snprintf(p, sizeof p, "%s/Gravite.psarc", root ? root : ".");
        g_vfs_arc = psarc_open(p);
        MLOGI("media vfs: archive %s -> %s", p, g_vfs_arc ? "ok" : "not available");
    }
    pthread_mutex_unlock(&g_vfs_lock);
    return g_vfs_arc;
}

MFile *mfile_open(const char *guest_path) {
    if (!guest_path || !*guest_path) return NULL;
    char host[1100];
    if (io_translate(guest_path, host, sizeof host)) {
        FILE *fp = fopen(host, "rb");
        if (fp) {
            MFile *m = (MFile *)calloc(1, sizeof *m);
            m->f = fp;
#ifdef _WIN32
            _fseeki64(fp, 0, SEEK_END); m->size = (uint64_t)_ftelli64(fp);
#else
            fseeko(fp, 0, SEEK_END); m->size = (uint64_t)ftello(fp);
#endif
            pthread_mutex_init(&m->lock, NULL);
            return m;
        }
    }
    Psarc *arc = vfs_archive();
    if (arc) {
        const char *p = strchr(guest_path, ':'); p = p ? p + 1 : guest_path;
        while (*p == '/' || *p == '\\') p++;
        /* try the whole remainder, then drop leading components one at a time */
        while (*p) {
            int e = psarc_find(arc, p);
            if (e >= 0) {
                MFile *m = (MFile *)calloc(1, sizeof *m);
                m->arc = arc; m->entry = e; m->size = psarc_size(arc, e);
                pthread_mutex_init(&m->lock, NULL);
                return m;
            }
            const char *s = strpbrk(p, "/\\");
            if (!s) break;
            p = s + 1;
        }
    }
    return NULL;
}
uint64_t mfile_size(MFile *f) { return f ? f->size : 0; }
int64_t mfile_read(MFile *f, uint64_t pos, void *dst, uint64_t len) {
    if (!f) return -1;
    if (pos >= f->size) return 0;
    if (pos + len > f->size) len = f->size - pos;
    if (f->arc) return psarc_read(f->arc, f->entry, pos, dst, len);
    pthread_mutex_lock(&f->lock);
#ifdef _WIN32
    _fseeki64(f->f, (long long)pos, SEEK_SET);
#else
    fseeko(f->f, (off_t)pos, SEEK_SET);
#endif
    size_t n = fread(dst, 1, (size_t)len, f->f);
    pthread_mutex_unlock(&f->lock);
    return (int64_t)n;
}
void mfile_close(MFile *f) {
    if (!f) return;
    if (f->f) fclose(f->f);
    pthread_mutex_destroy(&f->lock);
    free(f);
}

/* Recent access-unit buffers handed out by sceMp4GetNextUnitData (guest address -> size). The game's decoder wrappers
 * never pass the AU size to sceAudiodecDecode (the hardware parses the frame itself); our decoders need it. */
static struct { uint32_t addr, size; } g_au_hist[16384];
static unsigned g_au_pos;
static pthread_mutex_t g_au_lock = PTHREAD_MUTEX_INITIALIZER;
static void au_hist_add(uint32_t addr, uint32_t size) {
    pthread_mutex_lock(&g_au_lock);
    g_au_hist[g_au_pos++ & 16383].addr = addr; g_au_hist[(g_au_pos - 1) & 16383].size = size;
    pthread_mutex_unlock(&g_au_lock);
}
static uint32_t au_hist_find(uint32_t addr) {
    uint32_t r = 0;
    pthread_mutex_lock(&g_au_lock);
    for (unsigned i = 0; i < 16384; i++) { unsigned k = (g_au_pos - 1 - i) & 16383; if (g_au_hist[k].addr == addr) { r = g_au_hist[k].size; break; } }
    pthread_mutex_unlock(&g_au_lock);
    return r;
}

