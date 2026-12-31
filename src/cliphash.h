// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "guest.h"
#include <CommonCrypto/CommonDigest.h>
#include <string.h>

typedef struct { int type; unsigned char digest[CC_SHA256_DIGEST_LENGTH]; size_t width; } ClipHash;

static inline ClipHash clip_hash(int type, const void *data, size_t n) {
    ClipHash h = {.type = type};
    CC_SHA256(data, (CC_LONG)n, h.digest);
    return h;
}
static inline int clip_same(ClipHash a, ClipHash b) {
    return a.type && a.type == b.type && a.width == b.width && !memcmp(a.digest, b.digest, sizeof a.digest);
}

#ifdef __OBJC__
static inline ClipHash clip_pixels(NSBitmapImageRep *rep) {
    if (!rep.CGImage) return (ClipHash){0};
    size_t w = rep.pixelsWide, h = rep.pixelsHigh;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, w * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    if (!ctx) return (ClipHash){0};
    CGContextSetBlendMode(ctx, kCGBlendModeCopy);
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), rep.CGImage);
    ClipHash hash = clip_hash(GUEST_TYPE_CLIPIMG, CGBitmapContextGetData(ctx), w * h * 4);
    hash.width = w;
    CGContextRelease(ctx);
    return hash;
}
static inline NSData *dib_bmp(NSBitmapImageRep *rep, u64 max) { // bottom-up, 32 bpp BI_RGB, 40-byte header: what every CF_DIB reader takes
    CGImageRef im = rep.CGImage;                 // (AppKit's BMP is top-down, and BITMAPV5 for alpha)
    size_t w = im ? CGImageGetWidth(im) : 0, h = im ? CGImageGetHeight(im) : 0;
    if (!w || !h || w > 16384 || h > 16384 || 54 + (u64)w * h * 4 > (u64)max)
        return nil;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, w * 4, cs, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(cs);
    if (!ctx)
        return nil;
    CGContextSetRGBFillColor(ctx, 1, 1, 1, 1); // transparent areas paste as white, as Windows apps show them
    CGContextFillRect(ctx, CGRectMake(0, 0, w, h));
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), im);
    const u8 *px = CGBitmapContextGetData(ctx);
    size_t stride = CGBitmapContextGetBytesPerRow(ctx), row = w * 4, n = row * h;
    NSMutableData *d = [NSMutableData dataWithLength:54 + n];
    u8 *b = d.mutableBytes;
    u32 hdr[13] = {(u32)(54 + n), 0, 54, 40, (u32)w, (u32)h, 1 | 32u << 16, 0, (u32)n, 2835, 2835, 0, 0};
    b[0] = 'B', b[1] = 'M';
    memcpy(b + 2, hdr, sizeof hdr); // little-endian fields, as BMP wants
    for (size_t y = 0; y < h; y++) // memory row 0 is the top; a bottom-up BMP starts with the bottom row
        memcpy(b + 54 + y * row, px + (h - 1 - y) * stride, row);
    CGContextRelease(ctx);
    return d;
}
#endif
