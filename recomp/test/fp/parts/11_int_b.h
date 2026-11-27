G_INLINE nv_i128 nv_fp_asr(nv_i128 x, int sh) {
    if (sh == 0) return x;
    if (x >= 0) return x >> sh;
    return -(((-x) + (((nv_i128)1 << sh) - 1)) >> sh);
}
G_INLINE nv_i128 nv_fp_ssat128(nv_i128 x, int bits) {
    nv_i128 hi = ((nv_i128)1 << (bits - 1)) - 1;
    nv_i128 lo = -((nv_i128)1 << (bits - 1));
    return x > hi ? hi : x < lo ? lo : x;
}
G_INLINE nv_u128 nv_fp_usat128(nv_i128 x, int bits) {
    nv_u128 hi = ((nv_u128)1 << bits) - 1;
    return x < 0 ? 0 : (nv_u128)x > hi ? hi : (nv_u128)x;
}
G_INLINE nv_u128 nv_fp_usatu(nv_u128 x, int bits) {
    nv_u128 hi = ((nv_u128)1 << bits) - 1;
    return x > hi ? hi : x;
}
G_INLINE uint64_t nv_fp_asr_lane(uint64_t x, int sz, int sh) {
    return (uint64_t)nv_fp_asr((nv_i128)nv_ls(x, sz, 0), sh) & NV_MASK(sz);
}
G_INLINE nv_i128 nv_fp_wide_lane(uint64_t x, int sz, int u, int i) {
    return u ? (nv_i128)nv_lu(x, sz, i) : (nv_i128)nv_ls(x, sz, i);
}
G_INLINE uint64_t nv_fp_sat_lane(nv_i128 x, int bits, int u) {
    if (u) return (uint64_t)nv_fp_usat128(x, bits);
    return (uint64_t)nv_fp_ssat128(x, bits);
}
G_INLINE nv_i128 nv_fp_shift_round_s(nv_i128 x, int sh) {
    return nv_fp_asr(x + ((nv_i128)1 << (sh - 1)), sh);
}
G_INLINE nv_u128 nv_fp_shift_round_u(nv_u128 x, int sh) {
    return (x + ((nv_u128)1 << (sh - 1))) >> sh;
}

G_INLINE uint64_t nv_vshr(int sz, int u, uint64_t n, int sh) {
    uint64_t r = 0;
    int e = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); ++i) {
        uint64_t x;
        if (u) x = (uint64_t)((nv_u128)nv_lu(n, sz, i) >> sh);
        else x = (uint64_t)nv_fp_asr((nv_i128)nv_ls(n, sz, i), sh);
        r = nv_set(r, sz, i, x);
    }
    (void)e;
    return r;
}
G_INLINE uint64_t nv_vsra(int sz, int u, uint64_t d, uint64_t n, int sh) {
    uint64_t r = 0, mask = NV_MASK(sz);
    for (int i = 0; i < NV_NL(sz); ++i) {
        uint64_t x;
        if (u) x = (uint64_t)((nv_u128)nv_lu(n, sz, i) >> sh);
        else x = (uint64_t)nv_fp_asr((nv_i128)nv_ls(n, sz, i), sh);
        r = nv_set(r, sz, i, (nv_lu(d, sz, i) + x) & mask);
    }
    return r;
}
G_INLINE uint64_t nv_vrshr(int sz, int u, uint64_t n, int sh) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); ++i) {
        uint64_t x;
        if (u) x = (uint64_t)nv_fp_shift_round_u((nv_u128)nv_lu(n, sz, i), sh);
        else x = (uint64_t)nv_fp_shift_round_s((nv_i128)nv_ls(n, sz, i), sh);
        r = nv_set(r, sz, i, x);
    }
    return r;
}
G_INLINE uint64_t nv_vrsra(int sz, int u, uint64_t d, uint64_t n, int sh) {
    uint64_t r = 0, mask = NV_MASK(sz);
    for (int i = 0; i < NV_NL(sz); ++i) {
        uint64_t x;
        if (u) x = (uint64_t)nv_fp_shift_round_u((nv_u128)nv_lu(n, sz, i), sh);
        else x = (uint64_t)nv_fp_shift_round_s((nv_i128)nv_ls(n, sz, i), sh);
        r = nv_set(r, sz, i, (nv_lu(d, sz, i) + x) & mask);
    }
    return r;
}
G_INLINE uint64_t nv_vshl_i(int sz, uint64_t n, int sh) {
    uint64_t r = 0;
    for (int i = 0; i < NV_NL(sz); ++i)
        r = nv_set(r, sz, i, (nv_lu(n, sz, i) << sh) & NV_MASK(sz));
    return r;
}
G_INLINE uint64_t nv_vsri(int sz, uint64_t d, uint64_t n, int sh) {
    uint64_t r = 0, mask = NV_MASK(sz);
    for (int i = 0; i < NV_NL(sz); ++i) {
        uint64_t keep = mask ^ (mask >> sh);
        uint64_t x = (nv_lu(d, sz, i) & keep) |
                     ((nv_lu(n, sz, i) >> sh) & (mask ^ keep));
        r = nv_set(r, sz, i, x);
    }
    return r;
}
G_INLINE uint64_t nv_vsli(int sz, uint64_t d, uint64_t n, int sh) {
    uint64_t r = 0, mask = NV_MASK(sz);
    for (int i = 0; i < NV_NL(sz); ++i) {
        uint64_t keep = sh == 0 ? 0 : (((uint64_t)1 << sh) - 1);
        uint64_t x = (nv_lu(d, sz, i) & keep) |
                     ((nv_lu(n, sz, i) << sh) & (mask ^ keep));
        r = nv_set(r, sz, i, x);
    }
    return r;
}
G_INLINE uint64_t nv_vqshl_i(int sz, int u, uint64_t n, int sh) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); ++i) {
        nv_i128 x;
        if (u) x = (nv_i128)((nv_u128)nv_lu(n, sz, i) * ((nv_u128)1 << sh));
        else x = (nv_i128)nv_ls(n, sz, i) * ((nv_i128)1 << sh);
        r = nv_set(r, sz, i, nv_fp_sat_lane(x, bits, u));
    }
    return r;
}
G_INLINE uint64_t nv_vqshlu(int sz, uint64_t n, int sh) {
    uint64_t r = 0;
    int bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(sz); ++i) {
        nv_i128 x = (nv_i128)nv_ls(n, sz, i) * ((nv_i128)1 << sh);
        r = nv_set(r, sz, i, (uint64_t)nv_fp_usat128(x, bits));
    }
    return r;
}

G_INLINE uint64_t nv_vmovn(int sz, uint64_t lo, uint64_t hi) {
    uint64_t r = 0;
    int ws = sz + 1;
    for (int i = 0; i < NV_NL(ws); ++i) {
        r = nv_set(r, sz, i, nv_lu(lo, ws, i));
        r = nv_set(r, sz, i + NV_NL(ws), nv_lu(hi, ws, i));
    }
    return r;
}
G_INLINE uint64_t nv_vqmovn(int sz, int u, uint64_t lo, uint64_t hi) {
    uint64_t r = 0;
    int ws = sz + 1, bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(ws); ++i) {
        r = nv_set(r, sz, i, nv_fp_sat_lane(nv_fp_wide_lane(lo, ws, u, i), bits, u));
        r = nv_set(r, sz, i + NV_NL(ws), nv_fp_sat_lane(nv_fp_wide_lane(hi, ws, u, i), bits, u));
    }
    return r;
}
G_INLINE uint64_t nv_vqmovun(int sz, uint64_t lo, uint64_t hi) {
    uint64_t r = 0;
    int ws = sz + 1, bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(ws); ++i) {
        r = nv_set(r, sz, i, (uint64_t)nv_fp_usat128((nv_i128)nv_ls(lo, ws, i), bits));
        r = nv_set(r, sz, i + NV_NL(ws), (uint64_t)nv_fp_usat128((nv_i128)nv_ls(hi, ws, i), bits));
    }
    return r;
}
G_INLINE uint64_t nv_vshrn(int sz, uint64_t lo, uint64_t hi, int sh) {
    uint64_t r = 0;
    int ws = sz + 1;
    for (int i = 0; i < NV_NL(ws); ++i) {
        r = nv_set(r, sz, i, nv_lu(lo, ws, i) >> sh);
        r = nv_set(r, sz, i + NV_NL(ws), nv_lu(hi, ws, i) >> sh);
    }
    return r;
}
G_INLINE uint64_t nv_vrshrn(int sz, uint64_t lo, uint64_t hi, int sh) {
    uint64_t r = 0;
    int ws = sz + 1;
    for (int i = 0; i < NV_NL(ws); ++i) {
        r = nv_set(r, sz, i, (uint64_t)nv_fp_shift_round_u((nv_u128)nv_lu(lo, ws, i), sh));
        r = nv_set(r, sz, i + NV_NL(ws), (uint64_t)nv_fp_shift_round_u((nv_u128)nv_lu(hi, ws, i), sh));
    }
    return r;
}
G_INLINE uint64_t nv_vqshrn(int sz, int u, uint64_t lo, uint64_t hi, int sh) {
    uint64_t r = 0;
    int ws = sz + 1, bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(ws); ++i) {
        nv_i128 x0 = u ? (nv_i128)((nv_u128)nv_lu(lo, ws, i) >> sh) :
                          nv_fp_asr((nv_i128)nv_ls(lo, ws, i), sh);
        nv_i128 x1 = u ? (nv_i128)((nv_u128)nv_lu(hi, ws, i) >> sh) :
                          nv_fp_asr((nv_i128)nv_ls(hi, ws, i), sh);
        r = nv_set(r, sz, i, nv_fp_sat_lane(x0, bits, u));
        r = nv_set(r, sz, i + NV_NL(ws), nv_fp_sat_lane(x1, bits, u));
    }
    return r;
}
G_INLINE uint64_t nv_vqrshrn(int sz, int u, uint64_t lo, uint64_t hi, int sh) {
    uint64_t r = 0;
    int ws = sz + 1, bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(ws); ++i) {
        nv_i128 x0 = u ? (nv_i128)nv_fp_shift_round_u((nv_u128)nv_lu(lo, ws, i), sh) :
                          nv_fp_shift_round_s((nv_i128)nv_ls(lo, ws, i), sh);
        nv_i128 x1 = u ? (nv_i128)nv_fp_shift_round_u((nv_u128)nv_lu(hi, ws, i), sh) :
                          nv_fp_shift_round_s((nv_i128)nv_ls(hi, ws, i), sh);
        r = nv_set(r, sz, i, nv_fp_sat_lane(x0, bits, u));
        r = nv_set(r, sz, i + NV_NL(ws), nv_fp_sat_lane(x1, bits, u));
    }
    return r;
}
G_INLINE uint64_t nv_vqshrun(int sz, uint64_t lo, uint64_t hi, int sh) {
    uint64_t r = 0;
    int ws = sz + 1, bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(ws); ++i) {
        r = nv_set(r, sz, i, (uint64_t)nv_fp_usat128(nv_fp_asr((nv_i128)nv_ls(lo, ws, i), sh), bits));
        r = nv_set(r, sz, i + NV_NL(ws), (uint64_t)nv_fp_usat128(nv_fp_asr((nv_i128)nv_ls(hi, ws, i), sh), bits));
    }
    return r;
}
G_INLINE uint64_t nv_vqrshrun(int sz, uint64_t lo, uint64_t hi, int sh) {
    uint64_t r = 0;
    int ws = sz + 1, bits = NV_ESZ(sz);
    for (int i = 0; i < NV_NL(ws); ++i) {
        r = nv_set(r, sz, i, (uint64_t)nv_fp_usat128(nv_fp_shift_round_s((nv_i128)nv_ls(lo, ws, i), sh), bits));
        r = nv_set(r, sz, i + NV_NL(ws), (uint64_t)nv_fp_usat128(nv_fp_shift_round_s((nv_i128)nv_ls(hi, ws, i), sh), bits));
    }
    return r;
}
G_INLINE uint64_t nv_fp_narrow_hn(int sz, uint64_t nlo, uint64_t nhi, uint64_t mlo, uint64_t mhi, int sub, int rnd) {
    uint64_t r = 0;
    int ws = sz + 1, bits = NV_ESZ(sz), lanes = NV_NL(ws);
    uint64_t mask = NV_MASK(ws), add = rnd ? ((uint64_t)1 << (bits - 1)) : 0;
    for (int i = 0; i < lanes; ++i) {
        uint64_t x0 = nv_lu(nlo, ws, i), y0 = nv_lu(mlo, ws, i);
        uint64_t x1 = nv_lu(nhi, ws, i), y1 = nv_lu(mhi, ws, i);
        uint64_t z0 = (sub ? x0 - y0 : x0 + y0) + add;
        uint64_t z1 = (sub ? x1 - y1 : x1 + y1) + add;
        r = nv_set(r, sz, i, ((z0 & mask) >> bits));
        r = nv_set(r, sz, i + lanes, ((z1 & mask) >> bits));
    }
    return r;
}
G_INLINE uint64_t nv_vaddhn(int sz, uint64_t nlo, uint64_t nhi, uint64_t mlo, uint64_t mhi) {
    return nv_fp_narrow_hn(sz, nlo, nhi, mlo, mhi, 0, 0);
}
G_INLINE uint64_t nv_vraddhn(int sz, uint64_t nlo, uint64_t nhi, uint64_t mlo, uint64_t mhi) {
    return nv_fp_narrow_hn(sz, nlo, nhi, mlo, mhi, 0, 1);
}
G_INLINE uint64_t nv_vsubhn(int sz, uint64_t nlo, uint64_t nhi, uint64_t mlo, uint64_t mhi) {
    return nv_fp_narrow_hn(sz, nlo, nhi, mlo, mhi, 1, 0);
}
G_INLINE uint64_t nv_vrsubhn(int sz, uint64_t nlo, uint64_t nhi, uint64_t mlo, uint64_t mhi) {
    return nv_fp_narrow_hn(sz, nlo, nhi, mlo, mhi, 1, 1);
}

G_INLINE uint64_t nv_vshll(int sz, int u, uint64_t m, int sh, int half) {
    uint64_t r = 0;
    int outsz = sz + 1, count = NV_NL(sz) / 2;
    for (int i = 0; i < count; ++i) {
        nv_i128 x = nv_fp_wide_lane(m, sz, u, half * count + i);
        r = nv_set(r, outsz, i, (uint64_t)(x * ((nv_i128)1 << sh)));
    }
    return r;
}
G_INLINE uint64_t nv_fp_long_bin(int sz, int u, uint64_t n, uint64_t m, int half, int op) {
    uint64_t r = 0;
    int outsz = sz + 1, count = NV_NL(sz) / 2, bits = NV_ESZ(outsz);
    for (int i = 0; i < count; ++i) {
        int j = half * count + i;
        nv_i128 a = nv_fp_wide_lane(n, sz, u, j);
        nv_i128 b = nv_fp_wide_lane(m, sz, u, j);
        nv_i128 x;
        if (op == 0) x = a + b;
        else if (op == 1) x = a - b;
        else if (op == 2) x = a >= b ? a - b : b - a;
        else x = a * b;
        r = nv_set(r, outsz, i, (uint64_t)x & NV_MASK(outsz));
    }
    (void)bits;
    return r;
}
G_INLINE uint64_t nv_vaddl(int sz, int u, uint64_t n, uint64_t m, int half) {
    return nv_fp_long_bin(sz, u, n, m, half, 0);
}
G_INLINE uint64_t nv_vsubl(int sz, int u, uint64_t n, uint64_t m, int half) {
    return nv_fp_long_bin(sz, u, n, m, half, 1);
}
G_INLINE uint64_t nv_vabdl(int sz, int u, uint64_t n, uint64_t m, int half) {
    return nv_fp_long_bin(sz, u, n, m, half, 2);
}
G_INLINE uint64_t nv_vmull(int sz, int u, uint64_t n, uint64_t m, int half) {
    return nv_fp_long_bin(sz, u, n, m, half, 3);
}
G_INLINE uint64_t nv_vmullp(uint64_t n, uint64_t m, int half) {
    uint64_t r = 0;
    for (int i = 0; i < 4; ++i) {
        int j = half * 4 + i;
        uint8_t a = (uint8_t)nv_lu(n, 0, j), b = (uint8_t)nv_lu(m, 0, j);
        uint16_t x = 0;
        for (int k = 0; k < 8; ++k) if ((b >> k) & 1) x ^= (uint16_t)a << k;
        r = nv_set(r, 1, i, x);
    }
    return r;
}
G_INLINE uint64_t nv_fp_long_acc(int sz, int u, uint64_t dh, uint64_t n, uint64_t m, int half, int op) {
    uint64_t r = 0;
    int outsz = sz + 1, count = NV_NL(sz) / 2;
    for (int i = 0; i < count; ++i) {
        int j = half * count + i;
        nv_i128 a = nv_fp_wide_lane(n, sz, u, j);
        nv_i128 b = nv_fp_wide_lane(m, sz, u, j);
        nv_i128 v;
        if (op == 0) v = a >= b ? a - b : b - a;
        else v = a * b;
        uint64_t old = nv_lu(dh, outsz, i);
        r = nv_set(r, outsz, i, op == 0 ? (old + (uint64_t)v) : (op == 1 ? old + (uint64_t)v : old - (uint64_t)v));
    }
    return r;
}
G_INLINE uint64_t nv_vabal(int sz, int u, uint64_t dh, uint64_t n, uint64_t m, int half) {
    return nv_fp_long_acc(sz, u, dh, n, m, half, 0);
}
G_INLINE uint64_t nv_vmlal(int sz, int u, uint64_t dh, uint64_t n, uint64_t m, int half) {
    return nv_fp_long_acc(sz, u, dh, n, m, half, 1);
}
G_INLINE uint64_t nv_vmlsl(int sz, int u, uint64_t dh, uint64_t n, uint64_t m, int half) {
    return nv_fp_long_acc(sz, u, dh, n, m, half, 2);
}
G_INLINE uint64_t nv_vqdmull(int sz, uint64_t n, uint64_t m, int half) {
    uint64_t r = 0;
    int outsz = sz + 1, count = NV_NL(sz) / 2, bits = NV_ESZ(outsz);
    for (int i = 0; i < count; ++i) {
        int j = half * count + i;
        nv_i128 x = (nv_i128)nv_ls(n, sz, j) * (nv_i128)nv_ls(m, sz, j) * 2;
        r = nv_set(r, outsz, i, (uint64_t)nv_fp_ssat128(x, bits));
    }
    return r;
}
G_INLINE uint64_t nv_fp_qdml_acc(int sz, uint64_t dh, uint64_t n, uint64_t m, int half, int sub) {
    uint64_t r = 0;
    int outsz = sz + 1, count = NV_NL(sz) / 2, bits = NV_ESZ(outsz);
    for (int i = 0; i < count; ++i) {
        int j = half * count + i;
        nv_i128 p = (nv_i128)nv_ls(n, sz, j) * (nv_i128)nv_ls(m, sz, j) * 2;
        nv_i128 satp = nv_fp_ssat128(p, bits);
        nv_i128 old = (nv_i128)nv_ls(dh, outsz, i);
        nv_i128 sum = sub ? old - satp : old + satp;
        r = nv_set(r, outsz, i, (uint64_t)nv_fp_ssat128(sum, bits));
    }
    return r;
}
G_INLINE uint64_t nv_vqdmlal(int sz, uint64_t dh, uint64_t n, uint64_t m, int half) {
    return nv_fp_qdml_acc(sz, dh, n, m, half, 0);
}
G_INLINE uint64_t nv_vqdmlsl(int sz, uint64_t dh, uint64_t n, uint64_t m, int half) {
    return nv_fp_qdml_acc(sz, dh, n, m, half, 1);
}
G_INLINE uint64_t nv_fp_wide_narrow(int sz, int u, uint64_t nh, uint64_t m, int half, int sub) {
    uint64_t r = 0;
    int ws = sz + 1, count = NV_NL(sz) / 2;
    for (int i = 0; i < count; ++i) {
        nv_i128 a = nv_fp_wide_lane(nh, ws, u, i);
        nv_i128 b = nv_fp_wide_lane(m, sz, u, half * count + i);
        uint64_t x = (uint64_t)(sub ? a - b : a + b);
        r = nv_set(r, ws, i, x);
    }
    return r;
}
G_INLINE uint64_t nv_vaddw(int sz, int u, uint64_t nh, uint64_t m, int half) {
    return nv_fp_wide_narrow(sz, u, nh, m, half, 0);
}
G_INLINE uint64_t nv_vsubw(int sz, int u, uint64_t nh, uint64_t m, int half) {
    return nv_fp_wide_narrow(sz, u, nh, m, half, 1);
}

G_INLINE void nv_vtrn(int sz, int nd, uint64_t *a, uint64_t *b) {
    int lanes = nd * NV_NL(sz);
    uint64_t x[2 * 8], y[2 * 8];
    for (int i = 0; i < lanes; ++i) {
        x[i] = nv_lu(a[i / NV_NL(sz)], sz, i % NV_NL(sz));
        y[i] = nv_lu(b[i / NV_NL(sz)], sz, i % NV_NL(sz));
    }
    for (int k = 0; k < lanes / 2; ++k) {
        uint64_t t = x[2 * k + 1];
        x[2 * k + 1] = y[2 * k];
        y[2 * k] = t;
    }
    for (int i = 0; i < lanes; ++i) {
        a[i / NV_NL(sz)] = nv_set(a[i / NV_NL(sz)], sz, i % NV_NL(sz), x[i]);
        b[i / NV_NL(sz)] = nv_set(b[i / NV_NL(sz)], sz, i % NV_NL(sz), y[i]);
    }
}
G_INLINE void nv_vzip(int sz, int nd, uint64_t *a, uint64_t *b) {
    int lanes = nd * NV_NL(sz);
    uint64_t x[2 * 8], y[2 * 8], aa[2 * 8], bb[2 * 8];
    for (int i = 0; i < lanes; ++i) {
        x[i] = nv_lu(a[i / NV_NL(sz)], sz, i % NV_NL(sz));
        y[i] = nv_lu(b[i / NV_NL(sz)], sz, i % NV_NL(sz));
    }
    for (int i = 0; i < lanes; ++i) {
        int j = 2 * i;
        if (j < lanes) { aa[j] = x[i]; aa[j + 1] = y[i]; }
        else { bb[j - lanes] = x[i]; bb[j + 1 - lanes] = y[i]; }
    }
    for (int i = 0; i < lanes; ++i) {
        a[i / NV_NL(sz)] = nv_set(a[i / NV_NL(sz)], sz, i % NV_NL(sz), aa[i]);
        b[i / NV_NL(sz)] = nv_set(b[i / NV_NL(sz)], sz, i % NV_NL(sz), bb[i]);
    }
}
G_INLINE void nv_vuzp(int sz, int nd, uint64_t *a, uint64_t *b) {
    int lanes = nd * NV_NL(sz);
    uint64_t x[2 * 8], y[2 * 8], aa[2 * 8], bb[2 * 8];
    for (int i = 0; i < lanes; ++i) {
        x[i] = nv_lu(a[i / NV_NL(sz)], sz, i % NV_NL(sz));
        y[i] = nv_lu(b[i / NV_NL(sz)], sz, i % NV_NL(sz));
    }
    for (int i = 0; i < 2 * lanes; ++i) {
        uint64_t v = i < lanes ? x[i] : y[i - lanes];
        if (i & 1) bb[i / 2] = v;
        else aa[i / 2] = v;
    }
    for (int i = 0; i < lanes; ++i) {
        a[i / NV_NL(sz)] = nv_set(a[i / NV_NL(sz)], sz, i % NV_NL(sz), aa[i]);
        b[i / NV_NL(sz)] = nv_set(b[i / NV_NL(sz)], sz, i % NV_NL(sz), bb[i]);
    }
}
G_INLINE uint64_t nv_vext(uint64_t n, uint64_t m, int bytes) {
    if (bytes == 0) return n;
    return (n >> (8 * bytes)) | (m << (64 - 8 * bytes));
}
G_INLINE void nv_vext_q(uint64_t nlo, uint64_t nhi, uint64_t mlo, uint64_t mhi, int bytes, uint64_t *rlo, uint64_t *rhi) {
    uint64_t a = nlo, b = nhi, c = mlo, d = mhi;      /* 256-bit concatenation d:c:b:a, take bytes [bytes, bytes+16) */
    if (bytes >= 8) { a = b; b = c; c = d; d = 0; bytes -= 8; }
    *rlo = bytes ? (a >> (8 * bytes)) | (b << (64 - 8 * bytes)) : a;
    *rhi = bytes ? (b >> (8 * bytes)) | (c << (64 - 8 * bytes)) : b;
}
G_INLINE uint64_t nv_vtbl(const uint64_t *tab, int len, uint64_t idx, uint64_t dflt) {
    uint64_t r = 0;
    for (int i = 0; i < 8; ++i) {
        unsigned int j = (unsigned int)((idx >> (8 * i)) & 0xff);
        uint64_t b = (dflt >> (8 * i)) & 0xff;
        if (j < (unsigned int)(8 * len))
            b = (tab[j / 8] >> (8 * (j % 8))) & 0xff;
        r |= b << (8 * i);
    }
    return r;
}
