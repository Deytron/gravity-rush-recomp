#ifndef RT_INFLATE_H
#define RT_INFLATE_H
#include <stdint.h>
#include <stddef.h>
/* 0 on success; *outlen = bytes produced */
int inflate_raw(const uint8_t *in, size_t inlen, uint8_t *out, size_t outcap, size_t *outlen);
int inflate_zlib(const uint8_t *in, size_t inlen, uint8_t *out, size_t outcap, size_t *outlen);
#endif
