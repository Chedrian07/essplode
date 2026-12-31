// SPDX-License-Identifier: GPL-3.0-only
#include "../src/render.m"

void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void pc_kick(void) {}
u64 host_ns(void) { return 0; }

static u32 seed;
static u32 rnd(void) { return seed = seed * 1664525 + 1013904223, seed >> 8; }

// Exercise the same generator even on a host without a Metal device.
#define MSL(...) __VA_ARGS__
#define device
#define thread
#define constant const
#define clz(x) ((u32)__builtin_clz(x))
#define uint(x) ((u32)(x))
#define float(x) ((float)(x))
#define min(x,y) MIN(x,y)
#include "../src/tess.h"
#undef min
#undef float
#undef uint
#undef thread
#undef constant
#undef clz
#undef device
#undef MSL

static int limits(void) {
    for (u32 w = 1; w <= 32; w++)
        for (u32 cp = 0; cp <= 32; cp++)
            for (u32 input = 1; input <= 3; input++)
                for (u32 j = 0; j < 16; j++) {
                    u32 rec = j&8 ? 2 : 33, pc = j&8 ? 1 : 32;
                    u32 ds = cp ? (j&1 ? 33 : 3) : 0, gs = cp && j<2 ? 0 : j&2 ? 33 : 3;
                    u32 instances = j&1 ? 32 : 1, maxout = j&4 ? 1024 : 4;
                    Batch b = batch_limits(UINT64_MAX,2*w*rec,cp ? cp*rec+pc : 0,ds,input,gs,instances,maxout,UINT32_MAX);
                    if (!b.n || b.bytes > Scratch || (cp && (!b.window || b.window%input)) || (gs && !b.jobs)) return 0;
                    u64 size = 32ull*b.n*w*rec;
                    if (cp) size += (u64)b.n*((cp*rec+pc)*16+4)+36+(u64)b.window*(ds*16+16);
                    if (gs) size += (u64)b.jobs*(maxout*(gs*16+12)+4)+36;
                    if (size+10*255 > Scratch || (!cp && b.jobs != b.n*instances)) return 0;
                }
    return batch_limits(2000,6*33,3*33+32,3,3,0,1,0,2000*72).n == 2000 &&
        batch_limits(20000,2*33,0,0,1,3,1,4,0).n == 20000;
}

static int single(const struct UV *all, u32 n, u32 mode, float *f, u32 d, u32 part, u32 k, u32 step) {
    for (;k<n;k+=step) // one vertex at a time, as the vertex function asks for them
        for (u32 walk=0;walk<2;walk++) {
            struct Mesh one = {NULL,0,mode,0,0,k,1,.walk=walk};
            tess(&one,f,d,part);
            struct UV fast = corner_(f,d,part,mode,k);
            if (memcmp(&one.one,all+k,sizeof *all) || memcmp(&fast,all+k,sizeof *all)) return 0;
        }
    return 1;
}
static int domains(void) {
    static const float uneven[4][6] = {{1,64,1,64,64,2},{64,1,64,1,2,64},{1,1,1,1,1,1},{65,65,65,65,65,65}};
    static struct UV a[MaxDomain], b[MaxDomain];
    for (u32 d=1;d<=3;d++)
        for (u32 part=1;part<=4;part++) {
            float f[] = {65,65,65,65,65,65};
            struct Mesh m = {a,0,d == 1 ? 2 : 3,0,0,0,MaxDomain};
            tess(&m,f,d,part);
            u32 n = part == 3 ? 63 : 64;
            if (m.n != (d == 1 ? 64*n*2 : d == 2 ? (3*n*n-(n&1))*3/2 : 6*n*n)) return 0;
            m.n = 0, m.mode = 1;
            tess(&m,f,d,part);
            if (d == 3 && m.n != (n+1)*(n+1)) return 0;
            if (d == 1 && m.n != 64*(n+1)) return 0;
            for (int i=0;i<104;i++) {
                for (int j=0;j<6;j++) f[j] = i < 100 ? (rnd()%7000+1)*.01f : uneven[i-100][j];
                u32 stride = i < 100 ? 7 : 61;
                m.n = 0, m.mode = d == 1 ? 2 : 3;
                tess(&m,f,d,part);
                struct Mesh count = {.mode=m.mode, .countOnly=1};
                tess(&count,f,d,part);
                if (count.n != m.n) return 0;
                u32 skip = m.n/3, take = m.n/2;
                struct Mesh part_ = {b,0,m.mode,0,0,skip,take};
                tess(&part_,f,d,part);
                if (memcmp(b,a+skip,take*sizeof *a)) return 0;
                if (!single(a,m.n,m.mode,f,d,part,i%7,stride)) return 0;
                if (!m.n || m.n > MaxDomain || m.n % (d == 1 ? 2 : 3)) return 0;
                for (int j=0;j<m.n;j++) {
                    struct UV p = a[j];
                    if (!(p.x>=0 && p.y>=0 && p.z>=0 && p.x<=1 && p.y<=1 && p.z<=1)) return 0;
                    if (d == 2 && fabs(p.x+p.y+p.z-1)>1e-5) return 0;
                }
                if (d != 1) {
                    struct Mesh rev = {b,0,4,0,0,0,MaxDomain};
                    tess(&rev,f,d,part);
                    if (m.n != rev.n || !single(b,m.n,4,f,d,part,i%7,stride)) return 0;
                    for (int j=0;j<m.n;j+=3)
                        if (memcmp(a+j,b+j,sizeof *a) || memcmp(a+j+1,b+j+2,sizeof *a) || memcmp(a+j+2,b+j+1,sizeof *a)) return 0;
                }
                f[i%(d+1)] = i%3 == 0 ? NAN : i%3 == 1 ? 0 : -1;
                m.n = 0;
                tess(&m,f,d,part);
                if (m.n) return 0;
            }
        }
    return 1;
}

static int shader(const char *name, int stage) {
    static const char *suffix[] = {"ps","vs","gs","hs","ds"};
    NSData *data = [NSData dataWithContentsOfFile:[NSString stringWithFormat:@"tests/geo/%s-%s", name, suffix[stage]]];
    const u32 *b = data.bytes;
    if (data.length < 32 || b[7] > data.length / 4 - 8)
        return 0;
    for (u32 i = 0; i < b[7]; i++) {
        u32 off = b[8+i];
        if (off % 4 || off + 8ull > data.length)
            return 0;
        const u32 *p = b + off / 4;
        if (memcmp(p, "SHEX", 4) && memcmp(p, "SHDR", 4))
            continue;
        if (off + 8ull + p[1] > data.length)
            return 0;
        g->blob = [NSMutableData dataWithBytes:p + 2 length:p[1]];
        if (!command(SFC_SHADER, (u32[]){stage+1,stage,0,p[1]/4}, 4, 0, 0) ||
            !command(SFC_SET_SHADER, (u32[]){stage,stage+1}, 2, 0, 0))
            return 0;
        Shader *s = g->sh[stage];
        if (!s || s->bad)
            return 0;
        SmLink l = {.pull = stage == SM_VS, .primitive = stage == SM_PS, .rt = {5}};
        for (int i = 0; i < (stage == SM_DS ? 3 : 2); i++) {
            SmInfo info;
            char err[160], *m = sm4_msl(s->code, s->words, 0, 0, &l, &info, err);
            if (!m) {
                fprintf(stderr, "%s %s\n", name, err);
                return 0;
            }
            free(m);
            if (stage != SM_GS && stage != SM_DS) break;
            l.replay = i + 1, l.in = 2;
        }
        return 1;
    }
    return 0;
}
static RView *target(MTLPixelFormat f, u32 fmt) {
    RView *v = [RView new];
    v->r = [Res new], v->format = fmt;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:256 height:256 mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget, d.storageMode = MTLStorageModePrivate;
    v->t[0] = [dev newTextureWithDescriptor:d];
    return v;
}
static int near(const u8 *a, const u8 *b) {
    for (int j = 0; j < 4; j++)
        if (abs(a[j] - b[j]) > 3) return 0;
    return 1;
}
static int scene(const char *name, u32 topo, u32 n, u32 instances, int mode) {
    g = [Ctx new], g->dirty = 1;
    NSData *ref = [NSData dataWithContentsOfFile:[NSString stringWithFormat:@"tests/geo/%s-w", name]];
    if (ref.length != 256*256*4 || !shader(name, SM_VS) || !shader(name, SM_PS) ||
        !(topo < 33 ? shader(name, SM_GS) : shader(name, SM_HS) && shader(name, SM_DS))) {
        fprintf(stderr, "%s: fixture or translation failed\n", name);
        return 0;
    }
    if (!dev) return 1;
    set_object(6, target(MTLPixelFormatRGBA8Unorm, 28));
    set_object(7, target(MTLPixelFormatDepth32Float_Stencil8, 45));
    command(SFC_SET_TARGETS, (u32[]){7,1,6}, 3, 0, 0);
    add_clear(g->rtv[0]->t[0], -1, 0, (double[]){.1,.2,.3,1});
    add_clear(g->dsv->t[0], -1, 3, (double[]){1,1,0,0});
    command(SFC_RASTER, (u32[]){8,3,1,0,0,0,0,1,0,0}, 10, 0, 0);
    command(SFC_SET_RASTER, (u32[]){8}, 1, 0, 0);
    command(SFC_LAYOUT, (u32[]){9,2,0,0,0,6,0,0,1,0,12,28,0,0}, 14, 0, 0);
    command(SFC_SET_LAYOUT, (u32[]){9}, 1, 0, 0);
    command(SFC_SET_TOPOLOGY, &topo, 1, 0, 0);
    Res *vb = [Res new];
    vb->size = mode == 4 ? n*16 : topo < 33 ? 960 : 480, vb->s = store(vb->size, 1);
    set_object(10, vb);
    command(SFC_SET_VB, (u32[]){0,1,10,16,0}, 5, 0, 0);
    struct Vertex { float x,y,z; u32 c; } *v = (void *)bytes(vb->s);
    for (int i = 0; i < vb->size/16; i++) {
        v[i].x = (rnd()%2400)/1000.f - 1.2f, v[i].y = (rnd()%2400)/1000.f - 1.2f;
        v[i].z = (rnd()%1000)/1000.f, v[i].c = rnd(), v[i].c |= rnd()<<24;
    }
    if (mode == 4) {
        for (int pass = 0; pass < 2; pass++) {
            double start = [NSProcessInfo processInfo].systemUptime;
            u64 draws = st.draws;
            command(SFC_DRAW, (u32[]){n,1,0,0}, 4, 0, 0);
            end_enc();
            send();
            [cmd waitUntilCompleted];
            if (cmd.error || st.draws == draws) return 0;
            double ms = ([NSProcessInfo processInfo].systemUptime-start)*1000;
            if (pass) printf("%s: %u %s, %.3f ms (wall)\n",name,topo == 1 ? n : n/3,topo == 1 ? "points" : "patches",ms);
            cmd = nil;
            if (!pass) add_clear(g->dsv->t[0],-1,3,(double[]){1,1,0,0});
        }
        return 1;
    }
    int indexed = mode & 1;
    u32 draw[] = {n,instances,indexed,indexed ? -2 : 0,0};
    if (indexed) {
        Res *ib = [Res new];
        ib->size = (n+1)*2, ib->s = store(ib->size, 1);
        for (u32 i = 0; i < n; i++) ((u16 *)bytes(ib->s))[i+1] = i+2;
        set_object(11, ib);
        command(SFC_SET_IB, (u32[]){11,57,0}, 3, 0, 0);
    }
    if (mode == 8) {
        flush_clears(); // only work ahead leaves them to the pass of the draws
        u64 passes = st.passes, draws = st.draws;
        command(SFC_DRAW,(u32[]){n/2,1,0,0},4,0,0);
        command(SFC_DRAW,(u32[]){n/2,1,n/2,0},4,0,0);
        end_enc();
        if (st.passes != passes+1 || st.draws != draws+2) {
            fprintf(stderr,"%s: expanded draws did not share a pass\n", name);
            return 0;
        }
    } else if (mode & 2) {
        Res *args = [Res new];
        args->size = indexed ? 20 : 16, args->s = store(args->size, 1);
        memcpy(bytes(args->s), draw, args->size);
        set_object(12, args);
        command(SFC_DRAW_INDIRECT, (u32[]){indexed,12,0}, 3, 0, 0);
    } else
        command(indexed ? SFC_DRAW_INDEXED : SFC_DRAW, draw, indexed ? 5 : 4, 0, 0);
    id<MTLBuffer> out = [dev newBufferWithLength:ref.length options:MTLResourceStorageModeShared];
    [blit() copyFromTexture:g->rtv[0]->t[0] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(256,256,1)
        toBuffer:out destinationOffset:0 destinationBytesPerRow:1024 destinationBytesPerImage:ref.length];
    end_enc();
    send();
    [cmd waitUntilCompleted];
    if (cmd.error) { fprintf(stderr, "%s\n", cmd.error.localizedDescription.UTF8String); return 0; }
    cmd = nil;
    const u8 *a = out.contents, *b = ref.bytes;
    int wrong = 0, diff = 0, off = 0; // off: by any amount; diff: by more than 3, as in tests/win/d3d.c
    for (int i = 0; i < 65536; i++, a += 4) {
        off += memcmp(a, b + 4*i, 4) != 0;
        if (near(a, b + 4*i)) continue;
        diff++;
        int ok = 0;
        for (int y = i/256-1; y <= i/256+1; y++)
            for (int x = i%256-1; x <= i%256+1; x++)
                if ((u32)x < 256 && (u32)y < 256 && near(a, b + y*1024 + x*4)) ok = 1;
        wrong += !ok;
    }
    printf("%s%s%s: %d wrong, %d different, %d off by 3 or less\n", name, indexed ? " indexed" : "", mode & 2 ? " indirect" : "", wrong, diff, off - diff);
    return wrong <= 8 && diff <= 327;
}
static int constants(void) {
    g = [Ctx new];
    u32 code[] = {0x10050,0,0x04000059,0x208e46,0,2,
        0x06000036,0x1020f2,0,0x208e46,0,0,0x06000036,0x1020f2,1,0x208e46,0,1,0x0100003e};
    code[1] = sizeof code/4;
    g->blob = [NSMutableData dataWithBytes:code length:sizeof code];
    if (!command(SFC_SHADER,(u32[]){1,SM_VS,0,code[1]},4,0,0)) return 0;
    Shader *s = typed(1,[Shader class]);
    if (!s || s->bad || s->info.nbind != 1 || s->info.bind[0].size != 2) return 0;
    if (!dev) return 1;
    Res *r = g->cb[SM_VS][0] = [Res new];
    g->cbn[SM_VS][0] = ~0u;
    r->size = 16, r->s = store(32,1), r->gpu = 1;
    [blit() fillBuffer:r->s->b range:NSMakeRange(0,32) value:0x5a];
    end_enc();
    Buffer out = [dev newBufferWithLength:VBytes options:MTLResourceStorageModeShared];
    if (!run_stage(s,zeros,out,(u32[7]){1},zeros,zeros,zeros,1)) return 0;
    end_enc();
    send();
    [cmd waitUntilCompleted];
    if (cmd.error) return 0;
    cmd = nil;
    for (int i = 0; i < 32; i++)
        if (((u8 *)out.contents)[i] != (i < 16 ? 0x5a : 0)) return 0;
    return 1;
}
static int stream_output(void) {
    g = [Ctx new];
    if (!shader("geometry",SM_VS) || !shader("geometry",SM_GS)) return 0;
    u32 decl[] = {3,1,~0u,16,0,0,0,1,0,0,0,15};
    if (!command(SFC_SO_DECL,decl,12,0,0)) return 0;
    decl[0] = 8, decl[1] = 0, decl[3] = 12;
    if (command(SFC_SO_DECL,decl,12,0,0)) return 0;
    decl[3] = 16;
    if (!command(SFC_SO_DECL,decl,12,0,0)) return 0;
    if (!dev) return 1;
    Res *a = [Res new], *b = [Res new];
    a->d.dim = b->d.dim = 1;
    a->size = 208, a->s = store(224,1), b->size = 192, b->s = store(192,1);
    memset(bytes(a->s),0x5a,224);
    set_object(10,a), set_object(11,b);
    command(SFC_LAYOUT,(u32[]){9,1,0,0,0,6,0,0},8,0,0);
    command(SFC_SET_LAYOUT,(u32[]){9},1,0,0);
    command(SFC_SET_TOPOLOGY,(u32[]){1},1,0,0);
    command(SFC_QUERY,(u32[]){12,6},2,0,0);
    command(SFC_BEGIN,(u32[]){12},1,0,0);
    for (int i = 0; i < 3; i++) {
        command(SFC_SET_SO,(u32[]){1,10,i ? ~0u : 16},3,0,0);
        command(SFC_DRAW,(u32[]){1,1,0,0},4,0,0);
    }
    command(SFC_END,(u32[]){12,0,0},3,0,0);
    command(SFC_SET_SO,(u32[]){1,11,0},3,0,0);
    command(SFC_SET_SHADER,(u32[]){SM_GS,8},2,0,0);
    command(SFC_SET_VB,(u32[]){0,1,10,16,16},5,0,0);
    command(SFC_DRAW_AUTO,0,0,0,0);
    end_enc();
    send();
    [cmd waitUntilCompleted];
    if (cmd.error || !a->cursor || !b->cursor) return 0;
    cmd = nil;
    RState *q = state(12,SFC_QUERY);
    u32 written = 0, needed = 0;
    for (Store *s in q->parts) {
        const u32 *v = (const u32 *)bytes(s);
        written += v[0], needed += v[1];
    }
    for (int i = 0; i < 16; i++)
        if (bytes(a->s)[i] != 0x5a || bytes(a->s)[208+i] != 0x5a) return 0;
    return written == 4 && needed == 6 && *(u32 *)a->cursor.contents == 12 &&
        *(u32 *)b->cursor.contents == 12 && !memcmp(bytes(a->s)+16,bytes(b->s),192);
}
// Exercise the hot path even when Metal isn't available.
@interface BindingProbe : NSObject {
@public
    int full[2], offsets[2];
    NSUInteger at[2];
}
@end
@implementation BindingProbe
- (void)setVertexBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i { full[SM_VS]++; at[SM_VS] = o; }
- (void)setFragmentBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i { full[SM_PS]++; at[SM_PS] = o; }
- (void)setVertexBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i { offsets[SM_VS]++; at[SM_VS] = o; }
- (void)setFragmentBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i { offsets[SM_PS]++; at[SM_PS] = o; }
- (void)endEncoding {}
@end

static int binding_check(void) {
    BindingProbe *probe = [BindingProbe new];
    g = [Ctx new];
    re = (id)probe;
    chunk_now = [Chunk new];
    NSMutableData *data = [NSMutableData dataWithLength:512];
    chunk_now->b = (id)data;
    chunk_now->base = data.mutableBytes;
    Res *r = [Res new];
    r->d.dim = 1, r->size = 32, r->s = store(32, 0);
    set_object(OBJ_MAX - 1, r);
    if (RES(OBJ_MAX) || VIEW(OBJ_MAX - 1) || RES(OBJ_MAX - 1) != r) return 0;
    memset(bytes(r->s), 7, 32);
    g->topo = 4;
    for (int stage = SM_PS; stage <= SM_VS; stage++) {
        Shader *s = g->sh[stage] = [Shader new];
        s->info.nbind = 1;
        s->info.bind[0] = (SmBind){.kind = SM_CB};
        g->cb[stage][0] = r;
        track(r, cb_bit(stage, 0));
        render_buffer(stage, r->s->b, 0, 0);
        render_buffer(stage, r->s->b, 0, 0);
    }
    use_store(r);
    u32 a[15] = {OBJ_MAX - 1, 0, 0, 8, 0, 0, 16};
    if (!command(SFC_UPDATE, a, 15, NULL, 0) || !ready(nil, 0)) return 0;
    for (int i = 0; i < 32; i++)
        if (chunk_now->base[i] != 7 || bytes(r->s)[i] != (i < 8 || i >= 24 ? 7 : 0)) return 0;
    set_object(OBJ_MAX - 1, nil);
    if (RES(OBJ_MAX - 1)) return 0;
    end_enc();
    re = (id)probe;
    for (int stage = SM_PS; stage <= SM_VS; stage++) {
        if (probe->full[stage] != 1 || probe->offsets[stage] != 1 || probe->at[stage] != 256) return 0;
        render_buffer(stage, r->s->b, 256, 0);
        if (probe->full[stage] != 2) return 0;
    }
    end_enc();
    chunk_now = nil, g = nil;
    return 1;
}

// Tiny SM5 bytecode emitter for tessellation parity and mixed-draw tests.
typedef struct { u32 w[512]; u32 n, op; } SmAsm;
static void sm_op(SmAsm *a, u32 op, u32 extra) { a->op = a->n; a->w[a->n++] = (op & 0x7ff) | extra; }
static void sm_end(SmAsm *a) { a->w[a->op] |= (a->n - a->op) << 24; }
static u32 sm_reg(u32 type, u32 mask, u32 nidx, u32 mode) {
    return 2u | (mode << 2) | (mask << 4) | (type << 12) | (nidx << 20);
}
static u32 sm_dst(u32 type, u32 mask, u32 nidx) { return sm_reg(type, mask, nidx, 0); }
static u32 sm_src(u32 type, u32 swz, u32 nidx) { return sm_reg(type, swz, nidx, 1); }
static u32 sm_swz(u32 x, u32 y, u32 z, u32 w) { return x | (y << 2) | (z << 4) | (w << 6); }
static u32 sm_f32(float f) { u32 u; memcpy(&u, &f, 4); return u; }
static void sm_begin(SmAsm *a, u32 stage) { a->n = 0; a->w[a->n++] = (stage << 16) | 0x50; a->w[a->n++] = 0; }
static int sm_install(SmAsm *a, u32 id, u32 stage) {
    a->w[1] = a->n;
    g->blob = [NSMutableData dataWithBytes:a->w length:a->n * 4];
    if (!command(SFC_SHADER, (u32[]){id, stage, 0, a->n}, 4, 0, 0)) return 0;
    Shader *s = typed(id, [Shader class]);
    return s && !s->bad;
}
static int mk_vs(u32 id, int use_cb) {
    SmAsm a; sm_begin(&a, SM_VS);
    if (use_cb) { sm_op(&a, 89, 0); a.w[a.n++] = sm_src(8, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 2; sm_end(&a); }
    sm_op(&a, 95, 0); a.w[a.n++] = sm_dst(1, 15, 1); a.w[a.n++] = 0; sm_end(&a);
    sm_op(&a, 95, 0); a.w[a.n++] = sm_dst(1, 15, 1); a.w[a.n++] = 1; sm_end(&a);
    sm_op(&a, 103, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0; a.w[a.n++] = 1; sm_end(&a);
    sm_op(&a, 101, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 1; sm_end(&a);
    if (use_cb) {
        sm_op(&a, 0, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(1, 0xe4, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(8, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 0; sm_end(&a);
        sm_op(&a, 56, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(1, 0xe4, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(8, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 1; sm_end(&a);
    } else {
        sm_op(&a, 54, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0; a.w[a.n++] = sm_src(1, 0xe4, 1); a.w[a.n++] = 0; sm_end(&a);
        sm_op(&a, 54, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 1; a.w[a.n++] = sm_src(1, 0xe4, 1); a.w[a.n++] = 1; sm_end(&a);
    }
    sm_op(&a, 62, 0); sm_end(&a);
    return sm_install(&a, id, SM_VS);
}
// The same instructions in one line each, for the shaders of trims().
#define SM(op, ...) sm_put(&a, op, (const u32[]){__VA_ARGS__}, sizeof (const u32[]){__VA_ARGS__} / 4)
static void sm_put(SmAsm *a, u32 op, const u32 *w, size_t n) {
    sm_op(a, op, 0);
    memcpy(a->w + a->n, w, n * 4), a->n += n;
    sm_end(a);
}
enum { CONTROL = 1, DYN_WRITE = 2, DYN_READ = 4, GEOMETRY = 8, STREAM = 16, PLAIN = 32 }; // PLAIN: no tessellation
enum { REL0 = 2u << 22, REL1 = 2u << 25, REL0_IMM = 3u << 22, IMM1 = 1 | 4 << 12, IMM4 = 2 | 4 << 12, ALL = 0xe4 };
// Copies registers 0, 1 and 3 of each vertex, and adds register 6, which the vertex shader does not have.
static void hs_control(SmAsm *p, int flags) {
    SmAsm a = *p;
    u32 cp = sm_reg(22, 0, 0, 0), r0x = sm_src(0, 0, 1);
    sm_op(&a, 114, 0); sm_end(&a);
    SM(95, cp);
    SM(101, sm_dst(2, 15, 1), 0); SM(101, sm_dst(2, 15, 1), 1); SM(101, sm_dst(2, 3, 1), 3);
    SM(104, 1);
    SM(54, sm_dst(0, 1, 1), 0, IMM1, 3);
    SM(54, sm_dst(2, 15, 1), 0, sm_src(25, ALL, 2) | REL0, cp, 0);
    SM(0, sm_dst(2, 15, 1), 1, sm_src(25, ALL, 2) | REL0, cp, 1, sm_src(25, ALL, 2) | REL0, cp, 6);
    if (flags & DYN_WRITE) SM(54, sm_dst(2, 3, 1) | REL0, r0x, 0, sm_src(25, ALL, 2) | REL0, cp, 3);
    else if (flags & DYN_READ) SM(54, sm_dst(2, 3, 1), 3, sm_src(25, ALL, 2) | REL0 | REL1, cp, r0x, 0);
    else SM(54, sm_dst(2, 3, 1), 3, sm_src(25, ALL, 2) | REL0, cp, 3);
    sm_op(&a, 62, 0); sm_end(&a);
    *p = a;
}
static int mk_hs_with(u32 id, u32 domain, u32 part, u32 topo, int flags) { // flags < 0: factors only
    u32 cp = domain + 1;
    SmAsm a; sm_begin(&a, SM_HS);
    sm_op(&a, 113, 0); sm_end(&a);
    sm_op(&a, 147, cp << 11); sm_end(&a);
    sm_op(&a, 148, cp << 11); sm_end(&a);
    sm_op(&a, 149, domain << 11); sm_end(&a);
    sm_op(&a, 150, part << 11); sm_end(&a);
    sm_op(&a, 151, topo << 11); sm_end(&a);
    sm_op(&a, 89, 0); a.w[a.n++] = sm_src(8, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 8; sm_end(&a);
    if (flags >= 0 && flags & CONTROL) hs_control(&a, flags);
    sm_op(&a, 115, 0); sm_end(&a);
    sm_op(&a, 104, 0); a.w[a.n++] = 1; sm_end(&a);
    sm_op(&a, 95, 0); a.w[a.n++] = sm_reg(11, 0, 0, 0); sm_end(&a);
    static const u32 sv_iso[2] = {22, 21};
    static const u32 sv_tri[4] = {17, 18, 19, 20};
    static const u32 sv_quad[6] = {11, 12, 13, 14, 15, 16};
    const u32 *sv = domain == 1 ? sv_iso : domain == 2 ? sv_tri : sv_quad;
    u32 nf = domain == 1 ? 2 : domain == 2 ? 4 : 6;
    for (u32 k = 0; k < nf; k++) {
        sm_op(&a, 103, 0);
        a.w[a.n++] = sm_dst(2, 1u << (k & 3), 1);
        a.w[a.n++] = k >> 2;
        a.w[a.n++] = sv[k];
        sm_end(&a);
    }
    sm_op(&a, 1, 0); a.w[a.n++] = sm_dst(0, 1, 1); a.w[a.n++] = 0;
    a.w[a.n++] = sm_reg(11, 0, 0, 0); a.w[a.n++] = 1 | (4 << 12); a.w[a.n++] = 3; sm_end(&a);
    sm_op(&a, 54, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0;
    a.w[a.n++] = sm_src(8, 0xe4, 2) | (2u << 25); a.w[a.n++] = 0; a.w[a.n++] = sm_src(0, 0, 1); a.w[a.n++] = 0; sm_end(&a);
    if (nf > 4) {
        sm_op(&a, 54, 0); a.w[a.n++] = sm_dst(2, 3, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(8, 0xe4, 2) | (3u << 25); a.w[a.n++] = 0; a.w[a.n++] = 4; a.w[a.n++] = sm_src(0, 0, 1); a.w[a.n++] = 0; sm_end(&a);
    }
    if (flags >= 0) { // another patch constant: a control point's register 3 and a number
        SM(101, sm_dst(2, 5, 1), 5);
        SM(54, sm_dst(0, 1, 1), 0, IMM1, 5);
        SM(54, sm_dst(2, 1, 1), 5, sm_src(flags & CONTROL ? 26 : 25, 0x55, 2), 1, 3);
        if (flags & DYN_WRITE) SM(54, sm_dst(2, 4, 1) | REL0, sm_src(0, 0, 1), 0, IMM1, sm_f32(0.1f));
        else SM(54, sm_dst(2, 4, 1), 5, IMM1, sm_f32(0.1f));
    }
    sm_op(&a, 62, 0); sm_end(&a);
    return sm_install(&a, id, SM_HS);
}
static int mk_hs(u32 id, u32 domain, u32 part, u32 topo) { return mk_hs_with(id, domain, part, topo, -1); }
static int mk_ds(u32 id, u32 domain, int with_tex) {
    u32 cp = domain + 1;
    SmAsm a; sm_begin(&a, SM_DS);
    sm_op(&a, 147, cp << 11); sm_end(&a);
    sm_op(&a, 149, domain << 11); sm_end(&a);
    sm_op(&a, 89, 0); a.w[a.n++] = sm_src(8, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 2; sm_end(&a);
    if (with_tex) {
        sm_op(&a, 88, 3 << 11); a.w[a.n++] = sm_src(7, 0xe4, 1); a.w[a.n++] = 0; a.w[a.n++] = 0x5555; sm_end(&a);
        sm_op(&a, 90, 0); a.w[a.n++] = sm_src(6, 0xe4, 1); a.w[a.n++] = 0; sm_end(&a);
    }
    sm_op(&a, 104, 0); a.w[a.n++] = 4; sm_end(&a);
    sm_op(&a, 95, 0); a.w[a.n++] = sm_dst(28, 7, 0); sm_end(&a);
    sm_op(&a, 95, 0); a.w[a.n++] = sm_reg(11, 0, 0, 0); sm_end(&a);
    sm_op(&a, 95, 0); a.w[a.n++] = sm_dst(26, 15, 2); a.w[a.n++] = cp; a.w[a.n++] = 0; sm_end(&a);
    sm_op(&a, 103, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0; a.w[a.n++] = 1; sm_end(&a);
    sm_op(&a, 101, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 1; sm_end(&a);
    if (domain == 1) {
        sm_op(&a, 0, 0); a.w[a.n++] = sm_dst(0, 1, 1); a.w[a.n++] = 1;
        a.w[a.n++] = 1 | (4 << 12); a.w[a.n++] = sm_f32(1.0f);
        a.w[a.n++] = sm_src(28, 0, 0) | (1u << 31); a.w[a.n++] = 1 | (1 << 6); sm_end(&a);
        sm_op(&a, 56, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(0, 0, 1); a.w[a.n++] = 1; sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 1; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(28, 0, 0);
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 0; sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(0, 2, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(28, sm_swz(1,1,1,1), 0);
        a.w[a.n++] = 1 | (4 << 12); a.w[a.n++] = sm_f32(0.4f);
        a.w[a.n++] = sm_src(0, sm_swz(1,1,1,1), 1); a.w[a.n++] = 0; sm_end(&a);
    } else if (domain == 2) {
        sm_op(&a, 56, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(28, 0, 0); sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 1; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(28, sm_swz(1,1,1,1), 0);
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 0; sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 2; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(28, sm_swz(2,2,2,2), 0);
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 0; sm_end(&a);
    } else {
        sm_op(&a, 0, 0); a.w[a.n++] = sm_dst(0, 3, 1); a.w[a.n++] = 3;
        a.w[a.n++] = 2 | (4 << 12); a.w[a.n++] = sm_f32(1.0f); a.w[a.n++] = sm_f32(1.0f); a.w[a.n++] = 0; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(28, 0xe4, 0) | (1u << 31); a.w[a.n++] = 1 | (1 << 6); sm_end(&a);
        sm_op(&a, 56, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(0, 0, 1); a.w[a.n++] = 3; sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 1; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(28, 0, 0);
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 1; sm_end(&a);
        sm_op(&a, 56, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 2;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 2; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(0, 0, 1); a.w[a.n++] = 3; sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 2;
        a.w[a.n++] = sm_src(26, 0xe4, 2); a.w[a.n++] = 3; a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(28, 0, 0);
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 2; sm_end(&a);
        sm_op(&a, 56, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(0, sm_swz(1,1,1,1), 1); a.w[a.n++] = 3; sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 2;
        a.w[a.n++] = sm_src(28, sm_swz(1,1,1,1), 0);
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 0; sm_end(&a);
    }
    sm_op(&a, 0, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0;
    a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 0;
    a.w[a.n++] = sm_src(8, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 0; sm_end(&a);
    if (with_tex) {
        sm_op(&a, 72, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(28, sm_swz(0,1,0,0), 0);
        a.w[a.n++] = sm_src(7, 0xe4, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(6, 0xe4, 1); a.w[a.n++] = 0;
        a.w[a.n++] = 1 | (4 << 12); a.w[a.n++] = 0; sm_end(&a);
        sm_op(&a, 56, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(8, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 1; sm_end(&a);
    } else {
        sm_op(&a, 86, 0); a.w[a.n++] = sm_dst(0, 1, 1); a.w[a.n++] = 1; a.w[a.n++] = sm_reg(11, 0, 0, 0); sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(0, 15, 1); a.w[a.n++] = 1;
        a.w[a.n++] = 2 | (4 << 12); a.w[a.n++] = sm_f32(0.1f); a.w[a.n++] = sm_f32(0.1f); a.w[a.n++] = sm_f32(0.2f); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(0, 0, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(8, 0xe4, 2); a.w[a.n++] = 0; a.w[a.n++] = 1; sm_end(&a);
        sm_op(&a, 0, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(0, 0xe4, 1); a.w[a.n++] = 1;
        a.w[a.n++] = sm_src(28, sm_swz(0,1,2,2), 0); sm_end(&a);
    }
    sm_op(&a, 62, 0); sm_end(&a);
    return sm_install(&a, id, SM_DS);
}
static int mk_ps(u32 id, int with_pid) {
    SmAsm a; sm_begin(&a, SM_PS);
    sm_op(&a, 104, 0); a.w[a.n++] = 1; sm_end(&a);
    sm_op(&a, 98, 2 << 11); a.w[a.n++] = sm_dst(1, 15, 1); a.w[a.n++] = 1; sm_end(&a);
    if (with_pid) {
        sm_op(&a, 99, 1 << 11); a.w[a.n++] = sm_dst(1, 1, 1); a.w[a.n++] = 2; a.w[a.n++] = 7; sm_end(&a);
    }
    sm_op(&a, 101, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0; sm_end(&a);
    if (with_pid) {
        sm_op(&a, 86, 0); a.w[a.n++] = sm_dst(0, 1, 1); a.w[a.n++] = 0; a.w[a.n++] = sm_src(1, 0, 1); a.w[a.n++] = 2; sm_end(&a);
        sm_op(&a, 50, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0;
        a.w[a.n++] = 2 | (4 << 12); a.w[a.n++] = 0; a.w[a.n++] = 0; a.w[a.n++] = sm_f32(0.08f); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(0, 0, 1); a.w[a.n++] = 0;
        a.w[a.n++] = sm_src(1, 0xe4, 1); a.w[a.n++] = 1; sm_end(&a);
    } else {
        sm_op(&a, 54, 0); a.w[a.n++] = sm_dst(2, 15, 1); a.w[a.n++] = 0; a.w[a.n++] = sm_src(1, 0xe4, 1); a.w[a.n++] = 1; sm_end(&a);
    }
    sm_op(&a, 62, 0); sm_end(&a);
    return sm_install(&a, id, SM_PS);
}
// Inputs: position, colour, SV_VertexID. Outputs: 0 position, 1 colour, 3.y only, and in a wide one 12 as well.
static int trim_vs(u32 id, int flags, int wide) {
    SmAsm a; sm_begin(&a, SM_VS);
    SM(95, sm_dst(1, 15, 1), 0); SM(95, sm_dst(1, 15, 1), 1); SM(96, sm_dst(1, 1, 1), 2, 6);
    SM(103, sm_dst(2, 15, 1), 0, 1); SM(101, sm_dst(2, 15, 1), 1); SM(101, sm_dst(2, 2, 1), 3);
    if (wide) SM(101, sm_dst(2, 15, 1), 12);
    SM(104, 1);
    SM(54, sm_dst(0, 1, 1), 0, IMM1, 1);
    SM(86, sm_dst(0, 2, 1), 0, sm_src(1, 0, 1), 2);
    SM(54, sm_dst(2, 15, 1), 0, sm_src(1, ALL, 1), 0);
    if (flags & DYN_WRITE) {
        SM(54, sm_dst(2, 15, 1), 1, sm_src(1, ALL, 1) | REL0, sm_src(0, 0, 1), 0);
        SM(56, sm_dst(2, 2, 1) | REL0_IMM, 2, sm_src(0, 0, 1), 0, sm_src(0, 0x55, 1), 0, IMM1, sm_f32(0.02f));
    } else {
        SM(54, sm_dst(2, 15, 1), 1, sm_src(1, ALL, 1), 1);
        SM(56, sm_dst(2, 2, 1), 3, sm_src(0, 0x55, 1), 0, IMM1, sm_f32(0.02f));
    }
    if (wide) SM(54, sm_dst(2, 15, 1), 12, sm_src(1, ALL, 1), 0);
    sm_op(&a, 62, 0); sm_end(&a);
    return sm_install(&a, id, SM_VS);
}
// Interpolates registers 0, 1 and 3 and adds what no shader writes: patch constant 9 and register 7. Writes 0, 1 and 2.w.
static int trim_ds(u32 id, int flags) {
    SmAsm a; sm_begin(&a, SM_DS);
    static const u32 from[3] = {0, 1, 3};
    u32 r3x = sm_src(0, 0, 1);
    sm_op(&a, 147, 3 << 11); sm_end(&a);
    sm_op(&a, 149, 2 << 11); sm_end(&a);
    SM(103, sm_dst(2, 15, 1), 0, 1); SM(101, sm_dst(2, 15, 1), 1); SM(101, sm_dst(2, 8, 1), 2);
    SM(104, 4);
    for (u32 k = 0; k < 3; k++) {
        SM(56, sm_dst(0, 15, 1), k, sm_src(25, ALL, 2), 0, from[k], sm_src(28, 0, 0));
        SM(50, sm_dst(0, 15, 1), k, sm_src(25, ALL, 2), 1, from[k], sm_src(28, 0x55, 0), sm_src(0, ALL, 1), k);
        SM(50, sm_dst(0, 15, 1), k, sm_src(25, ALL, 2), 2, from[k], sm_src(28, 0xaa, 0), sm_src(0, ALL, 1), k);
    }
    SM(0, sm_dst(0, 15, 1), 1, sm_src(0, ALL, 1), 1, sm_src(0, sm_swz(0, 1, 0, 1), 1), 2);
    SM(0, sm_dst(0, 15, 1), 1, sm_src(0, ALL, 1), 1, sm_src(27, sm_swz(0, 2, 0, 2), 1), 5);
    SM(54, sm_dst(0, 1, 1), 3, IMM1, 7);
    if (flags & DYN_READ) {
        SM(0, sm_dst(0, 15, 1), 1, sm_src(0, ALL, 1), 1, sm_src(27, ALL, 1) | REL0_IMM, 2, r3x, 3);
        SM(0, sm_dst(0, 15, 1), 1, sm_src(0, ALL, 1), 1, sm_src(25, ALL, 2) | REL1, 2, r3x, 3);
    } else {
        SM(0, sm_dst(0, 15, 1), 1, sm_src(0, ALL, 1), 1, sm_src(27, ALL, 1), 9);
        SM(0, sm_dst(0, 15, 1), 1, sm_src(0, ALL, 1), 1, sm_src(25, ALL, 2), 2, 7);
    }
    SM(54, sm_dst(2, 15, 1), 0, sm_src(0, ALL, 1), 0);
    SM(54, sm_dst(2, 15, 1), 1, sm_src(0, ALL, 1), 1);
    SM(54, sm_dst(2, 8, 1), 2, sm_src(0, 0x55, 1), 2);
    sm_op(&a, 62, 0); sm_end(&a);
    return sm_install(&a, id, SM_DS);
}
// Passes triangles on; the colour gets register 2.w and register 6, which no shader before it has.
static int trim_gs(u32 id, int flags) {
    SmAsm a; sm_begin(&a, SM_GS);
    sm_op(&a, 93, 3 << 11); sm_end(&a);
    SM(97, sm_dst(1, 15, 2), 3, 0, 1); SM(95, sm_dst(1, 15, 2), 3, 1);
    SM(104, 2);
    sm_op(&a, 92, 5 << 11); sm_end(&a);
    SM(103, sm_dst(2, 15, 1), 0, 1); SM(101, sm_dst(2, 15, 1), 1);
    SM(94, 3);
    SM(54, sm_dst(0, 1, 1), 1, IMM1, 6);
    for (u32 i = 0; i < 3; i++) {
        SM(54, sm_dst(2, 15, 1), 0, sm_src(1, ALL, 2), i, 0);
        SM(0, sm_dst(0, 15, 1), 0, sm_src(1, ALL, 2), i, 1, sm_src(1, 0xff, 2), i, 2);
        if (flags & DYN_READ) SM(0, sm_dst(2, 15, 1), 1, sm_src(0, ALL, 1), 0, sm_src(1, ALL, 2) | REL1, i, sm_src(0, 0, 1), 1);
        else SM(0, sm_dst(2, 15, 1), 1, sm_src(0, ALL, 1), 0, sm_src(1, ALL, 2), i, 6);
        sm_op(&a, 19, 0); sm_end(&a);
    }
    sm_op(&a, 62, 0); sm_end(&a);
    return sm_install(&a, id, SM_GS);
}
static RView *solid_tex(u32 rgba) {
    RView *v = [RView new];
    v->r = [Res new], v->format = 28, v->mips = 1, v->layers = 1;
    v->r->d.dim = 3, v->r->d.width = v->r->d.height = 4, v->r->d.mips = 1, v->r->d.array = 1;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget, d.storageMode = MTLStorageModeShared;
    v->r->t = v->t[3] = [dev newTextureWithDescriptor:d];
    u32 px[16];
    for (int i = 0; i < 16; i++) px[i] = rgba;
    [v->r->t replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:px bytesPerRow:16];
    return v;
}
static RView *target_sz(MTLPixelFormat f, u32 fmt, u32 sz) {
    RView *v = [RView new];
    v->r = [Res new], v->format = fmt;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:sz height:sz mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget, d.storageMode = MTLStorageModePrivate;
    v->t[0] = [dev newTextureWithDescriptor:d];
    return v;
}
static int tess_matrix(void) {
    if (!dev) return 1;
    static const float factors[] = {0.0f, 1.0f, 1.5f, 2.7f, 7.0f, 63.9f, 64.0f};
    const u32 sz = 64;
    u8 ref[64*64*4], got[64*64*4];
    int total = 0;
    for (u32 d = 1; d <= 3; d++) {
        u32 cp = d + 1, topo = 32 + cp;
        u32 topos[3];
        int ntopos = d == 1 ? 2 : 3;
        if (d == 1) topos[0] = 1, topos[1] = 2;
        else topos[0] = 1, topos[1] = 3, topos[2] = 4;
        for (u32 part = 1; part <= 4; part++) {
            for (int ti = 0; ti < ntopos; ti++) {
                u32 tp = topos[ti];
                for (int fi = 0; fi < (int)(sizeof factors / sizeof *factors); fi++) @autoreleasepool {
                    float fac = factors[fi];
                    for (int pass = 0; pass < 2; pass++) {
                        if (pass) setenv("TESS_COMPUTE", "1", 1);
                        else unsetenv("TESS_COMPUTE");
                        g = [Ctx new], g->dirty = 1;
                        if (!mk_vs(1, 0) || !mk_hs(2, d, part, tp) || !mk_ds(3, d, 0) || !mk_ps(4, 1)) {
                            fprintf(stderr, "tess_matrix: shader build failed d=%u part=%u tp=%u\n", d, part, tp);
                            unsetenv("TESS_COMPUTE");
                            return 0;
                        }
                        command(SFC_SET_SHADER, (u32[]){SM_VS, 1}, 2, 0, 0);
                        command(SFC_SET_SHADER, (u32[]){SM_HS, 2}, 2, 0, 0);
                        command(SFC_SET_SHADER, (u32[]){SM_DS, 3}, 2, 0, 0);
                        command(SFC_SET_SHADER, (u32[]){SM_PS, 4}, 2, 0, 0);
                        set_object(6, target_sz(MTLPixelFormatRGBA8Unorm, 28, sz));
                        command(SFC_SET_TARGETS, (u32[]){0, 1, 6}, 3, 0, 0);
                        add_clear(g->rtv[0]->t[0], -1, 0, (double[]){0.0, 0.0, 0.0, 1.0});
                        // Cull mode NONE so CW/CCW both draw, plus separate check for CW/CCW with back-face culling on pass.
                        // Use back-face culling (3) for tri_cw / tri_ccw so winding differences would immediately show!
                        u32 cull = (tp == 3 || tp == 4) ? 3 : 1;
                        command(SFC_RASTER, (u32[]){8, 3, cull, 0, 0, 0, 0, 1, 0, 0}, 10, 0, 0);
                        command(SFC_SET_RASTER, (u32[]){8}, 1, 0, 0);
                        command(SFC_LAYOUT, (u32[]){9, 2, 0, 0, 0, 2, 0, 0, 1, 0, 16, 2, 0, 0}, 14, 0, 0);
                        command(SFC_SET_LAYOUT, (u32[]){9}, 1, 0, 0);
                        command(SFC_SET_TOPOLOGY, &topo, 1, 0, 0);
                        // 4 patches: patch 0 culled (0), patch 1 active (fac), patch 2 culled (NAN), patch 3 active (fac)
                        Res *vb = [Res new];
                        vb->d.dim = 1, vb->size = 4 * cp * 32, vb->s = store(vb->size, 1);
                        float *vp = (float *)bytes(vb->s);
                        static const float tri_cw[3][2] = {{-0.8f,-0.8f},{0.0f,0.8f},{0.8f,-0.8f}};
                        static const float tri_ccw[3][2] = {{-0.8f,-0.8f},{0.8f,-0.8f},{0.0f,0.8f}};
                        static const float quad_ccw[4][2] = {{-0.8f,-0.8f},{0.8f,-0.8f},{-0.8f,0.8f},{0.8f,0.8f}};
                        static const float quad_cw[4][2] = {{-0.8f,0.8f},{0.8f,0.8f},{-0.8f,-0.8f},{0.8f,-0.8f}};
                        static const float iso_pts[2][2] = {{-0.8f,-0.2f},{0.8f,-0.2f}};
                        for (u32 p = 0; p < 4; p++) {
                            float ox = (p & 1) ? 0.05f : -0.05f;
                            for (u32 c = 0; c < cp; c++) {
                                float x = d == 1 ? iso_pts[c][0] : d == 2 ? (tp == 4 ? tri_ccw[c][0] : tri_cw[c][0]) : (tp == 4 ? quad_ccw[c][0] : quad_cw[c][0]);
                                float y = d == 1 ? iso_pts[c][1] : d == 2 ? (tp == 4 ? tri_ccw[c][1] : tri_cw[c][1]) : (tp == 4 ? quad_ccw[c][1] : quad_cw[c][1]);
                                float *q = vp + (p * cp + c) * 8;
                                q[0] = x + ox; q[1] = y; q[2] = 0.5f; q[3] = 1.0f;
                                q[4] = 0.2f; q[5] = 0.3f; q[6] = 0.4f; q[7] = 1.0f;
                            }
                        }
                        set_object(10, vb);
                        command(SFC_SET_VB, (u32[]){0, 1, 10, 32, 0}, 5, 0, 0);
                        // HS CB: 8 float4s: [0..3]=outer per patch, [4..7]=inside per patch
                        Res *hscb = [Res new];
                        hscb->d.dim = 1, hscb->size = 8 * 16, hscb->s = store(hscb->size, 1);
                        float *hf = (float *)bytes(hscb->s);
                        for (int p = 0; p < 4; p++) {
                            float f = p == 0 ? 0.0f : p == 2 ? NAN : fac;
                            for (int k = 0; k < 4; k++) hf[p * 4 + k] = f, hf[(p + 4) * 4 + k] = f;
                        }
                        set_object(11, hscb);
                        command(SFC_SET_CB, (u32[]){SM_HS, 0, 11}, 3, 0, 0);
                        // DS CB: [0]=pos offset, [1]=tint
                        Res *dscb = [Res new];
                        dscb->d.dim = 1, dscb->size = 32, dscb->s = store(32, 1);
                        float dsv[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.15f, 0.2f, 0.1f, 1.0f};
                        memcpy(bytes(dscb->s), dsv, sizeof dsv);
                        set_object(12, dscb);
                        command(SFC_SET_CB, (u32[]){SM_DS, 0, 12}, 3, 0, 0);
                        command(SFC_DRAW, (u32[]){4 * cp, 2, 0, 0}, 4, 0, 0);
                        id<MTLBuffer> out = [dev newBufferWithLength:sz * sz * 4 options:MTLResourceStorageModeShared];
                        [blit() copyFromTexture:g->rtv[0]->t[0] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(sz,sz,1)
                            toBuffer:out destinationOffset:0 destinationBytesPerRow:sz * 4 destinationBytesPerImage:sz * sz * 4];
                        end_enc();
                        send();
                        [cmd waitUntilCompleted];
                        if (cmd.error) {
                            fprintf(stderr, "tess_matrix: GPU error d=%u part=%u tp=%u fac=%g\n", d, part, tp, fac);
                            cmd = nil; unsetenv("TESS_COMPUTE");
                            return 0;
                        }
                        cmd = nil;
                        memcpy(pass ? ref : got, out.contents, sz * sz * 4);
                    }
                    if (memcmp(got, ref, sz * sz * 4) != 0) {
                        fprintf(stderr, "tess_matrix: MISMATCH d=%u part=%u tp=%u fac=%g\n", d, part, tp, fac);
                        unsetenv("TESS_COMPUTE");
                        return 0;
                    }
                    int lit = 0;
                    for (u32 i = 0; i < sz * sz; i++)
                        if (got[i * 4] || got[i * 4 + 1] || got[i * 4 + 2]) lit++;
                    if (fac == 0.0f && lit != 0) {
                        fprintf(stderr, "tess_matrix: culled factor=0 drew %d pixels d=%u part=%u tp=%u\n", lit, d, part, tp);
                        unsetenv("TESS_COMPUTE");
                        return 0;
                    }
                    if (fac > 0.0f && lit == 0) {
                        fprintf(stderr, "tess_matrix: active factor=%g drew 0 pixels d=%u part=%u tp=%u\n", fac, d, part, tp);
                        unsetenv("TESS_COMPUTE");
                        return 0;
                    }
                    total++;
                }
            }
        }
    }
    unsetenv("TESS_COMPUTE");
    printf("tess_matrix: %d (domain x partition x topology x factor) cases matched pixel-for-pixel\n", total);
    return 1;
}
// Records trimmed to the registers used against full ones (TESS_FULL=1). Each run draws twice with vertex
// shaders of different sizes and the same later shaders, whose pipelines must fit both.
static int trim_run(int flags, int full, u8 *out, size_t size) {
    const u32 sz = 64, tess = !(flags & PLAIN);
    setenv("TESS_FULL", full ? "1" : "0", 1);
    g = [Ctx new], g->dirty = 1;
    if (!trim_vs(1, flags, 0) || !trim_vs(2, flags, 1) || !mk_ps(3, 0)) return 0;
    if (tess && (!mk_hs_with(4, 2, 1, 3, flags) || !trim_ds(5, flags))) return 0;
    if (flags & GEOMETRY && !trim_gs(6, flags)) return 0;
    Shader *vs = typed(1, Shader.class), *wide = typed(2, Shader.class), *hs = typed(4, Shader.class);
    int dyn = full || flags & DYN_WRITE;
    if (vs->info.inputs != (dyn ? 33 : 4) || vs->info.record != (dyn ? 33 : 5) || wide->info.record != (dyn ? 33 : 14) ||
        (tess && hs->info.patch != (dyn ? 32 : 6)) || (flags & CONTROL && hs->info.record != (dyn ? 33 : 5))) return 0;
    if (!dev) return 1;
    Res *so = [Res new];
    so->d.dim = 1, so->size = (u32)(size - sz*sz*4), so->s = store(so->size, 1);
    memset(bytes(so->s), 0x5a, so->size);
    if (flags & STREAM) { // position, colour and a register that nobody writes
        u32 decl[] = {6, !!(flags & GEOMETRY), 0, 48,0,0,0, 3, 0,0,0,15, 0,0,1,15, 0,0,9,15};
        if (!command(SFC_SO_DECL, decl, 20, 0, 0)) return 0;
        set_object(10, so);
        command(SFC_SET_SO, (u32[]){1, 10, 0}, 3, 0, 0);
    }
    if (tess) command(SFC_SET_SHADER, (u32[]){SM_HS, 4}, 2, 0, 0), command(SFC_SET_SHADER, (u32[]){SM_DS, 5}, 2, 0, 0);
    if (flags & (GEOMETRY|STREAM)) command(SFC_SET_SHADER, (u32[]){SM_GS, 6}, 2, 0, 0);
    command(SFC_SET_SHADER, (u32[]){SM_PS, 3}, 2, 0, 0);
    set_object(11, target_sz(MTLPixelFormatRGBA8Unorm, 28, sz));
    command(SFC_SET_TARGETS, (u32[]){0, 1, 11}, 3, 0, 0);
    add_clear(g->rtv[0]->t[0], -1, 0, (double[]){0, 0, 0, 1});
    command(SFC_RASTER, (u32[]){12, 3, 1, 0, 0, 0, 0, 1, 0, 0}, 10, 0, 0);
    command(SFC_SET_RASTER, (u32[]){12}, 1, 0, 0);
    // The third element is one that the shaders do not declare: it must not land in the next vertex.
    command(SFC_LAYOUT, (u32[]){13, 3, 0,0,0,2,0,0, 1,0,16,2,0,0, 7,0,0,2,0,0}, 20, 0, 0);
    command(SFC_SET_LAYOUT, (u32[]){13}, 1, 0, 0);
    command(SFC_SET_TOPOLOGY, (u32[]){tess ? 35 : 4}, 1, 0, 0);
    Res *vb = [Res new], *cb = [Res new];
    vb->d.dim = cb->d.dim = 1;
    vb->size = 12 * 32, vb->s = store(vb->size, 1);
    cb->size = 8 * 16, cb->s = store(cb->size, 1);
    for (int i = 0; i < 12; i++) {
        float x = (i/3%2 ? 0.45f : -0.45f) + (i%3 - 1) * 0.4f, y = (i/6 ? 0.45f : -0.45f) + (i%3 == 1 ? 0.4f : -0.4f);
        float v[8] = {x, y, 0.5f, 1, 0.1f*(i%4), 0.1f*(i%3), 0.05f*(i%5), 0.5f};
        memcpy(bytes(vb->s) + i*32, v, 32);
    }
    for (int i = 0; i < 32; i++) ((float *)bytes(cb->s))[i] = 2 + i%4;
    set_object(14, vb), set_object(15, cb);
    command(SFC_SET_VB, (u32[]){0, 1, 14, 32, 0}, 5, 0, 0);
    command(SFC_SET_CB, (u32[]){SM_HS, 0, 15}, 3, 0, 0);
    for (u32 i = 0; i < 2; i++) {
        command(SFC_SET_SHADER, (u32[]){SM_VS, 1 + i}, 2, 0, 0);
        command(SFC_DRAW, (u32[]){6, 1, 6*i, 0}, 4, 0, 0);
    }
    id<MTLBuffer> b = [dev newBufferWithLength:sz*sz*4 options:MTLResourceStorageModeShared];
    [blit() copyFromTexture:g->rtv[0]->t[0] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(sz,sz,1)
        toBuffer:b destinationOffset:0 destinationBytesPerRow:sz*4 destinationBytesPerImage:sz*sz*4];
    end_enc();
    send();
    [cmd waitUntilCompleted];
    int ok = !cmd.error;
    cmd = nil;
    memcpy(out, b.contents, sz*sz*4), memcpy(out + sz*sz*4, bytes(so->s), so->size);
    for (u32 q = 0; q < 4; q++) { // the middle of every triangle
        const u8 *p = out + ((q/2 ? 18 : 46)*sz + (q%2 ? 46 : 18))*4;
        ok &= p[0] || p[1] || p[2];
    }
    return ok && (!(flags & STREAM) || out[sz*sz*4] != 0x5a);
}
static int trims(int cases) {
    enum { Size = 64*64*4 + 48*4096 };
    static u8 want[Size], got[Size];
    int n = 0;
    for (int flags = 0; flags < 64 && n < cases; flags++) {
        if (flags & PLAIN && (flags & CONTROL || !(flags & (GEOMETRY|STREAM)))) continue;
        for (int compute = 0; compute < (flags & (GEOMETRY|STREAM) ? 1 : 2) && n < cases; compute++) @autoreleasepool {
            setenv("TESS_COMPUTE", compute ? "1" : "0", 1);
            int ok = trim_run(flags, 1, want, Size) && trim_run(flags, 0, got, Size);
            unsetenv("TESS_COMPUTE"), unsetenv("TESS_FULL");
            if (!ok || memcmp(want, got, Size)) {
                fprintf(stderr, "trims: flags %d compute %d: %s\n", flags, compute, ok ? "MISMATCH" : "failed");
                return 0;
            }
            n++;
        }
    }
    if (dev) printf("trims: %d cases matched full records pixel for pixel\n", n);
    return 1;
}
static int tess_mixed(void) {
    if (!dev) return 1;
    const u32 sz = 128;
    u8 ref[128*128*4], got[128*128*4];
    for (int pass = 0; pass < 2; pass++) @autoreleasepool {
        if (pass) setenv("TESS_COMPUTE", "1", 1);
        else unsetenv("TESS_COMPUTE");
        g = [Ctx new], g->dirty = 1;
        if (!mk_vs(1, 0) || !mk_vs(2, 1) || !mk_hs(3, 2, 3, 3) || !mk_ds(4, 2, 1) ||
            !mk_hs(5, 3, 4, 3) || !mk_ds(6, 3, 1) || !mk_ps(7, 0)) {
            unsetenv("TESS_COMPUTE");
            return 0;
        }
        set_object(10, target_sz(MTLPixelFormatRGBA8Unorm, 28, sz));
        command(SFC_SET_TARGETS, (u32[]){0, 1, 10}, 3, 0, 0);
        add_clear(g->rtv[0]->t[0], -1, 0, (double[]){0.0, 0.0, 0.0, 1.0});
        command(SFC_RASTER, (u32[]){11, 3, 1, 0, 0, 0, 0, 1, 0, 0}, 10, 0, 0);
        command(SFC_SET_RASTER, (u32[]){11}, 1, 0, 0);
        command(SFC_LAYOUT, (u32[]){12, 2, 0, 0, 0, 2, 0, 0, 1, 0, 16, 2, 0, 0}, 14, 0, 0);
        command(SFC_SET_LAYOUT, (u32[]){12}, 1, 0, 0);
        // Unit triangle & quad in VB (centered at origin, size 0.6)
        Res *vb = [Res new];
        vb->d.dim = 1, vb->size = 7 * 32, vb->s = store(vb->size, 1);
        float verts[7][8] = {
            {-0.3f,-0.3f,0.5f,1, 1,1,1,1}, {0.0f,0.3f,0.5f,1, 1,1,1,1}, {0.3f,-0.3f,0.5f,1, 1,1,1,1},
            {-0.3f,-0.3f,0.5f,1, 1,1,1,1}, {0.3f,-0.3f,0.5f,1, 1,1,1,1}, {-0.3f,0.3f,0.5f,1, 1,1,1,1}, {0.3f,0.3f,0.5f,1, 1,1,1,1},
        };
        memcpy(bytes(vb->s), verts, sizeof verts);
        set_object(13, vb);
        command(SFC_SET_VB, (u32[]){0, 1, 13, 32, 0}, 5, 0, 0);
        // HS CB (factor = 3.5)
        Res *hscb = [Res new];
        hscb->d.dim = 1, hscb->size = 8 * 16, hscb->s = store(hscb->size, 1);
        float *hf = (float *)bytes(hscb->s);
        for (int i = 0; i < 32; i++) hf[i] = 3.5f;
        set_object(14, hscb);
        command(SFC_SET_CB, (u32[]){SM_HS, 0, 14}, 3, 0, 0);
        // Shared CB updated between draws via SFC_UPDATE!
        Res *cb = [Res new];
        cb->d.dim = 1, cb->size = 32, cb->s = store(32, 0);
        set_object(15, cb);
        // Four distinct DS textures
        set_object(16, solid_tex(0xff3030e0u)); // red-ish
        set_object(17, solid_tex(0xff30e030u)); // green-ish
        set_object(18, solid_tex(0xffe03030u)); // blue-ish
        set_object(19, solid_tex(0xff30e0e0u)); // yellow-ish
        command(SFC_SET_SHADER, (u32[]){SM_PS, 7}, 2, 0, 0);

        // Draw 1: tessellated tri in top-left (-0.5, +0.5), tex 16
        float c1[8] = {-0.5f, 0.5f, 0, 0, 1.0f, 1.0f, 1.0f, 1.0f};
        u32 up[19] = {15, 0, 0, 0, 0, 0, 32};
        memcpy(up + 11, c1, 32);
        command(SFC_UPDATE, up, 19, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_VS, 1}, 2, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_HS, 3}, 2, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_DS, 4}, 2, 0, 0);
        command(SFC_SET_CB, (u32[]){SM_DS, 0, 15}, 3, 0, 0);
        command(SFC_SET_SRV, (u32[]){SM_DS, 0, 16}, 3, 0, 0);
        command(SFC_SET_TOPOLOGY, (u32[]){35}, 1, 0, 0);
        command(SFC_DRAW, (u32[]){3, 1, 0, 0}, 4, 0, 0);

        // Draw 2: normal (non-tessellated) tri in top-right (+0.5, +0.5), updated CB
        float c2[8] = {0.5f, 0.5f, 0, 0, 0.2f, 0.9f, 0.2f, 1.0f};
        memcpy(up + 11, c2, 32);
        command(SFC_UPDATE, up, 19, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_VS, 2}, 2, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_HS, 0}, 2, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_DS, 0}, 2, 0, 0);
        command(SFC_SET_CB, (u32[]){SM_VS, 0, 15}, 3, 0, 0);
        command(SFC_SET_TOPOLOGY, (u32[]){4}, 1, 0, 0);
        command(SFC_DRAW, (u32[]){3, 1, 0, 0}, 4, 0, 0);

        // Draw 3: tessellated quad in bottom-left (-0.5, -0.5), tex 18, updated CB
        float c3[8] = {-0.5f, -0.5f, 0, 0, 1.0f, 1.0f, 1.0f, 1.0f};
        memcpy(up + 11, c3, 32);
        command(SFC_UPDATE, up, 19, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_VS, 1}, 2, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_HS, 5}, 2, 0, 0);
        command(SFC_SET_SHADER, (u32[]){SM_DS, 6}, 2, 0, 0);
        command(SFC_SET_CB, (u32[]){SM_DS, 0, 15}, 3, 0, 0);
        command(SFC_SET_SRV, (u32[]){SM_DS, 0, 18}, 3, 0, 0);
        command(SFC_SET_TOPOLOGY, (u32[]){36}, 1, 0, 0);
        command(SFC_DRAW, (u32[]){4, 1, 3, 0}, 4, 0, 0);

        // Draw 4: tessellated quad in bottom-right (+0.5, -0.5), tex 19, updated CB (no shader change!)
        float c4[8] = {0.5f, -0.5f, 0, 0, 1.0f, 1.0f, 1.0f, 1.0f};
        memcpy(up + 11, c4, 32);
        command(SFC_UPDATE, up, 19, 0, 0);
        command(SFC_SET_SRV, (u32[]){SM_DS, 0, 19}, 3, 0, 0);
        command(SFC_DRAW, (u32[]){4, 1, 3, 0}, 4, 0, 0);
        // Back-to-back Draw 5 (batched in same replay!)
        command(SFC_DRAW, (u32[]){4, 1, 3, 0}, 4, 0, 0);

        id<MTLBuffer> out = [dev newBufferWithLength:sz * sz * 4 options:MTLResourceStorageModeShared];
        [blit() copyFromTexture:g->rtv[0]->t[0] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(sz,sz,1)
            toBuffer:out destinationOffset:0 destinationBytesPerRow:sz * 4 destinationBytesPerImage:sz * sz * 4];
        end_enc();
        send();
        [cmd waitUntilCompleted];
        if (cmd.error) { cmd = nil; unsetenv("TESS_COMPUTE"); return 0; }
        cmd = nil;
        memcpy(pass ? ref : got, out.contents, sz * sz * 4);
    }
    unsetenv("TESS_COMPUTE");
    if (memcmp(got, ref, sz * sz * 4) != 0) {
        fprintf(stderr, "tess_mixed: direct-DS vs compute-DS MISMATCH\n");
        return 0;
    }
    // Verify each quadrant center has its expected distinct color
    u32 q[4] = {
        *(u32 *)(got + (32 * sz + 32) * 4),  // TL: red-ish
        *(u32 *)(got + (32 * sz + 96) * 4),  // TR: green-ish
        *(u32 *)(got + (96 * sz + 32) * 4),  // BL: blue-ish
        *(u32 *)(got + (96 * sz + 96) * 4),  // BR: yellow-ish
    };
    for (int i = 0; i < 4; i++) {
        if ((q[i] & 0xffffffu) == 0) { fprintf(stderr, "tess_mixed: quadrant %d empty\n", i); return 0; }
        for (int j = i + 1; j < 4; j++)
            if (q[i] == q[j]) { fprintf(stderr, "tess_mixed: quadrants %d and %d identical (0x%x)\n", i, j, q[i]); return 0; }
    }
    printf("tess_mixed: 5 mixed draws (CB/SRV/shader changes) matched pixel-for-pixel\n");
    return 1;
}

// The vertex shader before the hull shader reads a texture. Draws with one that stays as it is share a pass; after
// an update in the same command buffer the later draw must read the new texels and the earlier ones the old.
static int running_totals(void) { // against the same sum on the CPU
    static const u32 sizes[] = {0,1,2,31,32,33,255,256,257,1400,4095,4096,100003};
    u32 scenes = seed; // their vertices come from the same sequence
    seed = 99;
    for (int k = 0; k < 13; k++) @autoreleasepool {
        u32 n = sizes[k];
        id<MTLBuffer> b = [dev newBufferWithLength:(n+9)*4 options:MTLResourceStorageModeShared];
        u32 *p = b.contents, *want = malloc((n+9)*4), sum = 0;
        for (u32 i = 0; i < n; i++) {
            p[8+i] = i%50 == 7 ? ~0u : rnd()%(i%3 ? 7 : 24577);
            want[8+i] = sum, sum += MIN(p[8+i],24576u);
        }
        want[8+n] = sum;
        if (!prefix(b,n,k&1)) return free(want), 0;
        end_enc(), send();
        [cmd waitUntilCompleted];
        int ok = !cmd.error && !memcmp(p+8,want+8,(n+1)*4) && p[0] == sum && p[1] == 1 && !p[2] && !p[3] && p[4] == (k&1 ? 0 : (sum+31)/32) && p[5] == 1 && p[6] == 1;
        cmd = nil, free(want);
        if (!ok) { fprintf(stderr, "running_totals: %u numbers: wrong\n", n); return 0; }
    }
    seed = scenes;
    puts("running_totals: 13 lists as on the CPU");
    return 1;
}
static int tess_texture(int clear) { // the last texture is a target by its flags, or was only cleared
    if (!dev) return 1;
    enum { Sz = 128 };
    static const float at[4][2] = {{-0.5f, 0.5f}, {0.5f, 0.5f}, {-0.5f, -0.5f}, {0.5f, -0.5f}};
    static const u32 want[4] = {0xff0000ff, 0xff0000ff, 0xff00ff00, 0xffff0000};
    g = [Ctx new], g->dirty = 1;
    SmAsm a; sm_begin(&a, SM_VS);
    sm_op(&a, 88, 3 << 11); a.w[a.n++] = sm_src(7, ALL, 1); a.w[a.n++] = 0; a.w[a.n++] = 0x5555; sm_end(&a);
    SM(95, sm_dst(1, 15, 1), 0);
    SM(103, sm_dst(2, 15, 1), 0, 1); SM(101, sm_dst(2, 15, 1), 1);
    SM(54, sm_dst(2, 15, 1), 0, sm_src(1, ALL, 1), 0);
    SM(45, sm_dst(2, 15, 1), 1, IMM4, 0, 0, 0, 0, sm_src(7, ALL, 1), 0);
    sm_op(&a, 62, 0); sm_end(&a);
    if (!sm_install(&a, 1, SM_VS) || !mk_hs(3, 2, 3, 3) || !mk_ps(7, 0)) return 0;
    sm_begin(&a, SM_DS); // the position moved by a constant, and the colour of the first control point
    sm_op(&a, 147, 3 << 11); sm_end(&a);
    sm_op(&a, 149, 2 << 11); sm_end(&a);
    SM(89, sm_src(8, ALL, 2), 0, 2);
    SM(103, sm_dst(2, 15, 1), 0, 1); SM(101, sm_dst(2, 15, 1), 1);
    SM(104, 1);
    SM(56, sm_dst(0, 15, 1), 0, sm_src(25, ALL, 2), 0, 0, sm_src(28, 0, 0));
    SM(50, sm_dst(0, 15, 1), 0, sm_src(25, ALL, 2), 1, 0, sm_src(28, 0x55, 0), sm_src(0, ALL, 1), 0);
    SM(50, sm_dst(0, 15, 1), 0, sm_src(25, ALL, 2), 2, 0, sm_src(28, 0xaa, 0), sm_src(0, ALL, 1), 0);
    SM(0, sm_dst(2, 15, 1), 0, sm_src(0, ALL, 1), 0, sm_src(8, ALL, 2), 0, 0);
    SM(54, sm_dst(2, 15, 1), 1, sm_src(25, ALL, 2), 0, 1);
    sm_op(&a, 62, 0); sm_end(&a);
    if (!sm_install(&a, 4, SM_DS)) return 0;
    set_object(10, target_sz(MTLPixelFormatRGBA8Unorm, 28, Sz));
    command(SFC_SET_TARGETS, (u32[]){0, 1, 10}, 3, 0, 0);
    add_clear(g->rtv[0]->t[0], -1, 0, (double[]){0, 0, 0, 1});
    flush_clears();
    command(SFC_RASTER, (u32[]){11, 3, 1, 0, 0, 0, 0, 1, 0, 0}, 10, 0, 0);
    command(SFC_SET_RASTER, (u32[]){11}, 1, 0, 0);
    command(SFC_LAYOUT, (u32[]){12, 1, 0, 0, 0, 2, 0, 0}, 8, 0, 0);
    command(SFC_SET_LAYOUT, (u32[]){12}, 1, 0, 0);
    Res *vb = [Res new], *hscb = [Res new], *dscb = [Res new];
    vb->d.dim = hscb->d.dim = dscb->d.dim = 1;
    float v[12] = {-0.3f,-0.3f,0.5f,1, 0,0.3f,0.5f,1, 0.3f,-0.3f,0.5f,1};
    vb->size = sizeof v, vb->s = store(sizeof v, 1), memcpy(bytes(vb->s), v, sizeof v);
    hscb->size = 128, hscb->s = store(128, 1), dscb->size = 32, dscb->s = store(32, 0);
    for (int i = 0; i < 32; i++) ((float *)bytes(hscb->s))[i] = 3.5f;
    set_object(13, vb), set_object(14, hscb), set_object(15, dscb);
    RView *still = solid_tex(want[0]), *target = solid_tex(want[clear ? 0 : 3]), *rt = [RView new];
    still->r->d.format = target->r->d.format = 28, target->r->d.bind = clear ? 0 : 0x20;
    rt->r = target->r, rt->format = 28, rt->mips = rt->layers = 1, rt->t[0] = target->r->t;
    set_object(16, still), set_object(17, target), set_object(18, still->r), set_object(19, rt);
    command(SFC_SET_VB, (u32[]){0, 1, 13, 16, 0}, 5, 0, 0);
    command(SFC_SET_CB, (u32[]){SM_HS, 0, 14}, 3, 0, 0);
    command(SFC_SET_CB, (u32[]){SM_DS, 0, 15}, 3, 0, 0);
    command(SFC_SET_SHADER, (u32[]){SM_VS, 1}, 2, 0, 0);
    command(SFC_SET_SHADER, (u32[]){SM_HS, 3}, 2, 0, 0);
    command(SFC_SET_SHADER, (u32[]){SM_DS, 4}, 2, 0, 0);
    command(SFC_SET_SHADER, (u32[]){SM_PS, 7}, 2, 0, 0);
    command(SFC_SET_TOPOLOGY, (u32[]){35}, 1, 0, 0);
    command(SFC_SET_SRV, (u32[]){SM_VS, 0, 16}, 3, 0, 0);
    u64 passes = st.passes;
    int shared = 1;
    for (int i = 0; i < 4; i++) {
        if (i == 2) {
            end_enc();
            shared = getenv("TESS_INLINE") || st.passes == passes+1;
            u32 up[11+16] = {18, 0, 0, 0, 0, 0, 4, 4, 1, 16, 64};
            for (int k = 0; k < 16; k++) up[11+k] = want[2];
            command(SFC_UPDATE, up, 27, 0, 0);
        }
        if (i == 3 && clear) {
            float blue[4] = {0, 0, 1, 1};
            u32 cl[5] = {19};
            memcpy(cl + 1, blue, 16);
            command(SFC_CLEAR_RT, cl, 5, 0, 0);
        }
        if (i == 3) command(SFC_SET_SRV, (u32[]){SM_VS, 0, 17}, 3, 0, 0);
        float c[8] = {at[i][0], at[i][1], 0, 0, 1, 1, 1, 1};
        u32 up[19] = {15, 0, 0, 0, 0, 0, 32};
        memcpy(up + 11, c, 32);
        command(SFC_UPDATE, up, 19, 0, 0);
        command(SFC_DRAW, (u32[]){3, 1, 0, 0}, 4, 0, 0);
    }
    id<MTLBuffer> out = [dev newBufferWithLength:Sz*Sz*4 options:MTLResourceStorageModeShared];
    [blit() copyFromTexture:g->rtv[0]->t[0] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(Sz,Sz,1)
        toBuffer:out destinationOffset:0 destinationBytesPerRow:Sz*4 destinationBytesPerImage:Sz*Sz*4];
    end_enc();
    send();
    [cmd waitUntilCompleted];
    int ok = !cmd.error;
    cmd = nil;
    for (int i = 0; i < 4; i++) {
        u32 got = ((u32 *)out.contents)[(i/2 ? 96 : 32)*Sz + (i%2 ? 96 : 32)];
        if (got != want[i]) ok = 0, fprintf(stderr, "tess_texture: draw %d is %08x, not %08x\n", i, got, want[i]);
    }
    if (!shared) ok = 0, fprintf(stderr, "tess_texture: draws with an unchanged texture did not share a pass\n");
    if (ok) printf("tess_texture: 4 draws read the right texels%s\n", clear ? ", also after a clear" : "");
    return ok;
}

int main(void) {
    @autoreleasepool {
        if (!binding_check()) { fprintf(stderr, "Render binding check failed\n"); return 1; }
        if (!limits()) { fprintf(stderr, "Batch limit check failed\n"); return 1; }
        if (!domains()) { fprintf(stderr, "Domain check failed\n"); return 1; }
        dev = MTLCreateSystemDefaultDevice(), queue = [dev newCommandQueue];
        pipes = [NSMutableDictionary dictionary], chunks = [NSMutableArray array], fifo = [NSMutableArray array];
        now = [Sub new], now->after = [NSMutableArray array];
        zeros = [dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
        if (dev && getenv("SF_SWAP")) init_prelude(); // SF_SWAP=now: every draw with its second pipeline
        static const struct { const char *name; u32 t,n,k; } cases[] = {
            {"geometry",1,30,1},{"gs_cut",4,36,1},{"gs_strip",5,14,1},{"gs_lines",3,25,1},{"gs_adjacent",12,60,1},
            {"gs_instances",4,30,2},{"tessellation",35,30,1},{"ts_odd",35,30,1},{"ts_even",35,30,1},{"ts_quad",36,8,1}
        };
        int ok = 1;
        if (getenv("GEO_SMALL")) { // one scene of ten patches, for a first run after risky changes
            seed = 1234 + 40 + 6;
            ok = running_totals() && scene(cases[6].name, cases[6].t, cases[6].n, cases[6].k, 0);
            if (ok && atoi(getenv("GEO_SMALL")) > 1) ok = trims(1) && tess_texture(0) && tess_texture(1); // 2: and a few draws with other shaders
            puts(ok ? "small scene: done" : "small scene: failed");
            return !ok;
        }
        for (int i = 0; i < 10; i++) @autoreleasepool {
            int modes = dev && (i == 2 || i == 6) ? 4 : 1;
            for (int mode = 0; mode < modes; mode++) {
                seed = 1234 + 40 + i;
                ok &= scene(cases[i].name, cases[i].t, cases[i].n, cases[i].k, mode);
            }
        }
        if (dev) {
            seed = 1274;
            ok &= scene("geometry",1,30,1,8);
            seed = 1280;
            ok &= scene("tessellation",35,30,1,8);
            seed = 1274;
            ok &= running_totals();
            patch_limit = 3; // ten patches, sent in pieces
            for (int i = 6; i < 10; i++)
                for (int mode = 0; mode < 4; mode++) {
                    seed = 1234 + 40 + i;
                    u64 sent = cmds;
                    ok &= scene(cases[i].name, cases[i].t, cases[i].n, cases[i].k, mode);
                    if (cmds < sent + (i == 9 ? 1 : 4)) ok = 0, fprintf(stderr, "%s: patches were not sent in pieces\n", cases[i].name);
                }
            ok &= trims(4) && tess_texture(0) && tess_texture(1);
            patch_limit = 0;
            seed = 1274;
            ok &= scene("geometry",1,20000,1,4);
            seed = 1280;
            ok &= scene("tessellation",35,6000,1,4);
            ok &= tess_matrix();
            ok &= tess_mixed();
            ok &= tess_texture(0) && tess_texture(1);
            // Also verify dynamic-library prelude path with direct-DS.
            init_prelude();
            pipes = [NSMutableDictionary dictionary];
            ok &= tess_mixed();
            ok &= tess_texture(0) && tess_texture(1);
        }
        if (dev && getenv("SF_SWAP") && swap_mode() == 2) {
            printf("swapped %llu pipelines\n", swapped);
            if (!swapped) ok = 0, fprintf(stderr, "No pipeline was swapped\n");
        }
        if (!trims(64)) { fprintf(stderr,"Trimmed record check failed\n"); return 1; }
        if (!constants()) { fprintf(stderr,"Constant buffer check failed\n"); return 1; }
        if (!stream_output()) { fprintf(stderr,"Stream output check failed\n"); return 1; }
        if (!ok) return 1;
        if (!dev) { puts("Translated ten scenes. No Metal device, pixel comparisons skipped."); return 77; }
        return 0;
    }
}
