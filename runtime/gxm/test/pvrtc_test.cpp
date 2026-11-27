/* pvrtc_test.cpp - compares runtime/gxm/gxm_pvrtc.c against a reference PVRTC decoder (Vita3K's renderer/texture/pvrt-dec.cpp, reference only; pass its path/include
 * to the build, see pvrtc_test.sh). Random blocks are valid PVRTC data. Usage: pvrtc_test [seed] */
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <vector>
#include <renderer/pvrt-dec.h>
extern "C" void gxm_pvrtc_decode2(const uint8_t *src, int width, int height, int is_2bpp, int is_ii, uint8_t *dst_rgba);
extern "C" int gxm_pvrtc_size(int width, int height, int is_2bpp);

int main(int argc, char **argv) {
    uint32_t seed = argc > 1 ? (uint32_t)atoi(argv[1]) : 1; srand(seed);
    struct Cfg { int w, h, two, ii; } cfgs[] = { { 16, 16, 0, 0 }, { 16, 16, 0, 1 }, { 32, 16, 0, 1 }, { 16, 32, 0, 0 }, { 64, 64, 0, 1 }, { 4, 4, 0, 1 }, { 8, 8, 0, 0 },
                                                   { 32, 16, 1, 0 }, { 32, 16, 1, 1 }, { 64, 64, 1, 1 }, { 16, 8, 1, 0 }, { 2, 2, 0, 0 } };
    int bad_total = 0;
    for (auto &c : cfgs) {
        int sz = gxm_pvrtc_size(c.w, c.h, c.two);
        for (int iter = 0; iter < 20; iter++) {
            std::vector<uint8_t> data(sz); for (auto &b : data) b = (uint8_t)(rand() >> 3);
            if (iter & 1) for (size_t i = 0; i + 8 <= data.size(); i += 8) { if (c.ii && (rand() & 1)) data[i + 5] |= 0x80; if (rand() & 1) data[i + 4] |= 1; }   /* exercise modes */
            std::vector<uint8_t> a((size_t)c.w * c.h * 4), b((size_t)c.w * c.h * 4);
            pvr::PVRTDecompressPVRTC(data.data(), c.two, c.w, c.h, c.ii, a.data());
            gxm_pvrtc_decode2(data.data(), c.w, c.h, c.two, c.ii, b.data());
            int bad = 0, first = -1; for (size_t i = 0; i < a.size(); i++) if (a[i] != b[i]) { bad++; if (first < 0) first = (int)i; }
            if (bad) { bad_total += bad; if (iter < 2) printf("MISMATCH %dx%d %dbpp %s iter %d: %d bytes differ, first at px %d ch %d (ref %u mine %u)\n", c.w, c.h, c.two ? 2 : 4, c.ii ? "II" : "I", iter, bad, first / 4, first & 3, a[first], b[first]); }
        }
    }
    printf(bad_total ? "FAILED (%d)\n" : "PASSED\n", bad_total);
    return bad_total != 0;
}
