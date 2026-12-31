// SPDX-License-Identifier: GPL-3.0-only
// make build/check_clipimg && build/check_clipimg
// PNG (and TIFF) -> BMP via NSBitmapImageRep, then BMP -> NSImage: same pixel size.
// This is the conversion src/window.m does for a Mac image clipboard copy.
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <string.h>
#include "../src/clipbmp.h"
#include "../src/cliphash.h"

static int fails, checks;
static void check(const char *name, int ok) {
    checks++;
    if (!ok)
        fprintf(stderr, "FAIL %s\n", name), fails++;
}
static void roundtrip(NSBitmapImageFileType type, const char *name) {
    const int w = 3, h = 2;
    @autoreleasepool {
        NSBitmapImageRep *src = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
        check(name, src != nil);
        if (!src)
            return;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                NSUInteger px[4] = {(NSUInteger)(40 + x * 60), (NSUInteger)(50 + y * 80), 200, 255};
                [src setPixel:px atX:x y:y];
            }
        NSData *pic = [src representationUsingType:type properties:@{}];
        check(name, pic != nil && pic.length > 8);
        NSBitmapImageRep *rep = pic ? [NSBitmapImageRep imageRepWithData:pic] : nil;
        check(name, rep != nil && rep.pixelsWide == w && rep.pixelsHigh == h);
        ClipHash hash = clip_pixels(rep);
        check("same-pixels", clip_same(hash, clip_pixels(src)));
        NSUInteger changed[4] = {40, 50, 200, 128};
        [src setPixel:changed atX:0 y:0];
        check("alpha-changed", !clip_same(hash, clip_pixels(src)));
        NSData *bmp = rep ? [rep representationUsingType:NSBitmapImageFileTypeBMP properties:@{}] : nil;
        const unsigned char *b = bmp ? bmp.bytes : NULL;
        check(name, bmp != nil && bmp.length >= 54 && b[0] == 'B' && b[1] == 'M');
        NSImage *img = bmp ? [[NSImage alloc] initWithData:bmp] : nil;
        check(name, img != nil);
        int pw = 0, ph = 0;
        for (NSImageRep *r in img.representations)
            if ([r isKindOfClass:[NSBitmapImageRep class]]) {
                pw = (int)((NSBitmapImageRep *)r).pixelsWide;
                ph = (int)((NSBitmapImageRep *)r).pixelsHigh;
            }
        check(name, pw == w && ph == h);
    }
}
static void p16(u8 *b, int off, u32 v) { b[off] = v, b[off + 1] = v >> 8; }
static void p32(u8 *b, int off, u32 v) { b[off] = v, b[off + 1] = v >> 8, b[off + 2] = v >> 16, b[off + 3] = v >> 24; }
// A BMP in a 256-byte test buffer: 40-byte info header at 14, pixels at off.
static int bmp(u8 *b, int w, int h, int bpp, u32 comp, u32 off) {
    int ah = h < 0 ? -h : h, stride = (w * bpp + 31) / 32 * 4, n = (int)off + stride * ah;
    memset(b, 0, n);
    b[0] = 'B', b[1] = 'M';
    p32(b, 2, (u32)n), p32(b, 10, off), p32(b, 14, 40), p32(b, 18, (u32)w), p32(b, 22, (u32)h);
    p16(b, 26, 1), p16(b, 28, (u32)bpp), p32(b, 30, comp);
    for (int i = (int)off; i < n; i++)
        b[i] = 0x40 + (i & 63);
    return n;
}
static void validation(void) {
    u8 b[256];
    int n = bmp(b, 3, 2, 24, 0, 54);
    check("bmp-valid-24", clipbmp_ok(b, n));
    check("bmp-valid-24-nsimage", [[NSImage alloc] initWithData:[NSData dataWithBytes:b length:n]] != nil);
    n = bmp(b, 3, -2, 24, 0, 54); // top-down: a negative height is kept, by its magnitude
    check("bmp-valid-topdown", clipbmp_ok(b, n));
    n = bmp(b, 2, 2, 32, 3, 66); // BI_BITFIELDS: the masks sit between header and pixels
    p32(b, 54, 0x00ff0000), p32(b, 58, 0x0000ff00), p32(b, 62, 0x000000ff);
    check("bmp-valid-bitfields32", clipbmp_ok(b, n));
    check("bmp-valid-bitfields32-nsimage", [[NSImage alloc] initWithData:[NSData dataWithBytes:b length:n]] != nil);

    n = bmp(b, 3, 2, 24, 0, 54);
    check("bmp-null", !clipbmp_ok(NULL, n));
    check("bmp-short", !clipbmp_ok(b, 53));
    b[0] = 'X';
    check("bmp-magic", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 14, 39), p32(b, 10, 53); // biSize under a BITMAPINFOHEADER, with bfOffBits matching it
    check("bmp-bisize-small", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 14, 1000); // bfOffBits is then inside the claimed header
    check("bmp-bisize-huge", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 10, 53);
    check("bmp-off-before-pixels", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 10, (u32)n + 1);
    check("bmp-off-past-len", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p16(b, 26, 2);
    check("bmp-planes", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 30, 1); // BI_RLE8
    check("bmp-comp-rle", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 30, 2); // BI_RLE4
    check("bmp-comp-other", !clipbmp_ok(b, n));
    static const int badbpp[] = {0, 2, 15, 33, 64};
    for (size_t i = 0; i < sizeof badbpp / sizeof *badbpp; i++) {
        n = bmp(b, 3, 2, 24, 0, 54);
        p16(b, 28, (u32)badbpp[i]);
        check("bmp-bpp", !clipbmp_ok(b, n));
    }
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 18, 0);
    check("bmp-width-zero", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 18, (u32)-1);
    check("bmp-width-negative", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 22, 0);
    check("bmp-height-zero", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 22, 0x80000000u); // INT32_MIN: its magnitude needs u64, and is far over the limit
    check("bmp-height-intmin", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 18, 16385), p32(b, 22, 1);
    check("bmp-width-big", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 18, 1), p32(b, 22, 16385);
    check("bmp-height-big", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    p32(b, 18, 16384), p32(b, 22, 16384);
    check("bmp-pixels-big", !clipbmp_ok(b, n));
    n = bmp(b, 3, 2, 24, 0, 54);
    check("bmp-stride-truncated", !clipbmp_ok(b, n - 1));
}
static u32 le32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static void dib(void) { // dib_bmp: what the Mac sends Windows for CF_DIB
    @autoreleasepool {
        const int w = 3, h = 2; // top row red and opaque, bottom row transparent
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h bitsPerSample:8
            samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:w * 4 bitsPerPixel:32];
        u8 *px = rep.bitmapData;
        memset(px, 0, w * h * 4);
        for (int x = 0; x < w; x++) px[x * 4] = 255, px[x * 4 + 3] = 255;
        NSData *d = dib_bmp(rep, 1 << 20);
        const u8 *b = d.bytes;
        check("dib-made", d.length == 54 + w * h * 4);
        if (d.length != 54 + w * h * 4) return;
        check("dib-valid", clipbmp_ok(b, (int)d.length));
        check("dib-40-byte-header", le32(b + 14) == 40 && le32(b + 10) == 54);
        check("dib-bottom-up", (s32)le32(b + 22) == h && le32(b + 18) == w);
        check("dib-32bpp-rgb", (b[28] | b[29] << 8) == 32 && le32(b + 30) == 0);
        const u8 *bottom = b + 54, *top = b + 54 + w * 4; // first row in the file is the bottom of the picture
        check("dib-transparent-is-white", bottom[0] == 255 && bottom[1] == 255 && bottom[2] == 255);
        check("dib-top-row-red", top[2] > 200 && top[1] < 60 && top[0] < 60); // B, G, R, X
        check("dib-too-big-refused", !dib_bmp(rep, 54 + w * h * 4 - 1));
    }
}
int main(void) {
    dib();
    roundtrip(NSBitmapImageFileTypePNG, "png-bmp-nsimage");
    roundtrip(NSBitmapImageFileTypeTIFF, "tiff-bmp-nsimage");
    validation();
    if (fails) {
        fprintf(stderr, "CLIPIMG FAIL %d/%d\n", fails, checks);
        return 1;
    }
    printf("CLIPIMG OK %d checks\n", checks);
    return 0;
}
