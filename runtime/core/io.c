/* io.c — guest path translation + SceIofilemgr on host files.
 *   app0:        -> <app_root>/            (decrypted game dir: eboot.bin, Gravite.psarc, sce_sys)
 *   savedata0:   -> <data_root>/save/
 *   ux0:, uma0:, cache0:, host0:, tm0:, addcont0:, photo0: -> <data_root>/<dev>/
 *   "/app0/..."-style (fios) and device-less paths -> app0
 */
#include "rt.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <time.h>
#ifdef _WIN32
#  include <direct.h>
#  include <io.h>
#  define mkdir_host(p) _mkdir(p)
#else
#  include <unistd.h>
#  define mkdir_host(p) mkdir((p), 0777)
#endif

static char g_app_root[1024], g_data_root[1024];
const char *io_app_root(void) { return g_app_root; }
const char *io_data_root(void) { return g_data_root; }

static void mkdirs(const char *path) {
    char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') { char ch = *p; *p = 0; mkdir_host(tmp); *p = ch; }
    }
    mkdir_host(tmp);
}

void io_init(const char *app_root, const char *data_root) {
    snprintf(g_app_root, sizeof g_app_root, "%s", app_root);
    snprintf(g_data_root, sizeof g_data_root, "%s", data_root);
    char p[1100];
    snprintf(p, sizeof p, "%s/save", g_data_root); mkdirs(p);
    snprintf(p, sizeof p, "%s/ux0/data", g_data_root); mkdirs(p);
    RT_LOGI("io: app0 = %s ; data = %s", g_app_root, g_data_root);
}

bool io_translate(const char *g, char *host, size_t cap) {
    if (!g) return false;
    const char *colon = strchr(g, ':');
    const char *slash = strchr(g, '/');
    char dev[32] = "app0"; const char *rest = g;
    if (colon && (!slash || colon < slash) && colon - g < (int)sizeof dev) {
        memcpy(dev, g, (size_t)(colon - g)); dev[colon - g] = 0;
        rest = colon + 1;
    } else if (g[0] == '/') {
        /* "/app0/x" or "/savedata0/x" (fios style) */
        const char *s2 = strchr(g + 1, '/');
        size_t dl = s2 ? (size_t)(s2 - g - 1) : strlen(g + 1);
        if (dl && dl < sizeof dev) {
            char d[32]; memcpy(d, g + 1, dl); d[dl] = 0;
            if (!strcmp(d, "app0") || !strcmp(d, "savedata0") || !strcmp(d, "ux0") || !strcmp(d, "addcont0") || !strcmp(d, "cache0")) {
                snprintf(dev, sizeof dev, "%s", d); rest = s2 ? s2 : "";
            }
        }
    }
    while (*rest == '/' || *rest == '\\') rest++;
    if (!strcmp(dev, "app0")) snprintf(host, cap, "%s/%s", g_app_root, rest);
    else if (!strcmp(dev, "savedata0")) snprintf(host, cap, "%s/save/%s", g_data_root, rest);
    else snprintf(host, cap, "%s/%s/%s", g_data_root, dev, rest);
    /* strip trailing slash (stat on Windows dislikes it) */
    size_t L = strlen(host);
    while (L > 1 && (host[L - 1] == '/' || host[L - 1] == '\\')) host[--L] = 0;
    return true;
}

/* ---------------- fd table ---------------- */
typedef struct { FILE *f; DIR *d; char path[512]; char host[1024]; } IoFd;
#define NFD 256
static IoFd g_fds[NFD];
static pthread_mutex_t g_fd_lock = PTHREAD_MUTEX_INITIALIZER;
#define FD_BASE 0x100
static IoFd *fd_get(int32_t fd) { int i = fd - FD_BASE; return (i >= 0 && i < NFD && (g_fds[i].f || g_fds[i].d)) ? &g_fds[i] : NULL; }
static int32_t fd_alloc(void) {
    pthread_mutex_lock(&g_fd_lock);
    for (int i = 0; i < NFD; i++) if (!g_fds[i].f && !g_fds[i].d) { g_fds[i].f = (FILE *)1; pthread_mutex_unlock(&g_fd_lock); return FD_BASE + i; }
    pthread_mutex_unlock(&g_fd_lock);
    return -1;
}

static uint32_t errno_to_sce(int e) {
    switch (e) {
    case ENOENT: return SCE_ERROR_ERRNO_ENOENT;
    case EACCES: return SCE_ERROR_ERRNO_EACCES;
    case EEXIST: return SCE_ERROR_ERRNO_EEXIST;
    case ENOTDIR: return SCE_ERROR_ERRNO_ENOTDIR;
    case EMFILE: return SCE_ERROR_ERRNO_EMFILE;
    default: return SCE_ERROR_ERRNO_EINVAL;
    }
}

#define SCE_O_RDONLY 0x0001
#define SCE_O_WRONLY 0x0002
#define SCE_O_RDWR   0x0003
#define SCE_O_APPEND 0x0100
#define SCE_O_CREAT  0x0200
#define SCE_O_TRUNC  0x0400
#define SCE_O_EXCL   0x0800

static void io_Open(GuestCtx *c) {
    const char *path = G2HS(ARG(0));
    uint32_t flags = ARG(1);
    char host[1024];
    if (!io_translate(path, host, sizeof host)) { RET(SCE_ERROR_ERRNO_ENOENT); return; }
    struct stat st;
    int exists = stat(host, &st) == 0;
    if ((flags & SCE_O_EXCL) && (flags & SCE_O_CREAT) && exists) { RET(SCE_ERROR_ERRNO_EEXIST); return; }
    const char *mode;
    if ((flags & 3) == SCE_O_RDONLY) mode = "rb";
    else if (flags & SCE_O_APPEND) mode = (flags & 1) ? "a+b" : "ab";
    else if (flags & SCE_O_TRUNC) mode = (flags & 1) ? "w+b" : "wb";
    else if (exists) mode = "r+b";
    else if (flags & SCE_O_CREAT) mode = "w+b";
    else mode = "r+b";
    if ((flags & 3) != SCE_O_RDONLY) { char dir[1024]; snprintf(dir, sizeof dir, "%s", host); char *s = strrchr(dir, '/'); if (s) { *s = 0; mkdirs(dir); } }
    FILE *f = fopen(host, mode);
    if (!f) { RT_LOGI("sceIoOpen(%s, %x) -> %s FAILED", path, flags, host); RET(errno_to_sce(errno)); return; }
    int32_t fd = fd_alloc();
    if (fd < 0) { fclose(f); RET(SCE_ERROR_ERRNO_EMFILE); return; }
    IoFd *e = &g_fds[fd - FD_BASE];
    e->f = f; e->d = NULL;
    snprintf(e->path, sizeof e->path, "%s", path); snprintf(e->host, sizeof e->host, "%s", host);
    RT_LOGI("sceIoOpen(%s, %x) -> fd %x", path, flags, fd);
    RET(fd);
}
static void io_Close(GuestCtx *c) {
    IoFd *e = fd_get((int32_t)ARG(0));
    if (!e || !e->f) { RET(SCE_ERROR_ERRNO_EBADF); return; }
    fclose(e->f); e->f = NULL;
    RET(0);
}
static void io_Read(GuestCtx *c) {
    IoFd *e = fd_get((int32_t)ARG(0));
    if (!e || !e->f) { RET(SCE_ERROR_ERRNO_EBADF); return; }
    RET(fread(G2H(ARG(1)), 1, ARG(2), e->f));
}
static void io_Write(GuestCtx *c) {
    int32_t fd = (int32_t)ARG(0);
    if (fd == 1 || fd == 2) { rt_log(RT_LOG_INFO, "[game fd%d] %.*s", fd, (int)ARG(2), (const char *)G2H(ARG(1))); RET(ARG(2)); return; }
    IoFd *e = fd_get(fd);
    if (!e || !e->f) { RET(SCE_ERROR_ERRNO_EBADF); return; }
    size_t n = fwrite(G2H(ARG(1)), 1, ARG(2), e->f);
    fflush(e->f);
    RET(n);
}
static int64_t do_seek(FILE *f, int64_t off, int whence) {
#ifdef _WIN32
    if (_fseeki64(f, off, whence)) return -1;
    return _ftelli64(f);
#else
    if (fseeko(f, (off_t)off, whence)) return -1;
    return (int64_t)ftello(f);
#endif
}
static void io_Lseek(GuestCtx *c) {
    /* SceOff sceIoLseek(SceUID fd, SceOff offset, int whence): fd r0, offset r2:r3, whence stack */
    IoFd *e = fd_get((int32_t)ARG(0));
    if (!e || !e->f) { RET64((int64_t)(int32_t)SCE_ERROR_ERRNO_EBADF); return; }
    int64_t r = do_seek(e->f, (int64_t)ARG64(2), (int)ARG(4));
    RET64(r < 0 ? (int64_t)(int32_t)SCE_ERROR_ERRNO_EINVAL : r);
}
static void io_Lseek32(GuestCtx *c) {
    IoFd *e = fd_get((int32_t)ARG(0));
    if (!e || !e->f) { RET(SCE_ERROR_ERRNO_EBADF); return; }
    int64_t r = do_seek(e->f, (int32_t)ARG(1), (int)ARG(2));
    RET(r < 0 ? SCE_ERROR_ERRNO_EINVAL : (uint32_t)r);
}
static void io_Mkdir(GuestCtx *c) {
    char host[1024];
    io_translate(G2HS(ARG(0)), host, sizeof host);
    struct stat st;
    if (stat(host, &st) == 0) { RET(SCE_ERROR_ERRNO_EEXIST); return; }
    mkdirs(host);
    RT_LOGI("sceIoMkdir(%s)", G2HS(ARG(0)));
    RET(0);
}
static void io_Remove(GuestCtx *c) {
    char host[1024]; io_translate(G2HS(ARG(0)), host, sizeof host);
    RET(remove(host) == 0 ? 0 : errno_to_sce(errno));
}
static void io_Rename(GuestCtx *c) {
    char a[1024], b[1024]; io_translate(G2HS(ARG(0)), a, sizeof a); io_translate(G2HS(ARG(1)), b, sizeof b);
    remove(b);
    RET(rename(a, b) == 0 ? 0 : errno_to_sce(errno));
}

/* SceDateTime: u16 year, month, day, hour, minute, second; u32 microsecond (16 bytes) */
static void put_datetime(GuestCtx *c, uint32_t p, time_t t) {
    struct tm tmv;
#ifdef _WIN32
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    W16(c, p, tmv.tm_year + 1900); W16(c, p + 2, tmv.tm_mon + 1); W16(c, p + 4, tmv.tm_mday);
    W16(c, p + 6, tmv.tm_hour); W16(c, p + 8, tmv.tm_min); W16(c, p + 10, tmv.tm_sec); W32(c, p + 12, 0);
}
/* SceIoStat (0x58): st_mode u32, st_attr u32, st_size s64 @8, ctime @0x10, atime @0x20, mtime @0x30, private[6] @0x40 */
static void put_stat(GuestCtx *c, uint32_t p, const struct stat *st) {
    memset(G2H(p), 0, 0x58);
    int dir = S_ISDIR(st->st_mode);
    W32(c, p, (dir ? 0x1000 : 0x2000) | 0x1FF);
    W32(c, p + 4, dir ? 0x10 : 0x20);
    W64(c, p + 8, (uint64_t)st->st_size);
    put_datetime(c, p + 0x10, st->st_ctime);
    put_datetime(c, p + 0x20, st->st_atime);
    put_datetime(c, p + 0x30, st->st_mtime);
}
static void io_Getstat(GuestCtx *c) {
    char host[1024]; io_translate(G2HS(ARG(0)), host, sizeof host);
    struct stat st;
    if (stat(host, &st) != 0) { RT_LOGI("sceIoGetstat(%s) -> ENOENT", G2HS(ARG(0))); RET(SCE_ERROR_ERRNO_ENOENT); return; }
    put_stat(c, ARG(1), &st);
    RET(0);
}
static void io_Dopen(GuestCtx *c) {
    char host[1024]; io_translate(G2HS(ARG(0)), host, sizeof host);
    DIR *d = opendir(host);
    RT_LOGI("sceIoDopen(%s) -> %s", G2HS(ARG(0)), d ? "ok" : "FAILED");
    if (!d) { RET(SCE_ERROR_ERRNO_ENOENT); return; }
    int32_t fd = fd_alloc();
    if (fd < 0) { closedir(d); RET(SCE_ERROR_ERRNO_EMFILE); return; }
    IoFd *e = &g_fds[fd - FD_BASE];
    e->f = NULL; e->d = d; snprintf(e->host, sizeof e->host, "%s", host);
    RET(fd);
}
static void io_Dread(GuestCtx *c) {
    /* SceIoDirent: SceIoStat d_stat (0x58), char d_name[256] @0x58, void *d_private @0x158, int dummy */
    IoFd *e = fd_get((int32_t)ARG(0));
    if (!e || !e->d) { RET(SCE_ERROR_ERRNO_EBADF); return; }
    struct dirent *de;
    while ((de = readdir(e->d)) && (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))) {}
    if (!de) { RET(0); return; }
    char full[1400]; snprintf(full, sizeof full, "%s/%s", e->host, de->d_name);
    struct stat st; memset(&st, 0, sizeof st); stat(full, &st);
    uint32_t p = ARG(1);
    put_stat(c, p, &st);
    snprintf((char *)G2H(p + 0x58), 256, "%s", de->d_name);
    RET(1);
}
static void io_Dclose(GuestCtx *c) {
    IoFd *e = fd_get((int32_t)ARG(0));
    if (!e || !e->d) { RET(SCE_ERROR_ERRNO_EBADF); return; }
    closedir(e->d); e->d = NULL;
    RET(0);
}

const RtExport rt_exports_core_io[] = {
    E(sceIoOpen, io_Open), E(sceIoClose, io_Close), E(sceIoRead, io_Read), E(sceIoWrite, io_Write),
    E(sceIoLseek, io_Lseek), E(sceIoLseek32, io_Lseek32), E(sceIoMkdir, io_Mkdir), E(sceIoRemove, io_Remove),
    E(sceIoRename, io_Rename), E(sceIoGetstat, io_Getstat), E(sceIoDopen, io_Dopen), E(sceIoDread, io_Dread),
    E(sceIoDclose, io_Dclose),
    { 0, 0, 0 }
};
