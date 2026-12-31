// SPDX-License-Identifier: GPL-3.0-only
@interface Shader9 : NSObject {
@public
    NSData *code;
    Sf9Info info;
    u32 num, cool;
    NSMutableDictionary *variants, *variants_old;
}
@end
@implementation Shader9
@end

static Shader9 *new9(NSData *code, int pixel) {
    Shader9 *s = [Shader9 new];
    char err[160];
    char *m = sm3_msl(code.bytes, (u32)code.length/4, pixel, 0, &s->info, err);
    if (!m) {
        LOG(1, "gpu: shader9: %s\n", err);
        return nil;
    }
    free(m);
    s->num = ++nums, s->code = code, s->variants = [NSMutableDictionary dictionary];
    return s;
}

static id prepare9f(Shader9 *s, const Sf9Key *k, int now);
static void foresee9(Shader9 *s) { // the form that most draws want; see normal9
    Sf9Key k;
    memset(&k, 0, sizeof k);
    for (int i = 0; i < 20; i++)
        if (s->info.samplers >> i & 1) k.sampler[i] = s->info.dim[i] ? s->info.dim[i] : 1;
    if (s->info.pixel) k.targets = s->info.color;
    else {
        k.ps_major = s->info.major < 3 ? 2 : 3;
        for (int i = 0; i < 16; i++)
            if (s->info.in[i].present)
                k.in[i] = (Sf9In){s->info.in[i].usage, s->info.in[i].index, s->info.in[i].usage == 10 ? 1 : s->info.in[i].usage == 2 ? 2 : 0, 1};
    }
    prepare9f(s, &k, 0);
}
static void normal9(Sf9Key *k, const Sf9Info *v, const Sf9Info *p, int vcode, int pcode) { // the same key for all draws that get the same code
    for (int i = 0; i < 16; i++) g->attr9[i] = i;
    k[0].ps_major = k[0].ps_major < 3 ? 2 : 3;
    k[0].targets = k[0].srgbwrite = k[0].alphafunc = k[0].sprites = k[0].wfog = k[0].flat = 0;
    memset(k[0].projected, 0, 8);
    k[1].clips = k[1].points = k[1].pretransformed = k[1].rangefog = k[1].ps_major = 0;
    if (pcode) k[1].targets &= p->color;
    k[1].srgbwrite &= k[1].targets;
    if (!k[1].fogt) k[1].wfog = 0;
    if (!vcode || !v->ninputs) return;
    if (!k[0].fogv) k[0].rangefog = 0;
    k[0].fogt = k[0].fogv = k[0].rangefog = 0;
    Sf9In in[16] = {0};
    for (int i = 0; i < 16; i++) { // attributes are numbered as the shader's registers
        g->attr9[i] = 255;
        for (int j = 0; j < 16 && k[0].in[i].present; j++)
            if (v->in[j].present && !in[j].present && v->in[j].usage == k[0].in[i].usage && v->in[j].index == k[0].in[i].index) {
                in[j] = k[0].in[i], g->attr9[i] = j;
                break;
            }
    }
    memcpy(k[0].in, in, sizeof in);
}

static int shader9(const u32 *a) {
    if (!a[0] || a[0] >= OBJ_MAX || a[1] > 1 || !a[2] || a[2]*4ull > g->blob.length)
        return 0;
    Shader9 *s = new9([g->blob subdataWithRange:NSMakeRange(0, a[2]*4)], a[1]);
    g->blob = nil;
    set_object(a[0], s);
    if (s) foresee9(s);
    g->dirty = 1;
    return 1;
}

static int set9(const u32 *a, u32 n) {
    if (n < 2 || a[0] >= sizeof(Sf9Shadow)/4 || n-1 > sizeof(Sf9Shadow)/4-a[0])
        return 0;
    u32 lo = a[0]*4, hi = lo + (n-1)*4;
    u8 *dst = (u8 *)&g->shadow;
    if (!g->nine)
        g->nine = g->dirty = 1, g->changed9 = 7;
    const u32 end[] = {0, sizeof(Sf9Const), 2*sizeof(Sf9Const), offsetof(Sf9Shadow,key), sizeof(Sf9Shadow)};
    for (int i = 0; i < 4; i++) {
        u32 l = MAX(lo,end[i]), h = MIN(hi,end[i+1]);
        if (l >= h || !memcmp(dst+l, (const u8 *)(a+1)+l-lo, h-l)) continue;
        memcpy(dst+l, (const u8 *)(a+1)+l-lo, h-l);
        if (i == 3) g->dirty = 1;
        else g->changed9 |= 1<<i;
    }
    return 1;
}

static int constants9(int all) {
    for (int i = 0; i < 3; i++) {
        if (!all && !(g->changed9 >> i & 1)) continue;
        if (g->changed9 >> i & 1) {
            u32 n = i == 2 ? sizeof(Sf9State) : sizeof(Sf9Const);
            Store *s = store(n, 0);
            if (!s || !s->b) return 0;
            memcpy(bytes(s), (u8 *)&g->shadow + i*sizeof(Sf9Const), n);
            g->constant9[i] = s;
        }
        Store *s = g->constant9[i];
        s->use = serial;
        if (i != 1) render_buffer(SM_VS, s->b, s->off, i == 2);
        if (i != 0) render_buffer(SM_PS, s->b, s->off, i == 2);
    }
    g->changed9 = 0;
    return 1;
}

static id prepare9f(Shader9 *s, const Sf9Key *k, int now) {
    NSData *key = [NSData dataWithBytes:k length:sizeof *k];
    id have = s->variants[key];
    if (!have && s->variants_old) {
        have = s->variants_old[key];
        if (have) {
            s->variants[key] = have;
            [s->variants_old removeObjectForKey:key];
        }
    }
    if (have) { guessed += now && [have isKindOfClass:[Job class]]; return have; }
    unforeseen += now;
    char err[160];
    int dyn = prelude_dyn != nil;
    char *m = sm3_msl_dyn(s->code.bytes, (u32)s->code.length/4, s->info.pixel, k, 0, err, dyn);
    if (m) {
        LOG(4, "gpu: shader9 %u:\n", s->num);
        if (log_ >= 4) log_body(m);
    } else LOG(0, "gpu: shader9 %u: %s\n", s->num, err);
    id f = m ? compile_dyn(m, s->num, dyn) : NSNull.null;
    s->variants[key] = f;
    return f;
}

static int valid9(RView *v) {
    id<MTLTexture> t = v->r->t;
    Fmt f = format(v->format);
    return t && f.type == 5 && v->mip < t.mipmapLevelCount && v->layer < t.arrayLength &&
        (is_depth(t.pixelFormat) || (!is_depth(f.f) && f.bytes == format(v->r->d.format).bytes));
}

static int pull9(void) {
    u32 samples = 0;
    for (int i = 0; i <= 8; i++) {
        RView *v = i == 8 ? g->dsv : g->rtv[i];
        if (!v) continue;
        if (!valid9(v) || v->kind != (i == 8 ? SFV_DSV : SFV_RTV) || v->layers > 1 ||
            is_depth(v->r->f) != (i == 8) || !(v->r->t.usage & MTLTextureUsageRenderTarget)) return 0;
        if (samples && samples != v->r->t.sampleCount) return 0;
        samples = (u32)v->r->t.sampleCount;
    }
    for (int i = 0; i < 20; i++) {
        RView *v = g->srv[i>>4][i&15];
        if (v && v->kind == SFV_SRV && v->r->d.dim != 1) pull(v->r);
    }
    return 1;
}

static id<MTLTexture> black9(int dim) {
    static id<MTLTexture> black[7];
    if (black[dim]) return black[dim];
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = ttype(dim, 0), d.pixelFormat = MTLPixelFormatRGBA8Unorm;
    d.storageMode = MTLStorageModeShared, d.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    u32 pixel = 0xff000000;
    for (int i = 0; i < (dim == 6 ? 6 : 1); i++)
        [t replaceRegion:MTLRegionMake3D(0,0,0,1,1,1) mipmapLevel:0 slice:i withBytes:&pixel bytesPerRow:4 bytesPerImage:4];
    return black[dim] = t;
}

static int textures9(Shader9 *s, Sf9Key *k) {
    static id<MTLSamplerState> plain;
    if (!plain) plain = [dev newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]];
    u32 mask = s->info.samplers;
    if (s->info.pixel && !s->code)
        for (int i = 0; i < 8 && k->stage[i][0] > 1; i++)
            if (k->sampler[i]) mask |= 1<<i;
    for (int i = 0; i < 20; i++) {
        if (!(mask >> i & 1)) {
            k->sampler[i] = 0;
            continue;
        }
        int slot = i&15, stage = i>>4, n = k->sampler[i]&7;
        if (!n) n = 1;
        if (n > 3 || k->sampler[i] > 11 || stage == s->info.pixel) return 0;
        int dim = n == 3 ? 6 : n == 2 ? 5 : 3;
        RView *v = g->srv[stage][slot];
        RState *a = g->samp[stage][slot];
        int cmp = (k->sampler[i]&8) || (a && (a->w[0]&128));
        if (scanning) {
            k->sampler[i] = n | (cmp && v && v->r && v->r->d.dim != 1 && is_depth(v->r->f ?: resource_format(&v->r->d)) ? 8 : 0);
            continue;
        }
        id<MTLTexture> t = nil;
        if (v && v->kind == SFV_SRV && valid9(v) && v->mips && v->r->t.sampleCount == 1 &&
            v->dim == (u32)(n == 1 ? 3 : n == 2 ? 4 : 5) && (n != 3 || v->r->t.width == v->r->t.height) &&
            (!cmp || is_depth(v->r->f)))
            t = view_texture(v, dim);
        if (!t) t = black9(dim), cmp = 0;
        k->sampler[i] = n | (cmp ? 8 : 0);
        id sm = a ? a->nearest ?: a->m : plain;
        if (!t || !sm) return 0;
        if (stage) {
            [re setVertexTexture:t atIndex:i];
            [re setVertexSamplerState:sm atIndex:slot];
        } else {
            [re setFragmentTexture:t atIndex:i];
            [re setFragmentSamplerState:sm atIndex:slot];
        }
    }
    return 1;
}

static Shader9 *fixed9[2];
static void trim_fixed9(void) { // two generations: active variants stay hot, old ones age out
    enum { FIXED9_CAP = 2048, FIXED9_COOL = 4096 };
    for (int i = 0; i < 2; i++) {
        Shader9 *s = fixed9[i];
        if (!s) continue;
        if (s->cool) { s->cool--; continue; }
        if (s->variants.count < FIXED9_CAP) continue;
        NSMutableDictionary *keep = [NSMutableDictionary dictionary];
        for (id k in s->variants_old) {
            id v = s->variants_old[k];
            if ([v isKindOfClass:[Job class]] && dispatch_group_wait(((Job *)v)->wait, DISPATCH_TIME_NOW))
                keep[k] = v;
        }
        s->variants_old = s->variants;
        s->variants = keep;
        s->cool = FIXED9_COOL;
    }
}

static int prepare9(Shader9 **vs, Shader9 **ps, Sf9Key *k) {
    memcpy(k, g->shadow.key, sizeof g->shadow.key);
    for (int i = 0; i < 2; i++) {
        u32 num = g->shadow.shader[i];
        if (!num && !fixed9[i]) fixed9[i] = new9(nil, i);
        Shader9 *s = num ? typed(num, [Shader9 class]) : fixed9[i];
        if (!s || s->info.pixel != i) return 0;
        if (i) *ps = s;
        else *vs = s;
        if (s->code) memset(&k[i].lighting, 0, offsetof(Sf9Key,missing)-offsetof(Sf9Key,lighting));
        if (!textures9(s, k+i)) return 0;
    }
    k[0].ps_major = (*ps)->info.major;
    k[0].points = g->topo == 1;
    memset(k[1].in, 0, sizeof k[1].in);
    for (int i = 0; i < 16; i++) {
        u16 need = (*ps)->info.varying[i];
        if (i == 11 && k[1].fogv) need |= 1;
        k[0].missing[i] = k[1].missing[i] = need & ~(*vs)->info.varying[i];
    }
    u32 attrs = 0;
    if (g->layout)
        for (u32 i = 0; i < g->layout->n; i++) {
            const u32 *e = g->layout->w + i*6;
            int type;
            if (e[0] >= 16 || e[1] >= 16 || e[2] > 2047 || g->vbs[e[1]] > 2048 ||
                !vformat(e[3], &type) || (attrs >> e[0] & 1)) return 0;
            attrs |= 1<<e[0];
        }
    for (int i = 0; i < 16; i++)
        if (!(attrs >> i & 1)) k[0].in[i] = (Sf9In){0};
    for (int i = 0; i < 8; i++)
        if (scanning ? !predicted_target(g->rtv[i], 0) : !pass_rt[i]) k[1].targets &= ~(1<<i);
    normal9(k, &(*vs)->info, &(*ps)->info, (*vs)->code != nil, (*ps)->code != nil);
    return 1;
}

static id quadpipe9(id<MTLTexture> t, int mode) {
    static NSMutableDictionary *cache;
    static id<MTLLibrary> lib;
    NSError *err = nil;
    if (!lib) {
        cache = [NSMutableDictionary dictionary];
        lib = [dev newLibraryWithSource:
            @"#include <metal_stdlib>\nusing namespace metal;\n"
            "vertex float4 quad9(uint i[[vertex_id]],constant float4& c[[buffer(0)]]){"
            "return float4(i&1?1:-1,i&2?1:-1,c.x,1);}\n"
            "fragment float4 fill9(constant float4& c[[buffer(0)]]){return c;}\n"
            "float2 uv9(float2 p,constant float4*c){return clamp(c[0].xy+(p-c[1].xy)*c[0].zw,c[2].xy,c[2].zw);}\n"
            "fragment float4 copy9(float4 p[[position]],constant float4*c[[buffer(0)]],texture2d<float> t[[texture(0)]]){"
            "constexpr sampler near9(filter::nearest),lin9(filter::linear);"
            "float2 q=uv9(p.xy,c)/float2(t.get_width(),t.get_height());"
            "return c[1].z?t.sample(lin9,q,level(0.0f)):t.sample(near9,q,level(0.0f));}\n"
            "float4 avg9(texture2d_ms<float> t,uint2 q){float4 x=0;uint n=t.get_num_samples();"
            "for(uint i=0;i<n;i++)x+=t.read(q,i);return x/float(n);}\n"
            "fragment float4 ms9(float4 p[[position]],constant float4*c[[buffer(0)]],texture2d_ms<float> t[[texture(0)]]){"
            "float2 q=uv9(p.xy,c);if(!c[1].z)return avg9(t,uint2(q));"
            "q-=0.5f;uint2 a=uint2(q),b=min(a+1,uint2(c[2].zw));float2 f=fract(q);"
            "return mix(mix(avg9(t,a),avg9(t,uint2(b.x,a.y)),f.x),mix(avg9(t,uint2(a.x,b.y)),avg9(t,b),f.x),f.y);}"
            options:own_options() error:&err];
        if (!lib) { LOG(0,"gpu: quad9: %s\n",err.localizedDescription.UTF8String); return nil; }
    }
    NSNumber *key = @(t.pixelFormat*256 + t.sampleCount*8 + mode);
    id p = cache[key];
    if (p) return p;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"quad9"];
    d.rasterSampleCount = t.sampleCount;
    if (is_depth(t.pixelFormat)) {
        d.depthAttachmentPixelFormat = t.pixelFormat;
        if (has_stencil(t.pixelFormat)) d.stencilAttachmentPixelFormat = t.pixelFormat;
    } else {
        d.colorAttachments[0].pixelFormat = t.pixelFormat;
        d.fragmentFunction = [lib newFunctionWithName:mode == 2 ? @"ms9" : mode ? @"copy9" : @"fill9"];
    }
    p = build_pipeline(dev, d, &err);
    if (!p) LOG(0,"gpu: quad9 pipeline: %s\n",err.localizedDescription.UTF8String);
    else cache[key] = p;
    return p;
}

static id depth9(u32 kind) {
    static id states[4];
    if (!states[kind]) {
        MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
        d.depthCompareFunction = MTLCompareFunctionAlways, d.depthWriteEnabled = kind&1;
        if (kind&2) {
            MTLStencilDescriptor *s = [MTLStencilDescriptor new];
            s.stencilCompareFunction = MTLCompareFunctionAlways;
            s.depthStencilPassOperation = MTLStencilOperationReplace;
            d.frontFaceStencil = d.backFaceStencil = s;
        }
        states[kind] = [dev newDepthStencilStateWithDescriptor:d];
    }
    return states[kind];
}

static MTLScissorRect rect9(const u32 *a, int w, int h, int mirror) {
    int x = (int)a[0], y = (int)a[1], r = (int)a[2], b = (int)a[3];
    if (mirror && x > r) { int t = x; x = r, r = t; }
    if (mirror && y > b) { int t = y; y = b, b = t; }
    x = MAX(x,0), y = MAX(y,0), r = MIN(r,w), b = MIN(b,h);
    if (x >= r || y >= b) return (MTLScissorRect){0};
    return (MTLScissorRect){x,y,r-x,b-y};
}

static int quad9(const u32 *a, u32 n, int copy) {
    if (n < (copy ? 11 : 7) || (!copy && (a[1] > 3 || a[6] > (n-7)/4))) return 0;
    RView *v = typed(a[0], [RView class]);
    u32 kind = copy ? 0 : a[1], count = copy ? 1 : a[6];
    if (v && v->layers > 1) return 1; // ClearView with rectangles on several layers: left out
    if (!v || !valid9(v) || v->kind != (kind ? SFV_DSV : SFV_RTV) ||
        is_depth(v->r->f) != !!kind || !(v->r->t.usage & MTLTextureUsageRenderTarget) ||
        ((kind&2) && !has_stencil(v->r->f))) return 0;
    id<MTLTexture> t = view_texture(v, 0), src = nil;
    if (!t || t.textureType == MTLTextureType3D) return 0;
    int w = (int)t.width, h = (int)t.height;
    float c[12] = {0}, z[4] = {0};
    shown(v->r);
    if (!copy) {
        double clear[4] = {0};
        for (int i = 0; i < (kind ? 1 : 4); i++) {
            if (!isfinite(flt(a[2+i]))) return 0;
            clear[i] = c[i] = flt(a[2+i]);
        }
        if (kind) {
            if ((kind&1) && (c[0] < 0 || c[0] > 1)) return 0;
            z[0] = kind&1 ? c[0] : 0;
            clear[1] = a[3]&255;
        }
        int any = 0;
        for (u32 i = 0; i < count; i++) {
            MTLScissorRect r = rect9(a+7+i*4,w,h,0);
            if (r.width == w && r.height == h) { add_clear(t,-1,kind,clear); return 1; }
            any |= r.width != 0;
        }
        if (!count) add_clear(t,-1,kind,clear);
        if (!any) return 1;
    } else {
        RView *s = typed(a[1], [RView class]);
        if (!s || (s->r->d.dim != 3 && s->r->d.dim != 5) || a[10] > 1) return 0;
        pull(s->r);
        if (!valid9(s) || is_depth(s->r->f) || (s->r->t == v->r->t && s->layer == v->layer && s->mip == v->mip)) return 0;
        RView *one = [RView new];
        one->r = s->r, one->format = s->format, one->flags = s->flags, one->kind = SFV_SRV;
        one->layer = s->layer, one->mip = s->mip, one->layers = one->mips = 1;
        src = view_texture(one, s->r->t.sampleCount > 1 ? 4 : 3);
        if (!src) return 0;
        for (int i = 0; i < 2; i++) {
            int x = a[2+i], y = a[4+i], l = a[6+i], r = a[8+i];
            if (x == y || l == r || MIN(x,y) < 0 || MAX(x,y) > (i ? src.height : src.width)) return 0;
            c[i] = x, c[2+i] = (y-x)/((double)r-l), c[4+i] = l;
            c[8+i] = MIN(x,y)+.5f, c[10+i] = MAX(x,y)-.5f;
        }
        c[6] = a[10];
    }
    id p = quadpipe9(t, copy ? src.sampleCount > 1 ? 2 : 1 : 0);
    if (!p) return 0;
    end_enc();
    flush_clears();
    MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
    if (kind) attach_depth(d,t);
    else {
        d.colorAttachments[0].texture = t;
        d.colorAttachments[0].loadAction = MTLLoadActionLoad;
        d.colorAttachments[0].storeAction = MTLStoreActionStore;
    }
    id<MTLRenderCommandEncoder> e = [cb() renderCommandEncoderWithDescriptor:d];
    [e setRenderPipelineState:p];
    [e setVertexBytes:z length:sizeof z atIndex:0];
    if (kind) {
        [e setDepthStencilState:depth9(kind)];
        [e setStencilReferenceValue:a[3]&255];
    } else {
        [e setFragmentBytes:c length:sizeof c atIndex:0];
        if (src) [e setFragmentTexture:src atIndex:0];
    }
    for (u32 i = 0; i < count; i++) {
        MTLScissorRect r = rect9(a+(copy ? 6 : 7+i*4),w,h,copy);
        if (!r.width) continue;
        [e setScissorRect:r];
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    }
    [e endEncoding];
    st.passes++;
    return 1;
}
