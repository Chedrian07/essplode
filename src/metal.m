// SPDX-License-Identifier: GPL-3.0-only
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <pthread.h>
#include "gpu.h"

static NSString *source =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct V { float x,y,z,u,v; uint c; };\n"
    "struct Out { float4 p [[position]]; float4 color; float2 uv; };\n"
    "float4 rgba(uint c) { return float4(c&255,(c>>8)&255,(c>>16)&255,c>>24)/255.0f; }\n"
    "vertex Out vertices(uint i [[vertex_id]], device const V *v [[buffer(0)]]) {\n"
    "    V a = v[i]; return {float4(a.x,a.y,a.z,1), rgba(a.c), float2(a.u,a.v)};\n"
    "}\n"
    "fragment float4 shade(Out a [[stage_in]], constant uint &tint [[buffer(0)]],\n"
    "                      texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {\n"
    "    return a.color * rgba(tint) * t.sample(s,a.uv);\n"
    "}\n"
    "vertex Out screen(uint i [[vertex_id]]) {\n"
    "    float2 uv = float2((i<<1)&2,i&2);\n"
    "    return {float4(uv*float2(2,-2)+float2(-1,1),0,1),float4(1),uv};\n"
    "}\n"
    "fragment float4 scan(Out a [[stage_in]], texture2d<float> t [[texture(0)]]) {\n"
    "    constexpr sampler s(filter::linear, address::clamp_to_edge);\n"
    "    return float4(t.sample(s,a.uv).rgb,1);\n"
    "}\n";

static id<MTLDevice> device;
static id<MTLCommandQueue> queue, display;
static id<MTLLibrary> library;
static id<MTLRenderPipelineState> pipes[3][16], screen;
static id<MTLDepthStencilState> depths[3][2];
static id<MTLSamplerState> samplers[2][2];
static id<MTLTexture> white, latest;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static u64 made; // frames Windows finished; what the window shows of them is logged every 10 s
static void shown(id<MTLTexture> image) { // runs on the presenting queue, one at a time
    static void *last;
    static u64 t0, tnew, worst, n, made0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    u64 now = ts.tv_sec * 1000000000ull + ts.tv_nsec;
    if (!t0) t0 = tnew = now;
    if ((__bridge void *)image != last) {
        last = (__bridge void *)image, n++;
        if (now - tnew > worst) worst = now - tnew;
        tnew = now;
    }
    if (now - t0 >= 10000000000ull) {
        u64 m = __atomic_load_n(&made, __ATOMIC_RELAXED);
        double s = (now - t0) / 1e9;
        if ((m - made0) / s >= 5)
            fprintf(stderr, "screen: Windows made %.0f frames/s, the window showed %.0f of them; longest wait for a new one %.0f ms\n",
                    (m - made0) / s, n / s, worst / 1e6);
        t0 = now, made0 = m, n = 0, worst = 0;
    }
}

void metal_publish(void *image, int show) {
    @autoreleasepool {
        id<MTLTexture> t = CFBridgingRelease(image);
        if (show) {
            pthread_mutex_lock(&mu);
            latest = t;
            __atomic_add_fetch(&made, 1, __ATOMIC_RELAXED);
            pthread_mutex_unlock(&mu);
        }
    }
}
id<MTLTexture> metal_latest(void) {
    pthread_mutex_lock(&mu);
    id<MTLTexture> t = latest;
    pthread_mutex_unlock(&mu);
    return t;
}
static id<MTLRenderPipelineState> pipeline(int scan, u32 blend, u32 mask) {
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [library newFunctionWithName:scan ? @"screen" : @"vertices"];
    p.fragmentFunction = [library newFunctionWithName:scan ? @"scan" : @"shade"];
    if (!p.vertexFunction || !p.fragmentFunction)
        return nil;
    if (!scan)
        p.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    MTLRenderPipelineColorAttachmentDescriptor *a = p.colorAttachments[0];
    a.pixelFormat = MTLPixelFormatBGRA8Unorm;
    a.writeMask = (mask & 1 ? MTLColorWriteMaskRed : 0) | (mask & 2 ? MTLColorWriteMaskGreen : 0) |
                  (mask & 4 ? MTLColorWriteMaskBlue : 0) | (mask & 8 ? MTLColorWriteMaskAlpha : 0);
    a.blendingEnabled = blend != 0;
    a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = MTLBlendFactorOne;
    a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = blend == 1 ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorOne;
    NSError *error = nil;
    id<MTLRenderPipelineState> r = [device newRenderPipelineStateWithDescriptor:p error:&error];
    if (!r)
        fprintf(stderr, "gpu: pipeline: %s\n", error ? error.localizedDescription.UTF8String : "failed");
    return r;
}
static int start(void) {
    device = MTLCreateSystemDefaultDevice();
    if (!device) {
        fprintf(stderr, "gpu: SF3D: no Metal device visible\n");
        return 0;
    }
    queue = [device newCommandQueue];
    display = [device newCommandQueue];
    NSError *error = nil;
    library = [device newLibraryWithSource:source options:nil error:&error];
    if (!queue || !library) {
        fprintf(stderr, "gpu: Metal: %s\n", error ? error.localizedDescription.UTF8String : "failed");
        return 0;
    }
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
    t.storageMode = MTLStorageModeShared;
    t.usage = MTLTextureUsageShaderRead;
    white = [device newTextureWithDescriptor:t];
    u32 pixel = ~0u;
    [white replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&pixel bytesPerRow:4];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 2; j++) {
            MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
            d.depthCompareFunction = (MTLCompareFunction[]){MTLCompareFunctionAlways, MTLCompareFunctionLess, MTLCompareFunctionLessEqual}[i];
            d.depthWriteEnabled = j;
            depths[i][j] = [device newDepthStencilStateWithDescriptor:d];
            if (!depths[i][j]) return 0;
            if (i < 2) {
                MTLSamplerDescriptor *s = [MTLSamplerDescriptor new];
                s.minFilter = s.magFilter = i ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
                s.sAddressMode = s.tAddressMode = j ? MTLSamplerAddressModeRepeat : MTLSamplerAddressModeClampToEdge;
                samplers[i][j] = [device newSamplerStateWithDescriptor:s];
                if (!samplers[i][j]) return 0;
            }
        }
    return white != nil;
}
static id<MTLTexture> texture(MTLPixelFormat fmt, u32 w, u32 h, MTLTextureUsage usage) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:w height:h mipmapped:NO];
    d.storageMode = MTLStorageModePrivate;
    d.usage = usage;
    return [device newTextureWithDescriptor:d];
}
static id<MTLTexture> upload(id<MTLBlitCommandEncoder> blit, GpuTexture t, const u8 *data) {
    id<MTLTexture> image = texture(MTLPixelFormatRGBA8Unorm, t.w, t.h, MTLTextureUsageShaderRead);
    u32 pitch = (t.w * 4 + 255) & ~255u;
    id<MTLBuffer> b = [device newBufferWithLength:pitch * t.h options:MTLResourceStorageModeShared];
    if (!image || !b) return nil;
    for (u32 y = 0; y < t.h; y++)
        memcpy((u8 *)b.contents + y * pitch, data + t.off + y * t.w * 4, t.w * 4);
    [blit copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:0 sourceSize:MTLSizeMake(t.w, t.h, 1)
               toTexture:image destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
    return image;
}
static void encode(id<MTLRenderCommandEncoder> e, GpuDraw *d, id<MTLTexture> t) {
    GpuState *s = &d->state;
    GpuRect v = s->view, c = s->clip;
    [e setRenderPipelineState:pipes[s->blend][s->mask]];
    [e setDepthStencilState:depths[s->depth][s->write]];
    [e setViewport:(MTLViewport){v.x, v.y, v.w, v.h, 0, 1}];
    [e setScissorRect:(MTLScissorRect){c.x, c.y, c.w, c.h}];
    [e setCullMode:(MTLCullMode[]){MTLCullModeNone, MTLCullModeFront, MTLCullModeBack}[s->cull]];
    [e setFrontFacingWinding:s->front ? MTLWindingClockwise : MTLWindingCounterClockwise];
    [e setFragmentBytes:&s->tint length:4 atIndex:0];
    [e setFragmentTexture:t atIndex:0];
    [e setFragmentSamplerState:samplers[s->filter][s->address] atIndex:0];
    MTLPrimitiveType type = (MTLPrimitiveType[]){MTLPrimitiveTypeTriangle, MTLPrimitiveTypeTriangleStrip, MTLPrimitiveTypeLine}[s->mode];
    [e drawPrimitives:type vertexStart:d->first vertexCount:d->count];
}
static int render(GpuFrame *f) {
    static int started;
    if (!started && !(started = start())) return 0;
    for (u32 i = 0; i < f->ndraw; i++) {
        GpuState *s = &f->draw[i].state;
        if (!pipes[s->blend][s->mask])
            pipes[s->blend][s->mask] = pipeline(0, s->blend, s->mask);
        if (!pipes[s->blend][s->mask]) return 0;
    }
    id<MTLTexture> color = texture(MTLPixelFormatBGRA8Unorm, GPU_W, GPU_H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    id<MTLTexture> depth = texture(MTLPixelFormatDepth32Float, GPU_W, GPU_H, MTLTextureUsageRenderTarget);
    id<MTLBuffer> vertices = nil, pixel = nil;
    if (f->nvert)
        vertices = [device newBufferWithBytes:f->vert length:f->nvert * sizeof(GpuVertex) options:MTLResourceStorageModeShared];
    if (f->read)
        pixel = [device newBufferWithLength:256 options:MTLResourceStorageModeShared];
    if (!color || !depth || (f->nvert && !vertices) || (f->read && !pixel)) return 0;
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLTexture> textures[17] = {white};
    id<MTLBlitCommandEncoder> blit = nil;
    for (int i = 1; i <= 16; i++)
        if (f->tex[i].w) {
            if (!blit) blit = [cb blitCommandEncoder];
            if (!blit || !(textures[i] = upload(blit, f->tex[i], f->upload))) {
                [blit endEncoding];
                return 0;
            }
        }
    [blit endEncoding];
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
    p.colorAttachments[0].texture = color;
    p.colorAttachments[0].loadAction = MTLLoadActionClear;
    p.colorAttachments[0].storeAction = MTLStoreActionStore;
    u32 c = f->clear;
    p.colorAttachments[0].clearColor = MTLClearColorMake((c & 255)/255., (c >> 8 & 255)/255., (c >> 16 & 255)/255., (c >> 24)/255.);
    p.depthAttachment.texture = depth;
    p.depthAttachment.loadAction = MTLLoadActionClear;
    p.depthAttachment.storeAction = MTLStoreActionDontCare;
    p.depthAttachment.clearDepth = 1;
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:p];
    if (!e) return 0;
    if (vertices)
        [e setVertexBuffer:vertices offset:0 atIndex:0];
    for (u32 i = 0; i < f->ndraw; i++)
        encode(e, f->draw + i, textures[f->draw[i].state.tex]);
    [e endEncoding];
    if (pixel) {
        blit = [cb blitCommandEncoder];
        if (!blit) return 0;
        [blit copyFromTexture:color sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(f->x, f->y, 0) sourceSize:MTLSizeMake(1, 1, 1)
                     toBuffer:pixel destinationOffset:0 destinationBytesPerRow:256 destinationBytesPerImage:0];
        [blit endEncoding];
    }
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
        if (done.status != MTLCommandBufferStatusCompleted) {
            fprintf(stderr, "gpu: render: %s\n", done.error ? done.error.localizedDescription.UTF8String : "failed");
            gpu_complete(f, NULL, 0);
            return;
        }
        u32 v = pixel ? *(u32 *)pixel.contents : 0;
        gpu_complete(f, (__bridge_retained void *)color, (v & 0xff00ff00) | (v & 255) << 16 | (v >> 16 & 255));
    }];
    [cb commit];
    return 1;
}
void metal_submit(GpuFrame *f) {
    static dispatch_queue_t worker;
    if (!worker)
        worker = dispatch_queue_create("SF3D", DISPATCH_QUEUE_SERIAL);
    dispatch_async(worker, ^{
        @autoreleasepool {
            if (!render(f))
                gpu_complete(f, NULL, 0);
        }
    });
}

// Explicit readback for the control thread and offscreen tests.
int metal_snapshot(u8 *bgra) {
    @autoreleasepool {
        id<MTLTexture> image = metal_latest();
        if (!image) return 0;
        id<MTLBuffer> b = [device newBufferWithLength:GPU_W * GPU_H * 4 options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
        if (!b || !e) {
            [e endEncoding];
            return 0;
        }
        [e copyFromTexture:image sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(GPU_W, GPU_H, 1)
                  toBuffer:b destinationOffset:0 destinationBytesPerRow:GPU_W * 4 destinationBytesPerImage:0];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) return 0;
        memcpy(bgra, b.contents, GPU_W * GPU_H * 4);
        return 1;
    }
}
static void present(CAMetalLayer *layer, id<MTLTexture> image) {
    if (!screen)
        screen = pipeline(1, 0, 15);
    if (!screen || !display) return;
    id<CAMetalDrawable> drawable = [layer nextDrawable];
    if (!drawable) return;
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
    p.colorAttachments[0].texture = drawable.texture;
    p.colorAttachments[0].loadAction = MTLLoadActionClear;
    p.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    p.colorAttachments[0].storeAction = MTLStoreActionStore;
    double w = drawable.texture.width, h = drawable.texture.height, scale = MIN(w / GPU_W, h / GPU_H);
    double x = GPU_W * scale, y = GPU_H * scale;
    id<MTLCommandBuffer> cb = [display commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:p];
    if (!e) return;
    [e setRenderPipelineState:screen];
    [e setViewport:(MTLViewport){(w-x)/2, (h-y)/2, x, y, 0, 1}];
    [e setFragmentTexture:image atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
    [cb presentDrawable:drawable];
    [cb commit];
    [cb waitUntilCompleted];
    shown(image);
}
void metal_display(CAMetalLayer *layer, id<MTLTexture> image) {
    static dispatch_semaphore_t available;
    if (!available) available = dispatch_semaphore_create(1);
    if (dispatch_semaphore_wait(available, DISPATCH_TIME_NOW)) return;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
        @autoreleasepool {
            present(layer, image);
        }
        dispatch_semaphore_signal(available);
    });
}
