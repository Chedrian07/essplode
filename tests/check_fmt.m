// SPDX-License-Identifier: GPL-3.0-only
#include "../src/render.m"

void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void pc_kick(void) {}
u64 host_ns(void) { return 0; }

static int fails;
#define T(x) do { if (!(x)) { fprintf(stderr, "check_fmt: %s:%d: %s\n", __FILE__, __LINE__, #x); fails++; } } while (0)
static int nearf(float a, float b) { float d = a - b; return (d < 0 ? -d : d) < 0.002f; }

static void flushcmd(void) {
    end_enc();
    flush_clears();
    if (cmd) {
        [cmd commit];
        [cmd waitUntilCompleted];
        cmd = nil;
    }
}
static Res *mkres(u32 fmt, u32 bind, u32 w, u32 h, u32 mips, u32 samples, u32 array) {
    Res *r = [Res new];
    r->d.dim = 3, r->d.format = fmt, r->d.width = w, r->d.height = h, r->d.depth = 1;
    r->d.mips = mips ? mips : 1, r->d.array = array ? array : 1, r->d.samples = samples ? samples : 1, r->d.bind = bind;
    return make(r) ? r : nil;
}
static RView *mkview(Res *r, u32 kind, u32 fmt, int dim) {
    RView *v = [RView new];
    v->r = r, v->kind = kind, v->format = fmt, v->dim = dim ? dim : 3, v->mip = 0, v->mips = 1, v->layer = 0, v->layers = 1;
    return v;
}
static void filltex(id<MTLTexture> t, const void *data, u32 bpr) {
    id<MTLBuffer> b = [dev newBufferWithLength:(NSUInteger)bpr * t.height options:MTLResourceStorageModeShared];
    memcpy(b.contents, data, (NSUInteger)bpr * t.height);
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
    [e copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:bpr sourceBytesPerImage:(NSUInteger)bpr * t.height sourceSize:MTLSizeMake(t.width, t.height, 1)
           toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
    [e endEncoding];
    [c commit];
    [c waitUntilCompleted];
}
static void readpx(id<MTLTexture> t, u32 x, u32 y, u8 *out) {
    id<MTLBuffer> o = [dev newBufferWithLength:64 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
    [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(x, y, 0) sourceSize:MTLSizeMake(1, 1, 1)
           toBuffer:o destinationOffset:0 destinationBytesPerRow:64 destinationBytesPerImage:64];
    [e endEncoding];
    [c commit];
    [c waitUntilCompleted];
    memcpy(out, o.contents, 16);
}
// one texel through a compute read; decl is the full texture argument, expr the value to store
static int rdtex(id<MTLTexture> t, const char *decl, const char *expr, int mode, float *fo, u32 *uo) {
    if (!t)
        return 0;
    NSString *src = [NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\nkernel void k(%s, device %s4 *o [[buffer(0)]]){{o[0]=%s;}}\n", decl, mode ? "uint" : "float", expr];
    NSError *e = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&e];
    if (!lib)
        return 0;
    NSError *pe = nil;
    id<MTLComputePipelineState> p = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"k"] error:&pe];
    if (!p)
        return 0;
    id<MTLBuffer> o = [dev newBufferWithLength:16 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> c = [queue commandBuffer];
    id<MTLComputeCommandEncoder> ce = [c computeCommandEncoder];
    [ce setComputePipelineState:p];
    [ce setTexture:t atIndex:0];
    [ce setBuffer:o offset:0 atIndex:0];
    [ce dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [ce endEncoding];
    [c commit];
    [c waitUntilCompleted];
    if (c.error)
        return 0;
    if (mode)
        memcpy(uo, o.contents, 16);
    else
        memcpy(fo, o.contents, 16);
    return 1;
}
static int rdf(id<MTLTexture> t, u32 x, u32 y, float *fo) {
    char expr[80];
    snprintf(expr, sizeof expr, "float4(t.read(uint2(%u,%u)))", x, y);
    return rdtex(t, "texture2d<float> t [[texture(0)]]", expr, 0, fo, nil);
}
static int rdu(id<MTLTexture> t, u32 x, u32 y, u32 *uo) {
    char expr[80];
    snprintf(expr, sizeof expr, "uint4(t.read(uint2(%u,%u)))", x, y);
    return rdtex(t, "texture2d<uint> t [[texture(0)]]", expr, 1, nil, uo);
}
static void table(void) {
    static const struct { u32 dx; MTLPixelFormat f, rt; u8 type, bytes; } want[] = {
        {1, MTLPixelFormatRGBA32Float, MTLPixelFormatRGBA32Float, 5, 16}, {2, MTLPixelFormatRGBA32Float, MTLPixelFormatRGBA32Float, 5, 16},
        {3, MTLPixelFormatRGBA32Uint, MTLPixelFormatRGBA32Uint, 4, 16}, {4, MTLPixelFormatRGBA32Sint, MTLPixelFormatRGBA32Sint, 3, 16},
        {9, MTLPixelFormatRGBA16Float, MTLPixelFormatRGBA16Float, 5, 8}, {10, MTLPixelFormatRGBA16Float, MTLPixelFormatRGBA16Float, 5, 8},
        {11, MTLPixelFormatRGBA16Unorm, MTLPixelFormatRGBA16Unorm, 5, 8}, {12, MTLPixelFormatRGBA16Uint, MTLPixelFormatRGBA16Uint, 4, 8},
        {13, MTLPixelFormatRGBA16Snorm, MTLPixelFormatRGBA16Snorm, 5, 8}, {14, MTLPixelFormatRGBA16Sint, MTLPixelFormatRGBA16Sint, 3, 8},
        {15, MTLPixelFormatRG32Float, MTLPixelFormatRG32Float, 5, 8}, {16, MTLPixelFormatRG32Float, MTLPixelFormatRG32Float, 5, 8},
        {17, MTLPixelFormatRG32Uint, MTLPixelFormatRG32Uint, 4, 8}, {18, MTLPixelFormatRG32Sint, MTLPixelFormatRG32Sint, 3, 8},
        {19, MTLPixelFormatDepth32Float_Stencil8, MTLPixelFormatDepth32Float_Stencil8, 5, 8},
        {20, MTLPixelFormatDepth32Float_Stencil8, MTLPixelFormatDepth32Float_Stencil8, 5, 8},
        {21, MTLPixelFormatDepth32Float_Stencil8, MTLPixelFormatDepth32Float_Stencil8, 5, 8},
        {22, MTLPixelFormatX32_Stencil8, MTLPixelFormatX32_Stencil8, 4, 8},
        {23, MTLPixelFormatRGB10A2Unorm, MTLPixelFormatRGB10A2Unorm, 5, 4}, {24, MTLPixelFormatRGB10A2Unorm, MTLPixelFormatRGB10A2Unorm, 5, 4},
        {25, MTLPixelFormatRGB10A2Uint, MTLPixelFormatRGB10A2Uint, 4, 4}, {26, MTLPixelFormatRG11B10Float, MTLPixelFormatRG11B10Float, 5, 4},
        {27, MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA8Unorm, 5, 4}, {28, MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA8Unorm, 5, 4},
        {29, MTLPixelFormatRGBA8Unorm_sRGB, MTLPixelFormatRGBA8Unorm_sRGB, 5, 4},
        {30, MTLPixelFormatRGBA8Uint, MTLPixelFormatRGBA8Uint, 4, 4}, {31, MTLPixelFormatRGBA8Snorm, MTLPixelFormatRGBA8Snorm, 5, 4},
        {32, MTLPixelFormatRGBA8Sint, MTLPixelFormatRGBA8Sint, 3, 4},
        {33, MTLPixelFormatRG16Float, MTLPixelFormatRG16Float, 5, 4}, {34, MTLPixelFormatRG16Float, MTLPixelFormatRG16Float, 5, 4},
        {35, MTLPixelFormatRG16Unorm, MTLPixelFormatRG16Unorm, 5, 4}, {36, MTLPixelFormatRG16Uint, MTLPixelFormatRG16Uint, 4, 4},
        {37, MTLPixelFormatRG16Snorm, MTLPixelFormatRG16Snorm, 5, 4}, {38, MTLPixelFormatRG16Sint, MTLPixelFormatRG16Sint, 3, 4},
        {39, MTLPixelFormatR32Float, MTLPixelFormatR32Float, 5, 4}, {40, MTLPixelFormatDepth32Float, MTLPixelFormatDepth32Float, 5, 4},
        {41, MTLPixelFormatR32Float, MTLPixelFormatR32Float, 5, 4}, {42, MTLPixelFormatR32Uint, MTLPixelFormatR32Uint, 4, 4},
        {43, MTLPixelFormatR32Sint, MTLPixelFormatR32Sint, 3, 4},
        {44, MTLPixelFormatDepth32Float_Stencil8, MTLPixelFormatDepth32Float_Stencil8, 5, 4},
        {45, MTLPixelFormatDepth32Float_Stencil8, MTLPixelFormatDepth32Float_Stencil8, 5, 4},
        {46, MTLPixelFormatDepth32Float_Stencil8, MTLPixelFormatDepth32Float_Stencil8, 5, 4},
        {47, MTLPixelFormatX32_Stencil8, MTLPixelFormatX32_Stencil8, 4, 4},
        {48, MTLPixelFormatRG8Unorm, MTLPixelFormatRG8Unorm, 5, 2}, {49, MTLPixelFormatRG8Unorm, MTLPixelFormatRG8Unorm, 5, 2},
        {50, MTLPixelFormatRG8Uint, MTLPixelFormatRG8Uint, 4, 2}, {51, MTLPixelFormatRG8Snorm, MTLPixelFormatRG8Snorm, 5, 2},
        {52, MTLPixelFormatRG8Sint, MTLPixelFormatRG8Sint, 3, 2},
        {53, MTLPixelFormatR16Float, MTLPixelFormatR16Float, 5, 2}, {54, MTLPixelFormatR16Float, MTLPixelFormatR16Float, 5, 2},
        {55, MTLPixelFormatDepth16Unorm, MTLPixelFormatDepth16Unorm, 5, 2}, {56, MTLPixelFormatR16Unorm, MTLPixelFormatR16Unorm, 5, 2},
        {57, MTLPixelFormatR16Uint, MTLPixelFormatR16Uint, 4, 2}, {58, MTLPixelFormatR16Snorm, MTLPixelFormatR16Snorm, 5, 2},
        {59, MTLPixelFormatR16Sint, MTLPixelFormatR16Sint, 3, 2},
        {60, MTLPixelFormatR8Unorm, MTLPixelFormatR8Unorm, 5, 1}, {61, MTLPixelFormatR8Unorm, MTLPixelFormatR8Unorm, 5, 1},
        {62, MTLPixelFormatR8Uint, MTLPixelFormatR8Uint, 4, 1}, {63, MTLPixelFormatR8Snorm, MTLPixelFormatR8Snorm, 5, 1},
        {64, MTLPixelFormatR8Sint, MTLPixelFormatR8Sint, 3, 1}, {65, MTLPixelFormatA8Unorm, MTLPixelFormatA8Unorm, 5, 1},
        {67, MTLPixelFormatRGB9E5Float, MTLPixelFormatRGB9E5Float, 5, 4},
        {70, MTLPixelFormatBC1_RGBA, 0, 5, 8}, {71, MTLPixelFormatBC1_RGBA, 0, 5, 8}, {72, MTLPixelFormatBC1_RGBA_sRGB, 0, 5, 8},
        {73, MTLPixelFormatBC2_RGBA, 0, 5, 16}, {74, MTLPixelFormatBC2_RGBA, 0, 5, 16}, {75, MTLPixelFormatBC2_RGBA_sRGB, 0, 5, 16},
        {76, MTLPixelFormatBC3_RGBA, 0, 5, 16}, {77, MTLPixelFormatBC3_RGBA, 0, 5, 16}, {78, MTLPixelFormatBC3_RGBA_sRGB, 0, 5, 16},
        {79, MTLPixelFormatBC4_RUnorm, 0, 5, 8}, {80, MTLPixelFormatBC4_RUnorm, 0, 5, 8}, {81, MTLPixelFormatBC4_RSnorm, 0, 5, 8},
        {82, MTLPixelFormatBC5_RGUnorm, 0, 5, 16}, {83, MTLPixelFormatBC5_RGUnorm, 0, 5, 16}, {84, MTLPixelFormatBC5_RGSnorm, 0, 5, 16},
        {85, MTLPixelFormatB5G6R5Unorm, MTLPixelFormatB5G6R5Unorm, 5, 2}, {86, MTLPixelFormatBGR5A1Unorm, MTLPixelFormatBGR5A1Unorm, 5, 2},
        {87, MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm, 5, 4}, {88, MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm, 5, 4},
        {90, MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm, 5, 4},
        {91, MTLPixelFormatBGRA8Unorm_sRGB, MTLPixelFormatBGRA8Unorm_sRGB, 5, 4},
        {92, MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm, 5, 4},
        {93, MTLPixelFormatBGRA8Unorm_sRGB, MTLPixelFormatBGRA8Unorm_sRGB, 5, 4},
        {94, MTLPixelFormatBC6H_RGBUfloat, 0, 5, 16}, {95, MTLPixelFormatBC6H_RGBUfloat, 0, 5, 16}, {96, MTLPixelFormatBC6H_RGBFloat, 0, 5, 16},
        {97, MTLPixelFormatBC7_RGBAUnorm, 0, 5, 16}, {98, MTLPixelFormatBC7_RGBAUnorm, 0, 5, 16}, {99, MTLPixelFormatBC7_RGBAUnorm_sRGB, 0, 5, 16},
        {115, MTLPixelFormatABGR4Unorm, 0, 5, 2},
    };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        Fmt f = format(want[i].dx);
        if (f.f != want[i].f || f.rt != want[i].rt || f.type != want[i].type || f.bytes != want[i].bytes) {
            fprintf(stderr, "check_fmt: DXGI %u maps to %u/%u type %u bytes %u, want %u/%u type %u bytes %u\n",
                    want[i].dx, (unsigned)f.f, (unsigned)f.rt, f.type, f.bytes, (unsigned)want[i].f, (unsigned)want[i].rt, want[i].type, want[i].bytes);
            fails++;
        }
    }
    static const u32 bad[] = {0, 5, 6, 7, 8, 66, 68, 69, 89, 100, 101, 114, 116, 200};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++)
        T(format(bad[i]).f == 0);
    MTLTextureSwizzle c[4];
    T(!swz_channels(91, SFV_SRV, 0, c));
    T(!swz_channels(93, SFV_RTV, 0, c));
    T(swz_channels(93, SFV_SRV, 0, c) == 1 && c[0] == MTLTextureSwizzleRed &&
      c[1] == MTLTextureSwizzleGreen && c[2] == MTLTextureSwizzleBlue && c[3] == MTLTextureSwizzleOne);
    T(swz_channels(88, SFV_SRV, 4 << 8, c) == 1 && c[0] == MTLTextureSwizzleOne);
    T(castable(92, 93) && castable(97, 99) && !castable(92, 91));
    T(display_format(format(91).f) == format(87).f && display_format(format(29).f) == format(28).f);
    // casts Metal aborts on must be refused, casts it allows must pass
    T(castable(27, 29) && castable(27, 28) && castable(90, 91) && castable(70, 72) && castable(79, 81) && castable(94, 96));
    T(castable(45, 47) && castable(20, 22) && !castable(28, 87) && !castable(27, 41));
    T(!castable(70, 80) && !castable(39, 40) && !castable(53, 55) && !castable(27, 40) && !castable(71, 98));
}

static u8 *lin_memory(Res *r) { // plain memory behind r, through the aperture
    static CPU c;
    static u8 *ram;
    if (!ram)
        ram = calloc(1, 1 << 20);
    c.ram = ram, c.ramsize = 1 << 20, cpu = &c;
    gart[0] = 2;
    r->lin = 1, r->addr = SF_APERTURE_BASE;
    return ram + 0x2000;
}
static void pixels(void) {
    float fo[4];
    u32 uo[4];
    u8 px[16];
    // typeless RGBA8: one storage, sRGB and linear views
    {
        Res *r = mkres(27, 0x28, 1, 1, 1, 1, 1);
        T(r != nil);
        if (r) {
            u8 d[4] = {128, 64, 32, 255};
            filltex(r->t, d, 4);
            T(rdf(view_texture(mkview(r, SFV_SRV, 28, 3), 3), 0, 0, fo) && nearf(fo[0], 128 / 255.0f) && nearf(fo[1], 64 / 255.0f) && fo[3] == 1);
            T(rdf(view_texture(mkview(r, SFV_SRV, 29, 3), 3), 0, 0, fo) && nearf(fo[0], 0.2159f) && nearf(fo[1], 0.0513f) && nearf(fo[2], 0.0144f) && fo[3] == 1);
            T(rdu(view_texture(mkview(r, SFV_SRV, 30, 3), 3), 0, 0, uo) && uo[0] == 128 && uo[1] == 64 && uo[2] == 32 && uo[3] == 255);
            id<MTLTexture> rt = view_texture(mkview(r, SFV_RTV, 29, 0), 0);
            T(rt && rt.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB);
        }
    }
    // Presentation must preserve the encoded bytes across scaling and channel conversion.
    {
        Res *src = mkres(29, 0x28, 1, 1, 1, 1, 1), *dst = mkres(87, 0x28, 2, 2, 1, 1, 1);
        T(src && dst);
        if (src && dst) {
            filltex(src->t, (u8[]){128, 64, 32, 255}, 4);
            blt(src, dst, (u32[]){0, 0, 1, 1, 0, 0, 2, 2}, NULL, 0);
            flushcmd();
            readpx(dst->t, 1, 1, px);
            T(px[0] == 32 && px[1] == 64 && px[2] == 128 && px[3] == 255);
        }
    }
    // The same into memory: red and blue change places, only inside the rectangles, and equal formats keep their bytes.
    for (int f = 0; f < 3; f++) {
        static const u32 from[] = {28, 29, 87};
        Res *src = mkres(from[f], 0x28, 4, 4, 1, 1, 1), *dst = mkres(87, 0x28, 4, 4, 1, 1, 1);
        T(src && dst);
        if (src && dst) {
            u8 d[64];
            for (int i = 0; i < 16; i++)
                d[i * 4] = 128, d[i * 4 + 1] = 64, d[i * 4 + 2] = 32, d[i * 4 + 3] = 255;
            filltex(src->t, d, 16);
            u8 *m = lin_memory(dst);
            memset(m, 0xaa, 4096);
            blt(src, dst, (u32[]){0, 0, 4, 4, 0, 0, 4, 4}, (u32[]){1, 1, 3, 2, 3, 3, 4, 4}, 2);
            u64 at = serial;
            wait_for(at);
            u32 p, q;
            sf_layout(&dst->d, 0, &p, &q);
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++) {
                    int in = (y == 1 && (x == 1 || x == 2)) || (y == 3 && x == 3);
                    u8 *c = m + y * p + x * 4;
                    T(in ? c[0] == (f == 2 ? 128 : 32) && c[1] == 64 && c[2] == (f == 2 ? 32 : 128) && c[3] == 255 : c[0] == 0xaa && c[2] == 0xaa);
                }
        }
    }
    for (u32 i = 0, bad = 0; i < 1 << 24; i += 256) { // each of the 24-bit depths survives being a float
        u32 v[256], w[256];
        float z[256];
        u8 st[256];
        for (u32 k = 0; k < 256; k++)
            v[k] = (i + k) | k << 24;
        split_zs(45, (u8 *)v, z, st, 256), join_zs(45, (u8 *)w, z, st, 256);
        if (memcmp(v, w, sizeof v) && !bad++)
            T(!"a 24-bit depth changed");
    }
    // Depth and stencil share a texel in memory: both ways, whole and in part, with rows longer than their texels.
    for (int f = 0; f < 2; f++) {
        u32 fmt = f ? 20 : 45, n = f ? 8 : 4, p, q;
        Res *t = mkres(fmt, 0x40, 5, 3, 1, 1, 1), *l = mkres(fmt, 0, 5, 3, 1, 1, 1);
        T(t && l);
        if (!t || !l)
            continue;
        u8 *m = lin_memory(l), was[1024];
        sf_layout(&l->d, 0, &p, &q);
        memset(m, 0xaa, 1024);
        for (u32 y = 0; y < 3; y++)
            for (u32 x = 0; x < 5; x++) {
                u32 i = y * 5 + x, *v = (u32 *)(m + y * p + x * n), s = 0x11 * i + 1;
                float z = (float)i / 14;
                if (f)
                    memcpy(v, &z, 4), v[1] = s;
                else
                    v[0] = (i == 14 ? 0xffffff : i == 1 ? 1 : i * 1198372) | s << 24;
            }
        memcpy(was, m, 1024);
        copy(t, 0, 0, 0, 0, l, 0, 0, 0, 0, 0, 0, 0);
        u64 at = serial;
        wait_for(at);
        for (u32 y = 0; y < 3; y++)
            memset(m + y * p, 0, 5 * n);
        copy(l, 0, 0, 0, 0, t, 0, 0, 0, 0, 0, 0, 0);
        at = serial;
        wait_for(at);
        T(!memcmp(m, was, 1024)); // every bit, also between the rows
        memset(m, 0xaa, 1024);
        copy(l, 0, 1, 1, 0, t, 0, 2, 0, 0, 2, 2, 1);
        at = serial;
        wait_for(at);
        for (u32 y = 0; y < 3; y++)
            for (u32 x = 0; x < 5; x++) {
                int in = y >= 1 && x >= 1 && x < 3;
                T(in ? !memcmp(m + y * p + x * n, was + (y - 1) * p + (x + 1) * n, n) : m[y * p + x * n] == 0xaa);
            }
        add_clear(t->t, -1, 3, (double[]){0.5, 0x5a, 0, 0});
        copy(l, 0, 0, 0, 0, t, 0, 0, 0, 0, 0, 0, 0);
        at = serial;
        wait_for(at);
        // the other layout, with texels of another size, is refused both ways
        Res *o = mkres(f ? 45 : 20, 0x40, 5, 3, 1, 1, 1);
        T(o != nil);
        if (o) {
            memcpy(was, m, 1024);
            add_clear(o->t, -1, 3, (double[]){0.25, 1, 0, 0});
            copy(l, 0, 0, 0, 0, o, 0, 0, 0, 0, 0, 0, 0);
            copy(o, 0, 0, 0, 0, l, 0, 0, 0, 0, 0, 0, 0);
            at = serial;
            wait_for(at);
            T(!memcmp(m, was, 1024));
        }
        T(f ? ((u32 *)m)[0] == 0x3f000000 && ((u32 *)m)[1] == 0x5a : *(u32 *)m == 0x5a800000);
    }
    // Shaders find the stencil of a depth texture in the second channel.
    for (int f = 0; f < 2; f++)
        for (int k = 0; k < 3; k++) { // plain, one slice of an array, smoothed
            u32 fmt = f ? 20 : 45;
            Res *r = mkres(f ? 19 : 44, 0x48, 4, 4, 1, k == 2 ? 4 : 1, k == 1 ? 3 : 1);
            T(r != nil);
            if (!r)
                continue;
            RView *d = mkview(r, SFV_DSV, fmt, 0), *s = mkview(r, SFV_SRV, fmt + 2, 0);
            d->layer = s->layer = k == 1 ? 2 : 0;
            add_clear(view_texture(d, 0), -1, 3, (double[]){0.5, 0x5a, 0, 0});
            flushcmd();
            static const char *decl[] = {"texture2d<uint> t [[texture(0)]]", "texture2d_array<uint> t [[texture(0)]]", "texture2d_ms<uint> t [[texture(0)]]"};
            static const char *expr[] = {"t.read(uint2(1,2))", "t.read(uint2(1,2),0)", "t.read(uint2(1,2),3)"};
            static const u8 dim[] = {3, 8, 4};
            T(rdtex(view_texture(s, dim[k]), decl[k], expr[k], 1, nil, uo) && uo[1] == 0x5a && uo[2] == 0 && uo[3] == 1);
        }
    // BGRA sRGB sampling order and writing
    {
        Res *r = mkres(90, 0x28, 4, 4, 1, 1, 1);
        T(r != nil);
        if (r) {
            u8 d[64];
            for (int i = 0; i < 16; i++)
                d[i * 4] = 32, d[i * 4 + 1] = 64, d[i * 4 + 2] = 128, d[i * 4 + 3] = 255; // B,G,R,A
            filltex(r->t, d, 16);
            T(rdf(view_texture(mkview(r, SFV_SRV, 91, 3), 3), 0, 0, fo) && nearf(fo[0], 0.2159f) && nearf(fo[1], 0.0513f) && nearf(fo[2], 0.0144f));
            id<MTLTexture> rt = view_texture(mkview(r, SFV_RTV, 91, 0), 0);
            T(rt != nil);
            if (rt) {
                NSError *e = nil;
                id<MTLLibrary> lib = [dev newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\nvertex float4 v(uint i[[vertex_id]]){return float4(i&1?1:-1,i&2?1:-1,0,1);}\nfragment float4 f(){return float4(0.5,0.25,0.125,1);}\n" options:nil error:&e];
                MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
                pd.vertexFunction = [lib newFunctionWithName:@"v"], pd.fragmentFunction = [lib newFunctionWithName:@"f"];
                pd.colorAttachments[0].pixelFormat = rt.pixelFormat;
                id<MTLRenderPipelineState> p = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
                T(p != nil);
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.colorAttachments[0].texture = rt, rp.colorAttachments[0].loadAction = MTLLoadActionClear, rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLCommandBuffer> c = [queue commandBuffer];
                id<MTLRenderCommandEncoder> re = [c renderCommandEncoderWithDescriptor:rp];
                if (p) {
                    [re setRenderPipelineState:p];
                    [re drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
                [re endEncoding];
                [c commit];
                [c waitUntilCompleted];
                readpx(r->t, 0, 0, px);
                T(px[0] == 99 && px[1] == 137 && px[2] == 188 && px[3] == 255); // linear .5/.25/.125 encoded, stored B,G,R
            }
        }
    }
    // clear of an sRGB target: the colour given is linear, bytes come out encoded
    {
        Res *r = mkres(29, 0x28, 4, 4, 1, 1, 1);
        T(r != nil);
        if (r) {
            add_clear(view_texture(mkview(r, SFV_RTV, 29, 0), 0), -1, 0, (double[]){0.5, 0.25, 0.125, 1});
            flushcmd();
            readpx(r->t, 0, 0, px);
            T(px[0] == 188 && px[1] == 137 && px[2] == 99 && px[3] == 255);
        }
    }
    // X8 reads alpha as 1, in textures and in typed buffers; ABGR4 reads in RGBA order
    {
        Res *r = mkres(88, 0x28, 1, 1, 1, 1, 1);
        T(r != nil);
        if (r) {
            u8 d[4] = {10, 80, 200, 99};
            filltex(r->t, d, 4);
            T(rdf(view_texture(mkview(r, SFV_SRV, 88, 3), 3), 0, 0, fo) && fo[3] == 1 && nearf(fo[0], 200 / 255.0f));
        }
        Res *b = [Res new];
        b->d.dim = 1, b->d.format = 88, b->d.width = 4, b->d.height = b->d.depth = b->d.mips = b->d.array = b->d.samples = 1;
        T(make(b));
        if (b && b->s) {
            u8 d[4] = {10, 80, 200, 99};
            memcpy(bytes(b->s), d, 4);
            RView *v = mkview(b, SFV_SRV, 88, 1);
            T(rdtex(view_texture(v, 1), "texture_buffer<float> t [[texture(0)]]", "t.read(0u)", 0, fo, NULL) && fo[3] == 1 && nearf(fo[0], 200 / 255.0f));
        }
        Res *a = mkres(115, 0x08, 1, 1, 1, 1, 1);
        T(a != nil);
        if (a) {
            u16 d = (15u << 12) | (0u << 8) | (8u << 4) | 15u; // A,R,G,B nibbles as DXGI B4G4R4A4 packs them
            filltex(a->t, &d, sizeof d);
            T(rdf(view_texture(mkview(a, SFV_SRV, 115, 3), 3), 0, 0, fo) && nearf(fo[0], 0) && nearf(fo[1], 8 / 15.0f) && nearf(fo[2], 1) && fo[3] == 1);
        }
    }
    // a depth view of a colour texture, and the wrong BC family, are refused rather than aborting in Metal
    {
        Res *r = mkres(39, 0x28, 1, 1, 1, 1, 1);
        T(r != nil);
        if (r) {
            T(view_texture(mkview(r, SFV_SRV, 41, 3), 3) != nil);
            T(view_texture(mkview(r, SFV_DSV, 40, 0), 0) == nil);
        }
        Res *bc = mkres(70, 0x08, 4, 4, 1, 1, 1);
        T(bc != nil);
        if (bc) {
            T(view_texture(mkview(bc, SFV_SRV, 72, 3), 3) != nil);
            T(view_texture(mkview(bc, SFV_SRV, 80, 3), 3) == nil);
        }
        Res *ms = mkres(27, 0x28, 4, 4, 1, 4, 1);
        T(ms != nil);
        if (ms) {
            id<MTLTexture> v = view_texture(mkview(ms, SFV_SRV, 29, 4), 4);
            T(v && v.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB);
        }
    }
    // depth-only storage must be creatable (no PixelFormatView usage: it has no other view, and would lose compression),
    // and depth-stencil storage must give its stencil view
    {
        Res *d32 = mkres(40, 0x48, 4, 4, 1, 1, 1);
        T(d32 != nil && d32->t.pixelFormat == MTLPixelFormatDepth32Float);
        if (d32)
            T(view_texture(mkview(d32, SFV_DSV, 40, 0), 0) != nil);
        Res *d16 = mkres(55, 0x48, 4, 4, 1, 1, 1);
        T(d16 != nil && d16->t.pixelFormat == MTLPixelFormatDepth16Unorm);
        if (d16)
            T(view_texture(mkview(d16, SFV_DSV, 55, 0), 0) != nil);
        Res *ds = mkres(44, 0x48, 4, 4, 1, 1, 1);
        T(ds != nil && ds->t.pixelFormat == MTLPixelFormatDepth32Float_Stencil8);
        if (ds) {
            id<MTLTexture> v = view_texture(mkview(ds, SFV_SRV, 47, 3), 3);
            T(v && v.pixelFormat == MTLPixelFormatX32_Stencil8);
        }
    }
}

static void snapshot(void) {
    allocs = [NSMutableDictionary dictionary];
    ctxs = [NSMutableDictionary dictionary];
    pipes = [NSMutableDictionary dictionary];
    Ctx *c = [Ctx new];
    c->num = 7, c->dirty = D_FULL, c->queries = [NSMutableArray array], c->statistics = [NSMutableArray array];
    ctxs[@7] = c, g = c;
    T(command(SFC_RESOURCE, (u32[]){10, ~0u, 3, 28, 4, 2, 1, 1, 1, 1, 0x28, 0, 0}, 13, 0, 0));
    Res *r = typed(10, [Res class]);
    T(r && r->t);
    u8 px[32];
    for (int i = 0; i < 32; i++)
        px[i] = (u8)(i * 7 + 3);
    filltex(r->t, px, 16);
    T(command(SFC_VIEW, (u32[]){11, 10, SFV_SRV, 0, 3, 0, 1, 0, 1, 0}, 10, 0, 0));
    RView *v = typed(11, [RView class]);
    T(v && v->r == r);
    T(command(SFC_RESOURCE, (u32[]){12, ~0u, 1, 28, 64, 1, 1, 1, 1, 0x28, 0, 0, 0}, 13, 0, 0));
    Res *b = typed(12, [Res class]);
    T(b && b->s);
    for (int i = 0; i < 64; i++)
        ((u8 *)bytes(b->s))[i] = (u8)(0x80 + i);
    T(command(SFC_SAMPLER, (u32[]){20, 0x55, 2, 2, 2, 0, 1, 0, 0, 0, 0, 0, 0, 1}, 14, 0, 0));
    T(command(SFC_SET_SAMPLER, (u32[]){0, 0, 20}, 3, 0, 0));
    T(command(SFC_DEPTH, (u32[]){21, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 15, 0, 0));
    T(command(SFC_SET_DEPTH, (u32[]){21, 5}, 2, 0, 0));
    union { float f; u32 u; } z = {0}, one = {1}, w = {64}, h = {32};
    T(command(SFC_SET_VIEWPORT, (u32[]){1, z.u, z.u, w.u, h.u, z.u, one.u}, 7, 0, 0));
    T(command(SFC_SET_SCISSOR, (u32[]){1, 1, 2, 4, 4}, 5, 0, 0));
    T(command(SFC_QUERY, (u32[]){30, 1}, 2, 0, 0));
    // allocation imported by handle, linear metadata, UAV counter, shaders and query parts
    RAlloc *ra = [RAlloc new];
    memset(&ra->a, 0, sizeof ra->a);
    ra->a.magic = SF_MAGIC, ra->a.id = 99, ra->a.kind = SFK_TEXTURE, ra->a.flags = SFA_SHARED;
    ra->a.d = (SfDesc){.dim = 1, .format = 28, .width = 48, .height = 1, .depth = 1, .mips = 1, .array = 1, .samples = 1, .bind = 0x28};
    ra->a.pitch = 48, ra->a.size = 48;
    allocs[@99] = ra;
    RAlloc *rl = [RAlloc new];
    memset(&rl->a, 0, sizeof rl->a);
    rl->a.magic = SF_MAGIC, rl->a.id = 100, rl->a.kind = SFK_LINEAR, rl->a.flags = SFA_CPU | SFA_SHARED;
    rl->a.d = (SfDesc){.dim = 1, .format = 28, .width = 128, .height = 1, .depth = 1, .mips = 1, .array = 1, .samples = 1, .bind = 0x28};
    rl->a.pitch = 128, rl->a.size = 128;
    allocs[@100] = rl;
    SfRef ref = {.id = 99};
    T(command(SFC_RESOURCE, (u32[]){50, 0}, 3, &ref, 1));
    Res *ar = typed(50, [Res class]);
    T(ar && ar->alloc == 99 && ar->s && ra->r == ar);
    for (int i = 0; i < 48; i++)
        ((u8 *)bytes(ar->s))[i] = (u8)(i ^ 0x5a);
    T(command(SFC_VIEW, (u32[]){13, 12, SFV_UAV, 0, 1, 0, 1, 0, 1, 0}, 10, 0, 0));
    RView *uv = typed(13, [RView class]);
    T(uv != nil);
    uv->count = store(16, 1);
    memcpy(bytes(uv->count), (u32[]){7, 8, 9, 10}, 16);
    Shader9 *s9 = [Shader9 new];
    s9->num = 77, s9->info.pixel = 1, s9->info.color = 3;
    s9->code = [NSData dataWithBytes:(u8[]){1, 2, 3, 4, 5, 6, 7, 8} length:8];
    s9->variants = [NSMutableDictionary dictionary];
    set_object(22, s9);
    u32 code[] = {0x10050, 0, 0x04000059, 0x208e46, 0, 2, 0x06000036, 0x1020f2, 0, 0x208e46, 0, 0,
                  0x06000036, 0x1020f2, 1, 0x208e46, 0, 1, 0x0100003e};
    code[1] = sizeof code / 4;
    g->blob = [NSMutableData dataWithBytes:code length:sizeof code];
    T(command(SFC_SHADER, (u32[]){40, SM_VS, 0, code[1]}, 4, 0, 0));
    Shader *sh = typed(40, [Shader class]);
    T(sh && sh->words == code[1] && sh->info.stage == SM_VS);
    RState *qobj = typed(30, [RState class]);
    vis = store(32768, 1), visn = 1;
    memcpy(bytes(vis), (u64[]){0x1122334455667788ull}, 8);
    [qobj->parts addObject:@[vis, @0]];
    Store *ps = store(32, 0);
    memset(bytes(ps), 0x3c, 32);
    [qobj->parts addObject:ps];
    [c->queries addObject:qobj];
    // 3D texture with two mips, array texture with two layers and two mips, and MSAA colour
    T(command(SFC_RESOURCE, (u32[]){15, ~0u, 4, 28, 2, 2, 2, 2, 1, 1, 0x28, 0, 0}, 13, 0, 0));
    Res *tr = typed(15, [Res class]);
    T(tr && tr->t);
    unsigned ap, aq;
    u64 t3 = (u64)sf_layout(&tr->d, 2, &ap, &aq);
    u8 *d3 = calloc(1, (size_t)t3);
    for (u32 sub = 0; sub < 2; sub++) {
        unsigned pch, sl;
        u64 at = (u64)sf_layout(&tr->d, sub, &pch, &sl);
        u32 m = sub % tr->d.mips, w = sf_mip(tr->d.width, m), h = sf_mip(tr->d.height, m), z = sf_mip(tr->d.depth, m);
        for (u32 k = 0; k < z; k++)
            for (u32 y = 0; y < h; y++)
                for (u32 x = 0; x < w * 4; x++)
                    d3[at + (u64)k * sl + y * pch + x] = (u8)((sub * 31 + k * 17 + y * 7 + x) ^ 0x5a);
    }
    T(t3 > 0 && render_tex_write(tr, d3, t3));
    T(command(SFC_RESOURCE, (u32[]){16, ~0u, 3, 28, 2, 2, 1, 2, 2, 1, 0x28, 0, 0}, 13, 0, 0));
    Res *ta = typed(16, [Res class]);
    T(ta && ta->t);
    u64 t2 = (u64)sf_layout(&ta->d, 4, &ap, &aq);
    u8 *d2 = calloc(1, (size_t)t2);
    for (u32 sub = 0; sub < 4; sub++) {
        unsigned pch, sl;
        u64 at = (u64)sf_layout(&ta->d, sub, &pch, &sl);
        u32 m = sub % ta->d.mips, w = sf_mip(ta->d.width, m), h = sf_mip(ta->d.height, m);
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w * 4; x++)
                d2[at + y * pch + x] = (u8)((sub * 43 + y * 11 + x) ^ 0x3c);
    }
    T(t2 > 0 && render_tex_write(ta, d2, t2));
    T(command(SFC_RESOURCE, (u32[]){17, ~0u, 3, 28, 4, 4, 1, 1, 1, 4, 0x28, 0, 0}, 13, 0, 0));
    Res *tm = typed(17, [Res class]);
    T(tm && tm->t && tm->t.sampleCount == 4);
    add_clear(tm->t, -1, 0, (double[]){.25, .5, .75, 1});
    flushcmd();
    T(command(SFC_RESOURCE, (u32[]){18, ~0u, 3, 45, 4, 4, 1, 1, 1, 1, 0x40, 0, 0}, 13, 0, 0));
    Res *td = typed(18, [Res class]);
    T(td && td->t && is_depth(td->t.pixelFormat));
    add_clear(td->t, -1, 3, (double[]){.25, 7});
    flushcmd();
    u64 tdd = render_tex_size(td);
    u8 *dds = malloc((size_t)tdd);
    T(tdd == 128 && render_tex_read(td, dds, tdd) && dds[0] == 0 && dds[1] == 0 && dds[2] == 0x80 && dds[3] == 0x3e && dds[16] == 0 && dds[18] == 0x80 && dds[19] == 0x3e && dds[64] == 7 && dds[80] == 7);
    T(command(SFC_RESOURCE, (u32[]){19, ~0u, 3, 70, 8, 8, 1, 1, 1, 1, 0, 0, 0}, 13, 0, 0));
    Res *tc = typed(19, [Res class]);
    T(tc && tc->t && tc->t.pixelFormat == MTLPixelFormatBC1_RGBA);
    u64 tbc = (u64)sf_layout(&tc->d, 1, &ap, &aq);
    u8 *dbc = malloc((size_t)tbc);
    for (u64 i = 0; i < tbc; i++)
        dbc[i] = (u8)(i * 37 + 9);
    T(tbc == 32 && render_tex_write(tc, dbc, tbc));
    // D24_UNORM_S8_UINT: depth and stencil planes must not overlap, in rows or at the end
    T(command(SFC_RESOURCE, (u32[]){23, ~0u, 3, 45, 6, 4, 1, 1, 1, 1, 0x40, 0, 0}, 13, 0, 0));
    Res *t24r = typed(23, [Res class]);
    T(t24r && t24r->t && is_depth(t24r->t.pixelFormat) && has_stencil(t24r->t.pixelFormat));
    u64 t24 = t24r ? render_tex_size(t24r) : 0;
    u32 dp24 = SF_ALIGN_PITCH(4 * 6), sp24 = SF_ALIGN_PITCH(6);
    u8 *d24 = calloc(1, (size_t)(t24 ? t24 : 1));
    for (u32 y = 0; y < 4; y++)
        for (u32 x = 0; x < 6; x++) {
            u32 i = y * 6 + x;
            float fv = (float)(i + 1) / 25.0f * 0.9f;
            memcpy(d24 + (size_t)y * dp24 + x * 4, &fv, 4);
            d24[(size_t)dp24 * 4 + (size_t)y * sp24 + x] = (u8)(i * 7 + 11);
        }
    T(t24 == (u64)dp24 * 4 + (u64)sp24 * 4 && render_tex_write(t24r, d24, t24));
    if (t24r && t24r->t) {
        u8 *o24 = calloc(1, (size_t)t24);
        T(render_tex_read(t24r, o24, t24));
        for (u32 y = 0; y < 4; y++)
            for (u32 x = 0; x < 6; x++) {
                T(!memcmp(o24 + (size_t)y * dp24 + x * 4, d24 + (size_t)y * dp24 + x * 4, 4));
                T(o24[(size_t)dp24 * 4 + (size_t)y * sp24 + x] == d24[(size_t)dp24 * 4 + (size_t)y * sp24 + x]);
            }
        free(o24);
    }
    char path[] = "build/snap_fmtXXXXXX";
    int fd = mkstemp(path);
    T(fd >= 0);
    if (fd >= 0)
        close(fd);
    Snap *sp = snap_create(path);
    T(sp != nil);
    if (!sp)
        return;
    render_save(sp);
    T(!snap_close(sp));
    sp = snap_open(path);
    T(sp != nil);
    if (!sp)
        return;
    render_load(sp);
    snap_close(sp);
    unlink(path);
    Ctx *c2 = ctxs[@7];
    T(c2 && g == c2 && c2->dirty);
    Res *r2 = typed(10, [Res class]);
    T(r2 && r2->t && !memcmp(&r2->d, &r->d, sizeof r->d));
    u8 got[16];
    if (r2 && r2->t) {
        readpx(r2->t, 2, 1, got);
        T(!memcmp(got, px + 2 * 4 + 1 * 16, 4));
        readpx(r2->t, 0, 0, got);
        T(!memcmp(got, px, 4));
    }
    RView *v2 = typed(11, [RView class]);
    T(v2 && v2->r == r2 && v2->kind == SFV_SRV && v2->format == r2->d.format);
    Res *b2 = typed(12, [Res class]);
    T(b2 && b2->s && !memcmp(bytes(b2->s), bytes(b->s), 64));
    RState *sm = typed(20, [RState class]);
    T(sm && sm->op == SFC_SAMPLER && sm->m && c2->samp[0][0] == sm);
    RState *dp = typed(21, [RState class]);
    T(dp && dp->op == SFC_DEPTH && dp->m && c2->depth == dp && c2->stref == 5);
    T(c2->nvp == 1 && c2->vp[0].width == 64 && c2->nsc == 1 && c2->sc[0].width == 3);
    RState *q = typed(30, [RState class]);
    T(q && q->op == SFC_QUERY && q->w[0] == 1 && q->parts.count == 2 && c2->queries.count == 1 && c2->queries[0] == q);
    T(vis && visn == 1 && ((u64 *)bytes(vis))[0] == 0x1122334455667788ull);
    if (q && q->parts.count == 2) {
        T([q->parts[0] isKindOfClass:[NSArray class]] && [q->parts[1] isKindOfClass:[Store class]]);
        for (int k = 0; k < 32; k++)
            T(((u8 *)bytes((Store *)q->parts[1]))[k] == 0x3c);
    }
    RAlloc *ra2 = allocs[@99];
    Res *ar2 = typed(50, [Res class]);
    T(ra2 && ra2->a.magic == SF_MAGIC && ra2->a.id == 99 && ra2->a.kind == SFK_TEXTURE && ra2->a.flags == SFA_SHARED && ra2->a.pitch == 48 && ra2->a.size == 48);
    T(ra2 && ra2->r == ar2 && ar2 && ar2->alloc == 99 && ar2->s);
    if (ar2 && ar2->s)
        for (int i = 0; i < 48; i++)
            T(((u8 *)bytes(ar2->s))[i] == (u8)(i ^ 0x5a));
    RAlloc *rl2 = allocs[@100];
    T(rl2 && rl2->a.kind == SFK_LINEAR && rl2->a.flags == (SFA_CPU | SFA_SHARED) && rl2->a.size == 128 && rl2->r == nil);
    RView *uv2 = typed(13, [RView class]);
    T(uv2 && uv2->count && !memcmp(bytes(uv2->count), (u32[]){7, 8, 9, 10}, 16));
    Shader9 *s92 = typed(22, [Shader9 class]);
    T(s92 && s92->num == 77 && s92->code.length == 8 && !memcmp(s92->code.bytes, (u8[]){1, 2, 3, 4, 5, 6, 7, 8}, 8) && s92->info.pixel == 1 && s92->info.color == 3);
    Shader *sh2 = typed(40, [Shader class]);
    T(sh2 && sh2->words == code[1] && sh2->stage == SM_VS && sh2->code && !memcmp(sh2->code, sh->code, code[1] * 4) && sh2->info.stage == SM_VS);
    Res *tr2 = typed(15, [Res class]);
    T(tr2 && tr2->t && tr2->d.mips == 2 && tr2->d.dim == 4);
    if (tr2 && tr2->t) {
        u8 *o = malloc((size_t)t3);
        T(render_tex_read(tr2, o, t3) && !memcmp(o, d3, (size_t)t3));
        free(o);
    }
    Res *ta2 = typed(16, [Res class]);
    T(ta2 && ta2->t && ta2->d.mips == 2 && ta2->d.array == 2);
    if (ta2 && ta2->t) {
        u8 *o = malloc((size_t)t2);
        T(render_tex_read(ta2, o, t2) && !memcmp(o, d2, (size_t)t2));
        free(o);
    }
    free(d3);
    free(d2);
    Res *tm2 = typed(17, [Res class]);
    T(tm2 && tm2->t && tm2->t.sampleCount == 4);
    if (tm2 && tm2->t) {
        u8 *o = malloc((size_t)sf_layout(&tm2->d, 1, &ap, &aq));
        T(render_msaa_read(tm2, o, (u64)sf_layout(&tm2->d, 1, &ap, &aq)));
        T(abs((int)o[0] - 64) <= 1 && abs((int)o[1] - 128) <= 1 && abs((int)o[2] - 191) <= 1 && o[3] == 255);
        u8 first = o[0];
        T(render_msaa_read(tm2, o, (u64)sf_layout(&tm2->d, 1, &ap, &aq)) && o[0] == first); // the live MSAA texture survives a read
        free(o);
    }
    Res *td2 = typed(18, [Res class]);
    T(td2 && td2->t && td2->t.pixelFormat == td->t.pixelFormat);
    if (td2 && td2->t) {
        u8 *o = malloc((size_t)tdd);
        T(render_tex_read(td2, o, tdd));
        for (u32 y = 0; y < 4; y++)
            for (u32 x = 0; x < 4; x++) {
                T(!memcmp(o + y * 16 + x * 4, dds + y * 16 + x * 4, 4));
                T(o[64 + y * 16 + x] == dds[64 + y * 16 + x]);
            }
        free(o);
    }
    free(dds);
    Res *t242 = typed(23, [Res class]);
    T(t242 && t242->t && t242->t.pixelFormat == t24r->t.pixelFormat);
    if (t242 && t242->t) {
        u8 *o = calloc(1, (size_t)t24);
        T(render_tex_read(t242, o, t24));
        for (u32 y = 0; y < 4; y++)
            for (u32 x = 0; x < 6; x++) {
                T(!memcmp(o + (size_t)y * dp24 + x * 4, d24 + (size_t)y * dp24 + x * 4, 4));
                T(o[(size_t)dp24 * 4 + (size_t)y * sp24 + x] == d24[(size_t)dp24 * 4 + (size_t)y * sp24 + x]);
            }
        free(o);
    }
    free(d24);
    Res *tc2 = typed(19, [Res class]);
    T(tc2 && tc2->t && tc2->t.pixelFormat == MTLPixelFormatBC1_RGBA);
    if (tc2 && tc2->t) {
        u8 *o = malloc((size_t)tbc);
        T(render_tex_read(tc2, o, tbc) && !memcmp(o, dbc, (size_t)tbc));
        free(o);
    }
    free(dbc);
}
static void loadfile(char *path) {
    Snap *sp = snap_open(path);
    T(sp != nil);
    if (!sp)
        return;
    render_load(sp);
    snap_close(sp);
    unlink(path);
}
static void hostile(void) {
    // a bogus screen offset, an absurd visn and nobjs: all refused or clamped, nothing crashes
    {
        char path[] = "build/snap_badXXXXXX";
        int fd = mkstemp(path);
        T(fd >= 0);
        if (fd >= 0)
            close(fd);
        Snap *sp = snap_create(path);
        T(sp != nil);
        if (!sp)
            return;
        SRender rv = {0};
        rv.serial = 1, rv.vis_present = 1, rv.visn = ~0u, rv.nobjs = ~0u;
        rv.screen_valid = 1, rv.screen_off = 0x40000000ull, rv.screen_w = 800, rv.screen_h = 600, rv.screen_pitch = 3200;
        SNAP_PUT(sp, "gpu.render", rv);
        T(!snap_close(sp));
        loadfile(path);
        T(!scr.p && !scr.w && !scr.h && !scr.pitch);
        T(visn <= 4096);
    }
    // a page-aligned offset inside a big enough RAM window is accepted; an unaligned one is not
    if (cpu) {
        u64 saved_ramsize = cpu->ramsize;
        cpu->ramsize = 64ull << 20;
        {
            char path[] = "build/snap_badXXXXXX";
            int fd = mkstemp(path);
            T(fd >= 0);
            if (fd >= 0)
                close(fd);
            Snap *sp = snap_create(path);
            T(sp != nil);
            if (!sp)
                return;
            SRender rv = {0};
            rv.serial = 1, rv.screen_valid = 1, rv.screen_off = 0x1000, rv.screen_w = 4, rv.screen_h = 2, rv.screen_pitch = 16;
            SNAP_PUT(sp, "gpu.render", rv);
            T(!snap_close(sp));
            loadfile(path);
            T(scr.p == cpu->ram + 0x1000 && scr.w == 4 && scr.h == 2 && scr.pitch == 16);
        }
        cpu->ramsize = saved_ramsize;
        {
            char path[] = "build/snap_badXXXXXX";
            int fd = mkstemp(path);
            T(fd >= 0);
            if (fd >= 0)
                close(fd);
            Snap *sp = snap_create(path);
            T(sp != nil);
            if (!sp)
                return;
            SRender rv = {0};
            rv.serial = 1, rv.screen_valid = 1, rv.screen_off = 0x1001, rv.screen_w = 4, rv.screen_h = 2, rv.screen_pitch = 16;
            SNAP_PUT(sp, "gpu.render", rv);
            T(!snap_close(sp));
            loadfile(path);
            T(!scr.p && !scr.w);
        }
    }
    // orphan views, a lying buffer size, a wild shader and state, and absurd context counts
    {
        char path[] = "build/snap_badXXXXXX";
        int fd = mkstemp(path);
        T(fd >= 0);
        if (fd >= 0)
            close(fd);
        Snap *sp = snap_create(path);
        T(sp != nil);
        if (!sp)
            return;
        SRender rv = {0};
        rv.serial = 1, rv.vis_present = 1, rv.visn = 3, rv.nobjs = 4, rv.has_active = 1, rv.active_ctx = 9;
        SNAP_PUT(sp, "gpu.render", rv);
        u8 *zvis = calloc(1, 32768);
        snap_put(sp, "gpu.vis", zvis, 32768);
        free(zvis);
        snap_put(sp, "gpu.alloc.list", (u32[]){77}, 4);
        SAlloc xa = {0};
        xa.magic = SF_MAGIC, xa.id = 77, xa.kind = SFK_TEXTURE, xa.flags = SFA_SHARED, xa.res = 2;
        xa.d = (SfDesc){.dim = 1, .format = 28, .width = 16, .height = 1, .depth = 1, .mips = 1, .array = 1, .samples = 1, .bind = 0x28};
        xa.pitch = 16, xa.size = 16;
        SNAP_PUT(sp, "gpu.alloc.77", xa);
        snap_put(sp, "gpu.ctx.list", (u32[]){9}, 4);
        SCtx xc = {0};
        xc.num = 9, xc.nrt = 99, xc.nvp = 99, xc.nsc = 99, xc.sh[0] = 3, xc.srv[0][0] = 1, xc.rtv[0] = 1, xc.dsv = 1;
        xc.flags = SCF_QUERIES, xc.blob_len = ~0u;
        SNAP_PUT(sp, "gpu.ctx.9", xc);
        snap_put(sp, "gpu.ctx.9.queries", (u32[]){4}, 4);
        SView xv = {0};
        xv.type = SOT_VIEW, xv.id = 1, xv.r = 999, xv.kind = SFV_SRV, xv.format = 28, xv.dim = 3, xv.mips = 1, xv.layers = 1;
        SNAP_PUT(sp, "gpu.res.1", xv);
        SRes xr = {0};
        xr.type = SOT_RES, xr.id = 2;
        xr.d = (SfDesc){.dim = 1, .format = 28, .width = 16, .height = 1, .depth = 1, .mips = 1, .array = 1, .samples = 1, .bind = 0x28};
        xr.size = 1ull << 30, xr.data_len = 16;
        u8 *rec = calloc(1, sizeof xr + 16);
        memcpy(rec, &xr, sizeof xr);
        memset(rec + sizeof xr, 0x5a, 16);
        snap_put(sp, "gpu.res.2", rec, sizeof xr + 16);
        free(rec);
        SShader xs = {0};
        xs.type = SOT_SHADER, xs.id = 3, xs.stage = 99, xs.nsig = 999, xs.words = ~0u, xs.num = 123;
        SNAP_PUT(sp, "gpu.res.3", xs);
        SState xq = {0};
        xq.type = SOT_STATE, xq.id = 4, xq.op = SFC_QUERY, xq.num = 44, xq.n = 9999, xq.has_parts = 1, xq.nparts = 2;
        rec = calloc(1, sizeof xq + 2 * sizeof(SStatePart));
        memcpy(rec, &xq, sizeof xq);
        ((SStatePart *)(rec + sizeof xq))[0] = (SStatePart){.kind = 1, .idx = 9999};
        ((SStatePart *)(rec + sizeof xq))[1] = (SStatePart){.kind = 1, .idx = 12};
        snap_put(sp, "gpu.res.4", rec, sizeof xq + 2 * sizeof(SStatePart));
        free(rec);
        T(!snap_close(sp));
        loadfile(path);
        Ctx *hc = ctxs[@9];
        T(hc && hc->nrt <= 8 && hc->nvp <= 16 && hc->nsc <= 16 && !hc->blob);
        T(hc && !hc->srv[0][0] && !hc->rtv[0] && !hc->dsv);
        Shader *hsh = hc ? hc->sh[0] : nil;
        T(hsh && hsh->nsig <= 32 && hsh->words == 0 && hsh->stage < 6 && !hsh->code);
        RState *hq = hc && hc->queries.count ? hc->queries[0] : nil;
        T(hq && hq->n <= 96 && hq->parts.count == 1);
        if (hq && hq->parts.count == 1)
            T([(NSNumber *)((NSArray *)hq->parts[0])[1] unsignedIntValue] == 12);
        RAlloc *ha = allocs[@77];
        T(ha && ha->r && ha->r->size == 16 && ha->r->s && ((u8 *)bytes(ha->r->s))[0] == 0x5a);
        T(!view_texture([RView new], 3));
    }
}
static void worker(void) {
    static CPU c;
    static u8 *ram;
    ram = calloc(1, 1 << 20);
    T(ram != nil);
    if (!ram)
        return;
    c.ram = ram, c.ramsize = 1 << 20;
    render_init(&c);
    render_reg(SFR_RING_LO, 0x1000);
    render_reg(SFR_RING_HI, 0);
    T(running && sh == (SfShared *)(ram + 0x1000) && ring_pa == 0x1000 && ring_lo == 0x1000);
    g = nil;
    char path[] = "build/snap_workerXXXXXX";
    int fd = mkstemp(path);
    T(fd >= 0);
    if (fd >= 0)
        close(fd);
    Snap *sp = snap_create(path);
    T(sp != nil);
    if (!sp)
        return;
    render_save(sp);
    T(!snap_close(sp));
    sh = 0, ring_pa = 0;
    sp = snap_open(path);
    T(sp != nil);
    if (!sp)
        return;
    render_load(sp);
    snap_close(sp);
    unlink(path);
    T(running && sh == (SfShared *)(ram + 0x1000) && ring_pa == 0x1000 && ring_lo == 0x1000);
}
static void gdi_ops(void) {
    Res *dst = mkres(87, 0x28, 4, 4, 1, 1, 1); // BGRA8Unorm, SRV+RTV
    Res *src = mkres(87, 0x08, 4, 4, 1, 1, 1);
    T(dst && src && gdi_ok(dst, 1) && gdi_ok(src, 0));
    u8 dbuf[64], sbuf[64], px[16];
    for (int i = 0; i < 16; i++) {
        dbuf[i * 4 + 0] = 10; dbuf[i * 4 + 1] = 20; dbuf[i * 4 + 2] = 30; dbuf[i * 4 + 3] = 255;
        sbuf[i * 4 + 0] = 0;  sbuf[i * 4 + 1] = 0;  sbuf[i * 4 + 2] = 200; sbuf[i * 4 + 3] = 255;
    }
    filltex(dst->t, dbuf, 16);
    filltex(src->t, sbuf, 16);
    // mode 0: SRCCOPY (ROP 0xcc), full 4x4 rect
    u32 rop[14] = {0, 0, 0xcc, 0, 0, 0, 0, 4, 4, 0, 0, 4, 4, 0};
    gdi(dst->t, src->t, nil, rop, NULL, 0);
    flushcmd();
    readpx(dst->t, 1, 1, px);
    T(px[0] == 0 && px[1] == 0 && px[2] == 200 && px[3] == 255);
    // mode 2: TransparentBlt with color key matching RGB(200,0,0) must leave dst unchanged
    filltex(dst->t, dbuf, 16);
    u32 tkey[14] = {0, 2, 0, 0x00c80000u, 0, 0, 0, 4, 4, 0, 0, 4, 4, 0};
    gdi(dst->t, src->t, nil, tkey, NULL, 0);
    flushcmd();
    readpx(dst->t, 1, 1, px);
    T(px[0] == 10 && px[1] == 20 && px[2] == 30 && px[3] == 255);
    // mode 1: AlphaBlend with constant alpha 128 (~0.5), opaque src
    filltex(dst->t, dbuf, 16);
    u32 blend[14] = {0, 1, 0, 0, 128, 0, 0, 4, 4, 0, 0, 4, 4, 0};
    gdi(dst->t, src->t, nil, blend, NULL, 0);
    flushcmd();
    readpx(dst->t, 1, 1, px);
    T(px[0] >= 4 && px[0] <= 6 && px[2] >= 113 && px[2] <= 117);
}
int main(void) {
    @autoreleasepool {
        table();
        dev = MTLCreateSystemDefaultDevice();
        if (!dev) {
            if (fails)
                return 1;
            puts("Format checks passed. No Metal device, pixel checks skipped.");
            return 77;
        }
        queue = [dev newCommandQueue];
        chunks = [NSMutableArray array];
        zeros = [dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
        fifo = [NSMutableArray array];
        now = [Sub new];
        now->after = [NSMutableArray array];
        pixels();
        gdi_ops();
        snapshot();
        worker();
        hostile();
        if (fails)
            return 1;
        puts("Format checks passed");
        return 0;
    }
}
