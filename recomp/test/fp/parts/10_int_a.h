G_INLINE nv_i128 nv_fp_floor_shr(nv_i128 x, int c) {
    nv_i128 d = (nv_i128)1 << c;
    nv_i128 q = x / d;
    return x < 0 && x % d != 0 ? q - 1 : q;
}

G_INLINE uint64_t nv_vadd(int sz, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lu(n, sz, i) + nv_lu(m, sz, i));
    return r;
}

G_INLINE uint64_t nv_vsub(int sz, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lu(n, sz, i) - nv_lu(m, sz, i));
    return r;
}

G_INLINE uint64_t nv_vmul(int sz, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lu(n, sz, i) * nv_lu(m, sz, i));
    return r;
}

G_INLINE uint64_t nv_vmulp(uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < 8; i++) {
        uint8_t a = (uint8_t)nv_lu(n, 0, i), b = (uint8_t)nv_lu(m, 0, i);
        uint8_t p = 0;
        for (int j = 0; j < 8; j++)
            if ((b >> j) & 1) p ^= (uint8_t)(a << j);
        r = nv_set(r, 0, i, p);
    }
    return r;
}

G_INLINE uint64_t nv_vmla(int sz, uint64_t d, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lu(d, sz, i) + nv_lu(n, sz, i) * nv_lu(m, sz, i));
    return r;
}

G_INLINE uint64_t nv_vmls(int sz, uint64_t d, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lu(d, sz, i) - nv_lu(n, sz, i) * nv_lu(m, sz, i));
    return r;
}

G_INLINE uint64_t nv_vhadd(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++) {
        nv_i128 a = u ? (nv_i128)nv_lu(n, sz, i) : (nv_i128)nv_ls(n, sz, i);
        nv_i128 b = u ? (nv_i128)nv_lu(m, sz, i) : (nv_i128)nv_ls(m, sz, i);
        r = nv_set(r, sz, i, (uint64_t)nv_fp_floor_shr(a + b, 1));
    }
    return r;
}

G_INLINE uint64_t nv_vrhadd(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++) {
        nv_i128 a = u ? (nv_i128)nv_lu(n, sz, i) : (nv_i128)nv_ls(n, sz, i);
        nv_i128 b = u ? (nv_i128)nv_lu(m, sz, i) : (nv_i128)nv_ls(m, sz, i);
        r = nv_set(r, sz, i, (uint64_t)nv_fp_floor_shr(a + b + 1, 1));
    }
    return r;
}

G_INLINE uint64_t nv_vhsub(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++) {
        nv_i128 a = u ? (nv_i128)nv_lu(n, sz, i) : (nv_i128)nv_ls(n, sz, i);
        nv_i128 b = u ? (nv_i128)nv_lu(m, sz, i) : (nv_i128)nv_ls(m, sz, i);
        r = nv_set(r, sz, i, (uint64_t)nv_fp_floor_shr(a - b, 1));
    }
    return r;
}

G_INLINE uint64_t nv_vqadd(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); i++) {
        if (u) {
            nv_u128 a = nv_lu(n, sz, i), b = nv_lu(m, sz, i);
            nv_u128 hi = bits == 64 ? (nv_u128)~(uint64_t)0 : (((nv_u128)1 << bits) - 1);
            nv_u128 x = a + b;
            r = nv_set(r, sz, i, (uint64_t)(x > hi ? hi : x));
        } else {
            nv_i128 a = nv_ls(n, sz, i), b = nv_ls(m, sz, i), x = a + b;
            nv_i128 hi = ((nv_i128)1 << (bits - 1)) - 1;
            nv_i128 lo = -((nv_i128)1 << (bits - 1));
            r = nv_set(r, sz, i, (uint64_t)(x > hi ? hi : x < lo ? lo : x));
        }
    }
    return r;
}

G_INLINE uint64_t nv_vqsub(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); i++) {
        if (u) {
            nv_u128 a = nv_lu(n, sz, i), b = nv_lu(m, sz, i);
            r = nv_set(r, sz, i, a < b ? 0 : (uint64_t)(a - b));
        } else {
            nv_i128 a = nv_ls(n, sz, i), b = nv_ls(m, sz, i), x = a - b;
            nv_i128 hi = ((nv_i128)1 << (bits - 1)) - 1;
            nv_i128 lo = -((nv_i128)1 << (bits - 1));
            r = nv_set(r, sz, i, (uint64_t)(x > hi ? hi : x < lo ? lo : x));
        }
    }
    return r;
}

G_INLINE uint64_t nv_vmax(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++) {
        int64_t a = nv_lx(n, sz, u, i), b = nv_lx(m, sz, u, i);
        r = nv_set(r, sz, i, a > b ? nv_lu(n, sz, i) : nv_lu(m, sz, i));
    }
    return r;
}

G_INLINE uint64_t nv_vmin(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++) {
        int64_t a = nv_lx(n, sz, u, i), b = nv_lx(m, sz, u, i);
        r = nv_set(r, sz, i, a < b ? nv_lu(n, sz, i) : nv_lu(m, sz, i));
    }
    return r;
}

G_INLINE uint64_t nv_vabd(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++) {
        int64_t a = nv_lx(n, sz, u, i), b = nv_lx(m, sz, u, i);
        uint64_t d = a >= b ? (uint64_t)(a - b) : (uint64_t)(b - a);
        r = nv_set(r, sz, i, d);
    }
    return r;
}

G_INLINE uint64_t nv_vaba(int sz, int u, uint64_t d, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++) {
        int64_t a = nv_lx(n, sz, u, i), b = nv_lx(m, sz, u, i);
        uint64_t x = a >= b ? (uint64_t)(a - b) : (uint64_t)(b - a);
        r = nv_set(r, sz, i, nv_lu(d, sz, i) + x);
    }
    return r;
}

G_INLINE uint64_t nv_vcgt(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lx(n, sz, u, i) > nv_lx(m, sz, u, i) ? NV_MASK(sz) : 0);
    return r;
}

G_INLINE uint64_t nv_vcge(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lx(n, sz, u, i) >= nv_lx(m, sz, u, i) ? NV_MASK(sz) : 0);
    return r;
}

G_INLINE uint64_t nv_vceq(int sz, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lu(n, sz, i) == nv_lu(m, sz, i) ? NV_MASK(sz) : 0);
    return r;
}

G_INLINE uint64_t nv_vtst(int sz, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, (nv_lu(n, sz, i) & nv_lu(m, sz, i)) != 0 ? NV_MASK(sz) : 0);
    return r;
}

G_INLINE uint64_t nv_fp_shift(int sz, int u, uint64_t val, uint64_t sh, int round, int sat) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); i++) {
        uint8_t sb = (uint8_t)nv_lu(sh, sz, i);
        int c = sb < 128 ? (int)sb : (int)sb - 256;
        uint64_t raw = nv_lu(val, sz, i);
        if (c > 0) {
            if (!sat) {
                r = nv_set(r, sz, i, c >= bits ? 0 : raw << c);
            } else if (u) {
                if (c >= bits) {
                    r = nv_set(r, sz, i, raw ? NV_MASK(sz) : 0);
                } else {
                    nv_u128 x = (nv_u128)raw << c;
                    nv_u128 hi = bits == 64 ? (nv_u128)~(uint64_t)0 : (((nv_u128)1 << bits) - 1);
                    r = nv_set(r, sz, i, (uint64_t)(x > hi ? hi : x));
                }
            } else {
                nv_i128 x = (nv_i128)nv_ls(val, sz, i);
                if (c >= bits) {
                    r = nv_set(r, sz, i, x > 0 ? (((uint64_t)1 << (bits - 1)) - 1) :
                                      x < 0 ? ((uint64_t)1 << (bits - 1)) : 0);
                } else {
                    x *= (nv_i128)1 << c;
                    nv_i128 hi = ((nv_i128)1 << (bits - 1)) - 1;
                    nv_i128 lo = -((nv_i128)1 << (bits - 1));
                    r = nv_set(r, sz, i, (uint64_t)(x > hi ? hi : x < lo ? lo : x));
                }
            }
        } else if (c == 0) {
            r = nv_set(r, sz, i, raw);
        } else {
            int k = -c;
            if (round) {
                if (k > bits) {
                    r = nv_set(r, sz, i, 0);
                } else if (u) {
                    nv_u128 x = raw;
                    x += (nv_u128)1 << (k - 1);
                    r = nv_set(r, sz, i, (uint64_t)(x >> k));
                } else {
                    nv_i128 x = nv_ls(val, sz, i);
                    x += (nv_i128)1 << (k - 1);
                    r = nv_set(r, sz, i, (uint64_t)nv_fp_floor_shr(x, k));
                }
            } else if (k >= bits) {
                r = nv_set(r, sz, i, !u && nv_ls(val, sz, i) < 0 ? NV_MASK(sz) : 0);
            } else if (u) {
                r = nv_set(r, sz, i, raw >> k);
            } else {
                r = nv_set(r, sz, i, (uint64_t)nv_fp_floor_shr(nv_ls(val, sz, i), k));
            }
        }
    }
    return r;
}

G_INLINE uint64_t nv_vshl_r(int sz, int u, uint64_t val, uint64_t sh) {
    return nv_fp_shift(sz, u, val, sh, 0, 0);
}
G_INLINE uint64_t nv_vrshl_r(int sz, int u, uint64_t val, uint64_t sh) {
    return nv_fp_shift(sz, u, val, sh, 1, 0);
}
G_INLINE uint64_t nv_vqshl_r(int sz, int u, uint64_t val, uint64_t sh) {
    return nv_fp_shift(sz, u, val, sh, 0, 1);
}
G_INLINE uint64_t nv_vqrshl_r(int sz, int u, uint64_t val, uint64_t sh) {
    return nv_fp_shift(sz, u, val, sh, 1, 1);
}

G_INLINE uint64_t nv_vpadd(int sz, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    int half = NV_NL(sz) / 2;
    for (int i = 0; i < half; i++) {
        r = nv_set(r, sz, i, nv_lu(n, sz, 2 * i) + nv_lu(n, sz, 2 * i + 1));
        r = nv_set(r, sz, i + half, nv_lu(m, sz, 2 * i) + nv_lu(m, sz, 2 * i + 1));
    }
    return r;
}

G_INLINE uint64_t nv_vpmax(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    int half = NV_NL(sz) / 2;
    for (int i = 0; i < half; i++) {
        int64_t a = nv_lx(n, sz, u, 2 * i), b = nv_lx(n, sz, u, 2 * i + 1);
        int64_t c = nv_lx(m, sz, u, 2 * i), d = nv_lx(m, sz, u, 2 * i + 1);
        r = nv_set(r, sz, i, a > b ? nv_lu(n, sz, 2 * i) : nv_lu(n, sz, 2 * i + 1));
        r = nv_set(r, sz, i + half, c > d ? nv_lu(m, sz, 2 * i) : nv_lu(m, sz, 2 * i + 1));
    }
    return r;
}

G_INLINE uint64_t nv_vpmin(int sz, int u, uint64_t n, uint64_t m) {
    uint64_t r = 0;
    int half = NV_NL(sz) / 2;
    for (int i = 0; i < half; i++) {
        int64_t a = nv_lx(n, sz, u, 2 * i), b = nv_lx(n, sz, u, 2 * i + 1);
        int64_t c = nv_lx(m, sz, u, 2 * i), d = nv_lx(m, sz, u, 2 * i + 1);
        r = nv_set(r, sz, i, a < b ? nv_lu(n, sz, 2 * i) : nv_lu(n, sz, 2 * i + 1));
        r = nv_set(r, sz, i + half, c < d ? nv_lu(m, sz, 2 * i) : nv_lu(m, sz, 2 * i + 1));
    }
    return r;
}

G_INLINE uint64_t nv_fp_qdmulh(int sz, uint64_t n, uint64_t m, int round) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); i++) {
        nv_i128 a = nv_ls(n, sz, i), b = nv_ls(m, sz, i);
        nv_i128 x = 2 * a * b;
        if (round) x += (nv_i128)1 << (bits - 1);
        x = nv_fp_floor_shr(x, bits);
        nv_i128 hi = ((nv_i128)1 << (bits - 1)) - 1;
        nv_i128 lo = -((nv_i128)1 << (bits - 1));
        r = nv_set(r, sz, i, (uint64_t)(x > hi ? hi : x < lo ? lo : x));
    }
    return r;
}

G_INLINE uint64_t nv_vqdmulh(int sz, uint64_t n, uint64_t m) {
    return nv_fp_qdmulh(sz, n, m, 0);
}
G_INLINE uint64_t nv_vqrdmulh(int sz, uint64_t n, uint64_t m) {
    return nv_fp_qdmulh(sz, n, m, 1);
}

G_INLINE uint64_t nv_vabs(int sz, uint64_t n) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++) {
        uint64_t x = nv_lu(n, sz, i);
        r = nv_set(r, sz, i, nv_ls(n, sz, i) < 0 ? (uint64_t)0 - x : x);
    }
    return r;
}

G_INLINE uint64_t nv_vneg(int sz, uint64_t n) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, (uint64_t)0 - nv_lu(n, sz, i));
    return r;
}

G_INLINE uint64_t nv_vqabs(int sz, uint64_t n) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); i++) {
        int64_t x = nv_ls(n, sz, i);
        int64_t lo = -((int64_t)1 << (bits - 1));
        r = nv_set(r, sz, i, x == lo ? -lo - 1 : x < 0 ? -x : x);
    }
    return r;
}

G_INLINE uint64_t nv_vqneg(int sz, uint64_t n) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); i++) {
        int64_t x = nv_ls(n, sz, i);
        int64_t lo = -((int64_t)1 << (bits - 1));
        r = nv_set(r, sz, i, x == lo ? -lo - 1 : -x);
    }
    return r;
}

G_INLINE uint64_t nv_vcls(int sz, uint64_t n) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); i++) {
        uint64_t x = nv_lu(n, sz, i);
        int sign = (int)((x >> (bits - 1)) & 1), count = 0;
        for (int b = bits - 2; b >= 0; b--) {
            if ((int)((x >> b) & 1) != sign) break;
            count++;
        }
        r = nv_set(r, sz, i, count);
    }
    return r;
}

G_INLINE uint64_t nv_vclz(int sz, uint64_t n) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); i++) {
        uint64_t x = nv_lu(n, sz, i);
        int count = 0;
        for (int b = bits - 1; b >= 0; b--) {
            if ((x >> b) & 1) break;
            count++;
        }
        r = nv_set(r, sz, i, count);
    }
    return r;
}

G_INLINE uint64_t nv_vcnt(uint64_t n) {
    uint64_t r = 0;
    for (int i = 0; i < 8; i++) {
        uint8_t x = (uint8_t)nv_lu(n, 0, i);
        int count = 0;
        for (int b = 0; b < 8; b++) count += (x >> b) & 1;
        r = nv_set(r, 0, i, count);
    }
    return r;
}

G_INLINE uint64_t nv_vcgt0(int sz, uint64_t n) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_ls(n, sz, i) > 0 ? NV_MASK(sz) : 0);
    return r;
}
G_INLINE uint64_t nv_vcge0(int sz, uint64_t n) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_ls(n, sz, i) >= 0 ? NV_MASK(sz) : 0);
    return r;
}
G_INLINE uint64_t nv_vceq0(int sz, uint64_t n) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_lu(n, sz, i) == 0 ? NV_MASK(sz) : 0);
    return r;
}
G_INLINE uint64_t nv_vcle0(int sz, uint64_t n) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_ls(n, sz, i) <= 0 ? NV_MASK(sz) : 0);
    return r;
}
G_INLINE uint64_t nv_vclt0(int sz, uint64_t n) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); i++)
        r = nv_set(r, sz, i, nv_ls(n, sz, i) < 0 ? NV_MASK(sz) : 0);
    return r;
}

G_INLINE uint64_t nv_vrev(int sz, int grp, uint64_t n) {
    uint64_t r = 0;
    int lanes = NV_NL(sz);
    int group_lanes = (1 << grp) / (NV_ESZ(sz) / 8);
    for (int i = 0; i < lanes; i++) {
        int base = (i / group_lanes) * group_lanes;
        int within = i % group_lanes;
        r = nv_set(r, sz, i, nv_lu(n, sz, base + group_lanes - 1 - within));
    }
    return r;
}

G_INLINE uint64_t nv_vpaddl(int sz, int u, uint64_t n) {
    uint64_t r = 0;
    int outsz = sz + 1;
    int outlanes = NV_NL(sz) / 2;
    for (int i = 0; i < outlanes; i++) {
        nv_i128 a = u ? (nv_i128)nv_lu(n, sz, 2 * i) : (nv_i128)nv_ls(n, sz, 2 * i);
        nv_i128 b = u ? (nv_i128)nv_lu(n, sz, 2 * i + 1) : (nv_i128)nv_ls(n, sz, 2 * i + 1);
        r = nv_set(r, outsz, i, (uint64_t)(a + b));
    }
    return r;
}

G_INLINE uint64_t nv_vpadal(int sz, int u, uint64_t d, uint64_t n) {
    uint64_t r = 0;
    int outsz = sz + 1;
    int outlanes = NV_NL(sz) / 2;
    for (int i = 0; i < outlanes; i++) {
        nv_i128 a = u ? (nv_i128)nv_lu(n, sz, 2 * i) : (nv_i128)nv_ls(n, sz, 2 * i);
        nv_i128 b = u ? (nv_i128)nv_lu(n, sz, 2 * i + 1) : (nv_i128)nv_ls(n, sz, 2 * i + 1);
        r = nv_set(r, outsz, i, nv_lu(d, outsz, i) + (uint64_t)(a + b));
    }
    return r;
}
