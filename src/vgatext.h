// SPDX-License-Identifier: GPL-3.0-only
// The parts of a VGA card that a machine started from a legacy BIOS (superfast -b) draws with before any driver loads:
// the four planes behind 0xa0000 and the text screen. Included by q35.c after VgaRegs. Nothing here runs with UEFI.
static u8 vga_latch[4], vga_shot[2560 * 1600 * 4]; // 64 KiB of each plane without VBE, 256 in its larger 16-color modes

static u8 vga_plane_rd(u32 at) {
    int sel = vgar.gc[4] & 3;
    if (vgar.seq[4] & 8) // chain 4: the low address bits pick the plane
        return vga_plane[at & 3][at & ~3u];
    for (int k = 0; k < 4; k++)
        vga_latch[k] = vga_plane[k][at];
    if (!(vgar.gc[5] & 8))
        return vga_latch[sel];
    u8 r = 0xff; // read mode 1: the pixels that match the color compare register
    for (int k = 0; k < 4; k++)
        if (vgar.gc[7] >> k & 1)
            r &= ~(vga_latch[k] ^ (vgar.gc[2] >> k & 1 ? 0xff : 0));
    return r;
}
static void vga_plane_wr(u32 at, u8 v) {
    if (vgar.seq[4] & 8) {
        if (vgar.seq[2] >> (at & 3) & 1)
            vga_plane[at & 3][at & ~3u] = v;
        return;
    }
    int mode = vgar.gc[5] & 3, rot = vgar.gc[3] & 7;
    u8 mask = mode == 1 ? 0xff : vgar.gc[8], r = v >> rot | v << (8 - rot);
    if (mode == 3)
        mask &= r;
    for (int k = 0; k < 4; k++) {
        if (!(vgar.seq[2] >> k & 1))
            continue;
        u8 l = vga_latch[k], set = vgar.gc[0] >> k & 1 ? 0xff : 0;
        u8 x = mode == 1 ? l : mode == 2 ? (v >> k & 1 ? 0xff : 0) : mode == 3 || vgar.gc[1] >> k & 1 ? set : r;
        if (mode != 1)
            switch (vgar.gc[3] >> 3 & 3) {
            case 1: x &= l; break;
            case 2: x |= l; break;
            case 3: x ^= l; break;
            }
        vga_plane[k][at] = (x & mask) | (l & ~mask);
    }
}
static u32 vga_dac(int c) { // a DAC entry as BGRX
    const u8 *d = vgar.dac[c & vgar.mask];
    if ((vbe[4] & 0x21) == 0x21)
        return d[2] | d[1] << 8 | d[0] << 16;
#define SIX(v) (((v) & 63) << 2 | ((v) & 63) >> 4)
    return SIX(d[2]) | SIX(d[1]) << 8 | SIX(d[0]) << 16;
#undef SIX
}
static u32 vga_color(int c) { return vga_dac(vgar.attr[c & 15] & 63); } // a 4-bit color through the attribute controller's palette
/* A VBE mode with 8, 15, 16 or 24 bits a pixel, as 32. Those with 32 are shown where they are. */
static int vbe_draw(const u8 *fb, Screen *s) {
    u32 w = vbe[1], h = vbe[2], bpp = vbe[3], vw = vbe[6] > w ? vbe[6] : w, by = (bpp + 7) / 8, pal[256];
    if (!w || !h || w > 2560 || h > 1600 || (bpp != 8 && bpp != 15 && bpp != 16 && bpp != 24) || vbe[8] > vw - w)
        return 0;
    u64 pitch = (u64)vw * by, off = vbe[9] * pitch + (u64)vbe[8] * by;
    if (off + pitch * (h - 1) + w * by > fb_len)
        return 0;
    if (bpp == 8)
        for (int k = 0; k < 256; k++)
            pal[k] = vga_dac(k);
    for (u32 y = 0; y < h; y++) {
        const u8 *p = fb + off + y * pitch;
        u32 *o = (u32 *)vga_shot + (u64)y * w;
        switch (bpp) {
        case 8:
            for (u32 x = 0; x < w; x++)
                o[x] = pal[p[x]];
            break;
        case 24:
            for (u32 x = 0; x < w; x++, p += 3)
                o[x] = p[0] | p[1] << 8 | p[2] << 16;
            break;
        default: {
            int g6 = bpp == 16; // 5-6-5, or 5-5-5
            for (u32 x = 0; x < w; x++) {
                u32 v = p[x * 2] | p[x * 2 + 1] << 8, b = v & 31, g = v >> 5 & (g6 ? 63 : 31), r = v >> (10 + g6) & 31;
                o[x] = (b << 3 | b >> 2) | (g6 ? g << 2 | g >> 4 : g << 3 | g >> 2) << 8 | (r << 3 | r >> 2) << 16;
            }
        }
        }
    }
    *s = (Screen){.p = vga_shot, .w = w, .h = h, .pitch = w * 4};
    return 1;
}
/* Draws the text at 0xb8000 (character, attribute; ordinary memory) with the font in plane 2, or a 16-color planar
   picture. 0: no mode is set. */
static int vga_draw(const u8 *ram, Screen *s) {
    const u8 *cr = vgar.crtc;
    int high = (cr[0x12] | (cr[7] & 2) << 7 | (cr[7] & 0x40) << 3) + 1, cols = cr[1] + 1, cell = (cr[9] & 31) + 1;
    int graph = vgar.gc[6] & 1, cw = graph || vgar.seq[1] & 1 ? 8 : 9, w = cols * cw;
    u32 wrap = vbe[4] & 1 ? 0x3ffff : 0xffff; // a larger mode's planes go past 64 KiB
    u32 start = cr[0xc] << 8 | cr[0xd], cursor = cr[0xe] << 8 | cr[0xf], pal[16], *px = (u32 *)vga_shot;
    if (cr[1] < 39 || high < 200 || (u64)w * high * 4 > sizeof vga_shot || (graph && vgar.seq[4] & 8))
        return 0;
    for (int k = 0; k < 16; k++)
        pal[k] = vga_color(k);
    for (int y = 0; y < high; y++) {
        int row = y / cell, line = y % cell;
        for (int x = 0; x < cols; x++) {
            u32 *p = px + y * w + x * cw;
            if (graph) {
                u32 at = (start + row * cr[0x13] * 2 + x) & wrap;
                for (int k = 0; k < 8; k++) {
                    int c = 0;
                    for (int j = 0; j < 4; j++)
                        c |= (vga_plane[j][at] >> (7 - k) & 1) << j;
                    p[k] = pal[c];
                }
                continue;
            }
            u32 at = start + row * cr[0x13] * 2 + x;
            const u8 *t = ram + 0xb8000 + (at * 2 & 0x7ffe);
            u32 bits = vga_plane[2][t[0] * 32 + line] << 1, fg = pal[t[1] & 15], bg = pal[t[1] >> 4 & (vgar.attr[16] & 8 ? 7 : 15)];
            if (t[0] >= 0xc0 && t[0] < 0xe0) // line drawing reaches into the ninth column
                bits |= bits >> 1 & 1;
            if (at == cursor && !(cr[0xa] & 32) && line >= (cr[0xa] & 31) && line <= (cr[0xb] & 31))
                bits = 0x1ff;
            for (int k = 0; k < cw; k++)
                p[k] = bits >> (8 - k) & 1 ? fg : bg;
        }
    }
    *s = (Screen){.p = vga_shot, .w = w, .h = high, .pitch = w * 4};
    return 1;
}
