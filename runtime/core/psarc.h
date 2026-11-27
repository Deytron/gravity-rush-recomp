#ifndef RT_PSARC_H
#define RT_PSARC_H
#include <stdint.h>
#include <stddef.h>
typedef struct Psarc Psarc;
Psarc   *psarc_open(const char *host_path);
void     psarc_close(Psarc *p);
int      psarc_find(Psarc *p, const char *path);          /* entry index or -1 (case-insensitive) */
uint64_t psarc_size(Psarc *p, int entry);
int64_t  psarc_read(Psarc *p, int entry, uint64_t pos, void *dst, uint64_t len);
int      psarc_is_dir(Psarc *p, const char *path);
int      psarc_list(Psarc *p, const char *dir, int index, char *name_out, size_t cap, uint64_t *size_out, int *is_dir);
typedef struct { char name[256]; int is_dir; uint64_t size; } PsarcChild;
int      psarc_children(Psarc *p, const char *dir, PsarcChild **out);   /* malloc'd array, returns count */
#endif
