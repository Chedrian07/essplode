// SPDX-License-Identifier: GPL-3.0-only
// Tests for window.m's ScreenState / screen_prepare:
// - virtio-gpu (s.seq > 0) -> Bochs (s.seq == 0) switch at matching resolution after a smaller Bochs boot (Finding #1)
// - virtio-gpu -> Bochs switch at matching resolution after a larger Bochs buffer (must force redraw, no stale suppression)
// - virtio-gpu seq skip and adaptive 120 Hz boost window (active during flushes, off when idle or on Bochs)
#include "../src/screen_diff.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    ScreenState st = {0};
    const u8 *src = NULL;
    size_t pitch = 0;
    int resized = 0;

    // 1. UEFI/Bochs boot at 800x600 (s.seq == 0)
    u8 *b800 = calloc(800 * 600, 4);
    assert(b800);
    memset(b800, 0x22, 800 * 600 * 4);
    Screen s = {.p = b800, .w = 800, .h = 600, .pitch = 800 * 4, .seq = 0};
    assert(screen_prepare(&st, &s, 1000, &src, &pitch, &resized) == 1);
    assert(resized == 1 && src == st.copy && pitch == 800 * 4);
    assert(!screen_vgpu_boost(&st, 1, 1000)); // Bochs boot never boosts even with VGPU=1
    // Identical Bochs frame is skipped
    assert(screen_prepare(&st, &s, 2000, &src, &pitch, &resized) == 0);
    assert(resized == 0);

    // 2. virtio-gpu takes over at 1280x800 (s.seq == 1): copy stays at 800x600
    u8 *v1280 = calloc(1280 * 800, 4);
    assert(v1280);
    memset(v1280, 0x44, 1280 * 800 * 4);
    Screen sv = {.p = v1280, .w = 1280, .h = 800, .pitch = 1280 * 4, .seq = 1};
    assert(screen_prepare(&st, &sv, 1000000000ull, &src, &pitch, &resized) == 1);
    assert(resized == 1 && src == v1280 && pitch == 1280 * 4);
    assert(screen_vgpu_boost(&st, 1, 1050000000ull) == 1); // boosted within 250 ms
    assert(screen_vgpu_boost(&st, 1, 1300000000ull) == 0); // drops back to 60 Hz after 250 ms idle
    // Same seq is skipped in O(1)
    assert(screen_prepare(&st, &sv, 1300000000ull, &src, &pitch, &resized) == 0);

    // 3. Fallback from virtio-gpu (1280x800, seq=1) to Bochs at MATCHING 1280x800 (seq=0):
    //    must grow copy from 800x600 to 1280x800 without heap overflow (ASan checks this) and redraw.
    u8 *b1280 = calloc(1280 * 800, 4);
    assert(b1280);
    memset(b1280, 0x66, 1280 * 800 * 4);
    Screen sb = {.p = b1280, .w = 1280, .h = 800, .pitch = 1280 * 4, .seq = 0};
    assert(screen_prepare(&st, &sb, 1400000000ull, &src, &pitch, &resized) == 1);
    assert(resized == 0 && src == st.copy && st.copy_cap >= 1280u * 800u * 4u);
    assert(st.copy[1280 * 800 * 4 - 1] == 0x66);
    assert(!screen_vgpu_boost(&st, 1, 1400000000ull));

    // 4. Switch to virtio-gpu at 1280x800 (seq=2), then back to Bochs at 1280x800 (seq=0)
    //    with the EXACT same Bochs pixels as before: must still force a redraw (not suppressed by stale copy).
    sv.seq = 2;
    assert(screen_prepare(&st, &sv, 1500000000ull, &src, &pitch, &resized) == 1);
    assert(screen_prepare(&st, &sb, 1600000000ull, &src, &pitch, &resized) == 1);
    assert(st.copy[0] == 0x66);

    free(st.copy);
    free(b800);
    free(v1280);
    free(b1280);
    printf("check_window: ok\n");
    return 0;
}
