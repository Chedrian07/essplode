// SPDX-License-Identifier: GPL-3.0-only
// WebAssembly work for page.html, with 128-bit vectors that the browser's compiler turns into AVX when it may.
#include <stdint.h>
static float a[128 * 128], b[128 * 128], c[128 * 128];
static uint8_t px[256 * 1024], out[256 * 1024];
static uint32_t rnd = 1;
static uint32_t next(void) { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return rnd; }
static uint32_t mix(uint32_t h, const void *p, int n) { const uint32_t *w = p; for (int i = 0; i < n / 4; i++) h = (h ^ w[i]) * 16777619u; return h; }
__attribute__((export_name("matrix"))) uint32_t matrix(int rounds) {
    rnd = 7;
    for (int i = 0; i < 128 * 128; i++) a[i] = (int)(next() >> 8) * 1e-7f - .8f, b[i] = (int)(next() >> 8) * 1e-7f - .8f, c[i] = 0;
    for (int r = 0; r < rounds; r++)
        for (int i = 0; i < 128; i++) for (int k = 0; k < 128; k++) { float x = a[i * 128 + k]; for (int j = 0; j < 128; j++) c[i * 128 + j] += x * b[k * 128 + j]; }
    return mix(2166136261u, c, sizeof c);
}
__attribute__((export_name("pixels"))) uint32_t pixels(int rounds) {
    rnd = 9; for (int i = 0; i < (int)sizeof px; i++) px[i] = next();
    for (int r = 0; r < rounds; r++) {
        for (int i = 4; i < (int)sizeof px - 4; i++) { int v = (px[i - 4] + 2 * px[i] + px[i + 4] + 2) >> 2; v = v * 9 / 8 - 6; out[i] = v < 0 ? 0 : v > 255 ? 255 : v; }
        for (int i = 4; i < (int)sizeof px - 4; i++) px[i] = out[i] > px[i] ? out[i] - px[i] : px[i] - out[i];
    }
    return mix(2166136261u, px, sizeof px);
}
