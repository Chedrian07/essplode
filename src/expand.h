// SPDX-License-Identifier: GPL-3.0-only
// Scratch for a batch of complete primitives, then a window of the tessellated
// vertex list, then a window of GS invocations. All three retain input order.
enum { VBytes = 33*16, MaxDomain = 64*64*6, Scratch = 64<<20 };
typedef id<MTLBuffer> Buffer;
typedef struct { u32 n, bytes, window, jobs; } Batch;
// Registers of one control point: the hull shader's outputs, or the vertex shader's if it passes them through.
static u32 control_regs(const SmInfo *vs, const SmInfo *hs) { return (hs->control ? hs->record : vs->record)-1; }
// verts, patch: registers per primitive in the vertex records (input and output), and in control points and patch constants.
static Batch batch_limits(u64 count, u32 verts, u32 patch, u32 ds, u32 input, u32 gs, u32 instances, u32 maxout, u32 actual) {
    u32 cost = verts*16 + (patch ? patch*16+4 : 0);
    u32 job = gs ? maxout*(gs*16+12)+4 : 0;
    u32 n = (u32)MIN(count, patch ? MIN(4096u,(Scratch/2)/cost) : (Scratch-4096)/(cost+job*instances));
    u32 bytes = 4096+n*cost, window = 0, jobs = 0;
    if (patch) {
        u32 room = (Scratch-bytes)/(gs ? 2 : 1);
        window = MIN(actual,room/(16+ds*16));
        window -= window%input;
        bytes += window*(16+ds*16);
    }
    if (gs) {
        jobs = MIN((patch ? window/input : n)*instances,(Scratch-bytes)/job);
        bytes += jobs*job;
    }
    return (Batch){n,bytes,window,jobs};
}
static int expanded(void) { return g->sh[SM_GS] || g->sh[SM_HS] || g->sh[SM_DS]; }
static int tess_compute(void) {
    const char *e = getenv("TESS_COMPUTE");
    return e && atoi(e) != 0;
}
// A patch makes up to 8192 triangles, and how many is only known on the GPU. A command buffer that takes too long
// holds up everything else that draws on the Mac, so it is sent once it has this many patches.
static u32 patch_limit;
static u32 patches_max(void) {
    const char *e = patch_limit ? NULL : getenv("TESS_SPLIT");
    if (!patch_limit) patch_limit = e && atoi(e) > 0 ? atoi(e) : 8192;
    return patch_limit;
}
static u32 partition(const SmInfo *h) { // for tess.h; TESS_WALK=1: + 8, step through a ring instead of jumping
    const char *e = getenv("TESS_WALK");
    return h->partition | (e && atoi(e) ? 8 : 0);
}

// Free scratch buffers by storage mode and size. Sizes go up in eighths of a power of two, so that draws of
// about the same size share them; asking the system for a new one costs more than encoding the draw.
enum { Classes = 160, IdleMax = 8192 };
static NSMutableArray *idle[2][Classes];
static u32 nidle, victim; // how many there are, and where the next one to give back is looked for
static u64 idle_bytes, loaned; // loaned: scratch memory the GPU has yet to finish with
static u64 full_waits, full_ns; // how often, and how long, the wait below took (GPU_STATS)
static pthread_mutex_t pool_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pool_cv = PTHREAD_COND_INITIALIZER;
@interface Work : NSObject {
@public
    Buffer in, vert, args, cp, pc, uv, domain, out, ix, draw;
}
@end
@implementation Work
@end
static u32 size_class(u32 *n) { // rounds n up to it
    u32 units = (*n+255)/256, shift = units < 16 ? 0 : 28-__builtin_clz(units); // four bits: 8 to 15, or fewer if small
    units = (units+(1u<<shift)-1)>>shift;
    if (units == 16) units = 8, shift++;
    *n = (units<<shift)*256;
    return shift*8+units;
}
static Buffer scratch(u32 n, int shared) {
    if (!n || n > Scratch) return nil;
    u32 k = size_class(&n);
    pthread_mutex_lock(&pool_mu);
    NSMutableArray *list = idle[!!shared][k];
    Buffer best = list.lastObject;
    if (best) [list removeLastObject], idle_bytes -= n, nidle--;
    pthread_mutex_unlock(&pool_mu);
    return best ?: [dev newBufferWithLength:n options:shared ? MTLResourceStorageModeShared : MTLResourceStorageModePrivate];
}
static u32 work_bytes(Work *s) {
    return s->in.length+s->vert.length+s->args.length+s->cp.length+s->pc.length+
        s->uv.length+s->domain.length+s->out.length+s->ix.length+s->draw.length;
}
static void scratch_idle(void) { // until the completion handlers below have run; everything is committed
    pthread_mutex_lock(&pool_mu);
    while (loaned) pthread_cond_wait(&pool_cv, &pool_mu);
    pthread_mutex_unlock(&pool_mu);
}
static void scratch_clear(void) { // after scratch_idle, before a resumed machine starts
    pthread_mutex_lock(&pool_mu);
    for (u32 i = 0; i < 2*Classes; i++) idle[i/Classes][i%Classes] = nil;
    idle_bytes = nidle = 0;
    pthread_mutex_unlock(&pool_mu);
}
static void retire(Work *s) {
    u32 size = work_bytes(s);
    pthread_mutex_lock(&pool_mu);
    loaned += size;
    pthread_mutex_unlock(&pool_mu);
    when_done(^{
        Buffer list[] = {s->in,s->vert,s->args,s->cp,s->pc,s->uv,s->domain,s->out,s->ix,s->draw};
        pthread_mutex_lock(&pool_mu);
        loaned -= size;
        for (int i = 0; i < 10; i++) {
            if (!list[i]) continue;
            u32 n = (u32)list[i].length, k = size_class(&n), shared = list[i].storageMode == MTLStorageModeShared;
            while (nidle && (nidle >= IdleMax || idle_bytes+n > 2*Scratch)) { // from each size in turn
                NSMutableArray *old = idle[victim/Classes%2][victim%Classes];
                victim++;
                if (old.count) idle_bytes -= [(Buffer)old.firstObject length], nidle--, [old removeObjectAtIndex:0];
            }
            if (!idle[shared][k]) idle[shared][k] = [NSMutableArray array];
            [idle[shared][k] addObject:list[i]], idle_bytes += n, nidle++;
        }
        pthread_cond_broadcast(&pool_cv);
        pthread_mutex_unlock(&pool_mu);
    });
    unsent += size;
    // Send the work in pieces, and when too much memory is out wait for the oldest piece only: the GPU
    // still has the later ones to do. Waiting for all of them would leave it idle while more is encoded.
    if (unsent < Scratch/2 && npatches < patches_max()) return;
    end_enc();
    send();
    cmd = nil, split = 1;
    pthread_mutex_lock(&pool_mu);
    if (loaned >= 2*Scratch) {
        u64 t = host_ns();
        while (loaned >= 2*Scratch) pthread_cond_wait(&pool_cv, &pool_mu);
        full_waits++, full_ns += host_ns()-t;
    }
    pthread_mutex_unlock(&pool_mu);
}
static struct Replay {
    Shader *last;
    Buffer v, ix, args, cp, pc;
    u32 a[15], width;
    uint8_t tess;
} replay[64];
static u32 replay_bytes;
static void flush_geo(void) {
    int n = nreplay;
    nreplay = replay_bytes = 0;
    if (ce) [ce endEncoding], ce = nil;
    g->dirty = 1;
    for (int i = 0; i < n; i++) {
        struct Replay *r = &replay[i];
        if (ready_mode(r->last, r->width, r->tess)) {
            MTLPrimitiveType t = r->width == 1 ? MTLPrimitiveTypePoint : r->width == 2 ? MTLPrimitiveTypeLine : MTLPrimitiveTypeTriangle;
            if (r->tess) {
                [re setVertexBytes:r->a length:sizeof r->a atIndex:27];
                bound.slots[SM_VS][27].buffer = nil;
                render_buffer(SM_VS, r->cp, 0, 28);
                render_buffer(SM_VS, r->pc, 0, 29);
                render_buffer(SM_VS, r->args, 0, 30);
                [re drawPrimitives:t indirectBuffer:r->args indirectBufferOffset:0];
            } else {
                render_buffer(SM_VS, r->v, 0, 0);
                if (r->ix)
                    [re drawIndexedPrimitives:t indexType:MTLIndexTypeUInt32 indexBuffer:r->ix indexBufferOffset:0 indirectBuffer:r->args indirectBufferOffset:0];
                else
                    [re drawPrimitives:t indirectBuffer:r->args indirectBufferOffset:0];
            }
            st.draws++;
        }
        r->last = nil, r->v = r->ix = r->args = r->cp = r->pc = nil, r->tess = 0;
    }
    g->dirty = 1;
}
static void enqueue_geo(Shader *last, u32 width, Buffer v, Buffer ix, Buffer args, u32 bytes) {
    struct Replay *r = &replay[nreplay++];
    r->last = last, r->width = width, r->v = v, r->ix = ix, r->args = args, r->cp = r->pc = nil, r->tess = 0;
    replay_bytes += bytes;
    if (nreplay == 64 || replay_bytes >= Scratch) end_enc();
}
static void enqueue_tess(Shader *last, u32 width, Buffer cp, Buffer pc, Buffer args, const u32 a[15], u32 bytes) {
    struct Replay *r = &replay[nreplay++];
    r->last = last, r->width = width, r->v = r->ix = nil, r->args = args, r->cp = cp, r->pc = pc, r->tess = 1;
    memcpy(r->a, a, sizeof r->a);
    replay_bytes += bytes;
    if (nreplay == 64 || replay_bytes >= Scratch) end_enc();
}
static u32 prefix_threads;
static int helper(NSString *name) {
    static id<MTLLibrary> lib;
    static NSMutableDictionary *kernels;
    NSError *err = nil;
    if (!lib) {
        MTLCompileOptions *opt = [MTLCompileOptions new];
        set_shader_options(opt);
        lib = [dev newLibraryWithSource:@(geo_source) options:opt error:&err];
        kernels = [NSMutableDictionary dictionary];
    }
    id p = kernels[name];
    if (lib && !p) {
        id f = [lib newFunctionWithName:name];
        if (f) kernels[name] = p = compute_pipeline(dev, f, &err);
        if (p && [name isEqual:@"prefix_"]) {
            u32 width = (u32)[p threadExecutionWidth];
            prefix_threads = MIN(MIN(256u,(u32)[p maxTotalThreadsPerThreadgroup])/width,64u)*width;
        }
    }
    if (!p) {
        LOG(0, "gpu: %s: %s\n", name.UTF8String, err.localizedDescription.UTF8String);
        return 0;
    }
    if (!ce) ce = [cb() computeCommandEncoder];
    [ce setComputePipelineState:p];
    return 1;
}
static void run_threads(u32 n) {
    [ce dispatchThreads:MTLSizeMake(n,1,1) threadsPerThreadgroup:MTLSizeMake(MIN(n,32u),1,1)];
}
static int run_stage(Shader *s, Buffer in, Buffer out, const u32 a[7], Buffer cp, Buffer pc, Buffer args, u32 n) {
    if (!s->kernel) {
        SmLink l = {.pull = s->stage == SM_VS};
        if (s->so) l.stream = ((const SoDecl *)s->so.bytes)->raster & 3;
        s->kernel = kernel(s, &l);
        if (!s->kernel) return 0;
    }
    if (!ce) ce = [cb() computeCommandEncoder];
    [ce setComputePipelineState:s->kernel];
    bind(s->stage, &s->info);
    [ce setBuffer:in offset:0 atIndex:25];
    [ce setBuffer:out offset:0 atIndex:26];
    [ce setBytes:a length:28 atIndex:27];
    [ce setBuffer:cp offset:0 atIndex:28];
    [ce setBuffer:pc offset:0 atIndex:29];
    if (args) [ce setBuffer:args offset:0 atIndex:30];
    if (s->stage == SM_DS)
        [ce dispatchThreadgroupsWithIndirectBuffer:args indirectBufferOffset:16 threadsPerThreadgroup:MTLSizeMake(32,1,1)];
    else run_threads(n);
    return 1;
}
static int vertices(Buffer in, Buffer out, const u32 a[13], u32 n) {
    Res *ib = a[5] ? g->ib : nil;
    if (!helper(@"assemble")) return 0;
    if (ib) use_store(ib);
    [ce setBuffer:ib ? ib->s->b : zeros offset:ib ? ib->s->off : 0 atIndex:0];
    [ce setBuffer:in offset:0 atIndex:1];
    [ce setBytes:a length:52 atIndex:2];
    run_threads(n);
    if (g->layout && !helper(@"attribute_")) return 0;
    for (u32 i=0; g->layout && i<g->layout->n; i++) {
        const u32 *e = g->layout->w + 6*i;
        int ty;
        if (e[0] >= a[12]-1 || e[1] >= 16 || !vformat(e[3], &ty)) continue;
        Res *b = g->vb[e[1]];
        if (!b || !b->s) continue;
        use_store(b);
        u32 attr[] = {e[0],e[1],e[2],e[3],e[4],e[5],g->vbs[e[1]],g->vbo[e[1]],(u32)b->size,ty,a[12]};
        [ce setBuffer:b->s->b offset:b->s->off atIndex:0];
        [ce setBytes:attr length:sizeof attr atIndex:2];
        run_threads(n);
    }
    return run_stage(g->sh[SM_VS], in, out, (u32[7]){1}, zeros, zeros, zeros, n);
}
static int prefix(Buffer args, u32 n, u32 indexed) {
    if (!helper(@"prefix_")) return 0;
    [ce setBuffer:args offset:0 atIndex:0];
    [ce setBytes:(u32[]){n,indexed} length:8 atIndex:1];
    // Whole SIMD groups, at most 64 of them.
    [ce dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(prefix_threads,1,1)];
    return 1;
}
static int domain_kernel(Work *s, SmInfo *h, u32 n, int count, u32 first, u32 length) {
    if (!helper(@"domain_")) return 0;
    u32 a[13] = {h->domain,partition(h),h->topology,0,0,0,0,0,0,count,first,length,h->patch};
    for (int i=0;i<6;i++) a[3+i] = h->factor[i];
    [ce setBuffer:s->pc offset:0 atIndex:0];
    [ce setBuffer:count ? zeros : s->uv offset:0 atIndex:1];
    [ce setBytes:a length:sizeof a atIndex:2];
    [ce setBuffer:s->args offset:0 atIndex:3];
    run_threads(n);
    return 1;
}
static int patches(Work *s, Shader *hs, u32 first, u32 length, u32 n) {
    SmInfo *h = &hs->info;
    u32 pitch = g->sh[SM_VS]->info.record, cpn = control_regs(&g->sh[SM_VS]->info,h);
    if (!helper(@"init_patch")) return 0;
    [ce setBuffer:s->vert offset:0 atIndex:0];
    [ce setBuffer:s->cp offset:0 atIndex:1];
    [ce setBuffer:s->pc offset:0 atIndex:2];
    [ce setBytes:(u32[]){h->icp,h->ocp,h->control,pitch,cpn,h->patch} length:24 atIndex:3];
    run_threads(n*h->ocp);
    for (u32 i=0;i<h->phases;i++)
        if (!run_stage(hs,s->vert,zeros,(u32[]){h->icp,first,h->phase[i],i,length,pitch,cpn},s->cp,s->pc,zeros,n*h->phase[i])) return 0;
    return domain_kernel(s,h,n,1,0,0) && prefix(s->args,n,0);
}
static int stats_kind(u32 kind) { return kind == 6 || kind == 7 || (kind >= 9 && kind <= 16); }
static int capture(const SoDecl *so, u32 stream, Buffer vertices, Buffer ix, Buffer args, u32 n, u32 width, u32 pitch) {
    u32 a[12+128] = {so->n,width,pitch,ix != nil};
    memcpy(a+12,so->component,so->n*4);
    int active = 0;
    for (int k = 0; k < 4; k++) {
        Res *r = g->so[k];
        if (!(so->used >> k & 1) || so->stream[k] != stream || !r || !r->s || !r->cursor) continue;
        a[4+k] = so->stride[k], a[8+k] = (u32)r->size;
        use_store(r);
        gpu_wrote(r), active = 1;
    }
    if (!active) return 1;
    Store *stats = store(32,0);
    if (!stats || !stats->b) return 0;
    stats->use = serial;
    for (RState *q in g->statistics) {
        u32 kind = q->w[0];
        if (kind == 7 || (kind == 6 && !stream) || kind == 9+stream || kind == 13+stream)
            [q->parts addObject:stats];
    }
    for (int pass = 0; pass < 2; pass++) {
        if (!helper(pass ? @"write_so" : @"reserve_so")) return 0;
        if (pass) {
            [ce setBuffer:vertices offset:0 atIndex:0];
            [ce setBuffer:ix ?: zeros offset:0 atIndex:7];
        } else if (args)
            [ce setBuffer:args offset:0 atIndex:0];
        else
            [ce setBytes:&n length:4 atIndex:0];
        [ce setBuffer:stats->b offset:stats->off atIndex:1];
        [ce setBytes:a length:(12+so->n)*4 atIndex:2];
        for (int k = 0; k < 4; k++) {
            Res *r = g->so[k];
            if (!a[4+k]) [ce setBuffer:zeros offset:0 atIndex:3+k];
            else if (pass) [ce setBuffer:r->s->b offset:r->s->off atIndex:3+k];
            else [ce setBuffer:r->cursor offset:0 atIndex:3+k];
        }
        run_threads(pass ? n : 1);
    }
    return 1;
}
static int strip_indices(Work *s, SmInfo *gs, u32 width, u32 n, u32 stream) {
    for (u32 pass = 0; pass < 2; pass++) {
        if (pass && !prefix(s->draw,n,1)) return 0;
        if (!helper(@"strips")) return 0;
        [ce setBuffer:s->out offset:0 atIndex:0];
        [ce setBuffer:s->ix offset:0 atIndex:1];
        [ce setBytes:(u32[]){gs->maxout,width,gs->record,pass,stream} length:20 atIndex:2];
        [ce setBuffer:s->draw offset:0 atIndex:3];
        run_threads(n);
    }
    return 1;
}
static u32 strip_end(const u8 *indices, u32 start, u32 count, u32 k) {
    if (!indices) return count;
    for (u32 i = start; i < count; i++) {
        u32 x = ~0u;
        memcpy(&x, indices + (u64)i*k, k);
        if (x == ~0u) return i;
    }
    return count;
}
// Whether the vertex and hull shaders of a draw may run before the command buffer that is being encoded.
static int runs_ahead(Shader *vs, Shader *hs, int indexed) {
    static int off = -1;
    if (off < 0) off = getenv("TESS_INLINE") != NULL;
    if (off || (indexed && written_here(g->ib))) return 0;
    for (int i = 0; i < 16; i++)
        if (g->vb[i] && written_here(g->vb[i])) return 0;
    for (int i = 0; i < 2; i++) {
        Shader *s = i ? hs : vs;
        for (int j = 0; j < s->info.nbind; j++) {
            const SmBind *b = &s->info.bind[j];
            Res *r = nil;
            if (b->kind == SM_CB) r = b->slot < 14 ? g->cb[s->stage][b->slot] : nil;
            else if (b->kind == SM_SRVBUF) r = g->srv[s->stage][b->slot & 127] ? g->srv[s->stage][b->slot & 127]->r : nil;
            else if (b->kind == SM_TEX) {
                r = g->srv[s->stage][b->slot & 127] ? g->srv[s->stage][b->slot & 127]->r : nil;
                if (r && (r->target || r->d.bind & 0xe0)) return 0; // whether this command buffer drew to a target is not known
            } else if (b->kind != SM_SAMP) return 0;
            if (r && written_here(r)) return 0;
        }
    }
    return 1;
}
// Memory for one batch, or nil. in, vert, cp, pc: bytes per primitive.
static Work *work_for(u32 n, u32 in, u32 vert, u32 cp, u32 pc, int hs) {
    Work *s = [Work new];
    s->in = scratch(n*in,0), s->vert = scratch(n*vert,0);
    if (!s->in || !s->vert) return nil;
    if (hs) {
        s->cp = scratch(n*cp,0), s->pc = scratch(n*pc,0), s->args = scratch(36+n*4,1);
        if (!s->cp || !s->pc || !s->args) return nil;
        // Draw nothing, instead of what an earlier use left here, should the work ahead fail: a wild count hangs the Mac.
        memset(s->args.contents,0,s->args.length);
    }
    return s;
}
static void leave_ahead(void) { if (ce && ce == ahead_ce) ce = nil; } // it stays open for the next draw
static int expand_draw(const u32 *a, int indexed) {
    Shader *vs = g->sh[SM_VS], *gs = g->sh[SM_GS], *hs = g->sh[SM_HS], *ds = g->sh[SM_DS];
    const SoDecl *so = gs && gs->so ? gs->so.bytes : 0;
    if (so && !gs->code) gs = nil;
    u32 raster = so ? so->raster : 0;
    u32 t = g->topo, k = indexed ? (g->ibf == 57 ? 2 : 4) : 0;
    static const u8 widths[] = {0,1,2,2,3,3,0,0,0,0,4,4,6,6};
    u32 w = t < sizeof widths ? widths[t] : t >= 33 && t <= 64 ? t-32 : 0;
    if (!w || a[0]<w || !a[1] || !vs || !!hs != !!ds || !!hs != (t>=33) || (!gs && !hs && !so)) return 1;
    for (int i=0;i<=SM_DS;i++) {
        Shader *s = g->sh[i];
        if (s && (s->bad || s->stage != i)) return 1;
        if (nreplay && s)
            for (int j = 0; j < s->info.nbind; j++)
                if (s->info.bind[j].kind >= SM_UAVTEX) { end_enc(); break; }
        if (s) pull_views(i, &s->info);
    }
    const u8 *indices = 0;
    if (indexed) {
        Res *b = g->ib;
        if (!b || (u64)g->ibo + ((u64)a[2]+a[0])*k > b->size) return 1;
        pull(b);
        if (!b->s) return 1;
        if (t == 3 || t == 5 || t == 11 || t == 13) {
            if (b->gpu && b->s->use > done) wait_for(b->s->use);
            indices = bytes(b->s) + g->ibo + (u64)a[2]*k;
        }
    }
    for (int i=0;i<16;i++) if (g->vb[i]) pull(g->vb[i]);
    u32 step = t == 3 || t == 5 || t == 11 ? 1 : t == 13 ? 2 : w;
    u32 total = (a[0]-w)/step+1, input = w, width = 0;
    if (hs) {
        SmInfo *h = &hs->info;
        if (h->icp != w || h->domain-1 >= 3 || h->partition-1 >= 4 || h->topology-1 >= 4 ||
            h->domain != ds->info.domain || h->ocp != ds->info.icp) return 1;
        input = h->topology == 1 ? 1 : h->domain == 1 ? 2 : 3;
    }
    u32 instances = 1, maxout = 0;
    if (gs) {
        instances = gs->info.instances, maxout = gs->info.maxout;
        width = gs->info.topology == 1 ? 1 : gs->info.topology == 3 ? 2 : gs->info.topology == 5 ? 3 : 0;
        if (!width) return 1;
    } else width = input;
    if (so && nreplay) end_enc();
    if (so)
        for (int i = 0; i < 4; i++)
            if (g->so[i]) pull(g->so[i]);
    u32 ocp = hs ? hs->info.ocp : 0, dsrec = ds ? ds->info.record : 0, gsrec = gs ? gs->info.record : 0;
    int direct = hs && !gs && !so && !tess_compute();
    u32 vin = vs->info.inputs, vrec = vs->info.record, cpn = hs ? control_regs(&vs->info,&hs->info) : 0, pcn = hs ? hs->info.patch : 0;
    u64 all = (u64)total*a[1];
    Batch b = batch_limits(hs ? MIN(all,patches_max()) : all,w*(vin+vrec),ocp*cpn+pcn,direct ? 0 : dsrec,input,gsrec,instances,maxout,UINT32_MAX);
    if (!b.n) return 1;
    // The scratch of a second batch would overwrite the first one's before it is drawn.
    int early = direct && all <= b.n && runs_ahead(vs,hs,indexed);
    if (early ? ce || be || nreplay : re || be) end_enc();
    if (!early && nclear) end_enc(), flush_clears();
    Work *s = work_for(b.n,w*vin*16,w*vrec*16,ocp*cpn*16,pcn*16,hs != nil);
    if (!s) return 1;
    if (early && !(ce = ahead())) { // then in cmd, before the draw
        early = 0, end_enc();
        if (nclear) flush_clears();
    }
    int reuse = 0;
    for (u32 inst = 0; inst < a[1];) {
        u32 start = 0, end = strip_end(indices,0,a[0],k), pid = 0;
        u32 repeat = end == a[0] ? a[1]-inst : 1;
        while (start < a[0]) {
            u32 length = end-start < w ? 0 : (end-start-w)/step+1;
            u64 count = (u64)length*repeat;
            for (u64 at = 0; at < count;) @autoreleasepool {
                if (!s && !(s = work_for(b.n,w*vin*16,w*vrec*16,ocp*cpn*16,pcn*16,hs != nil))) goto stop;
                if (reuse && nreplay) end_enc();
                reuse = 1;
                u32 first = at%length, n = MIN(count-at,b.n);
                u32 fetch[] = {first,w,step,t,length,k,g->ibo,a[2]+start,indexed ? (u32)g->ib->size : 0,inst+(u32)(at/length),a[indexed ? 3 : 2],a[indexed ? 4 : 3],vin};
                if (!vertices(s->in,s->vert,fetch,n*w)) goto stop;
                if (direct) {
                    if (!patches(s,hs,first,length,n)) goto stop;
                    SmInfo *h = &hs->info;
                    u32 params[15] = {h->domain,partition(h),h->topology,0,0,0,0,0,0,ocp,first,length,n,cpn,pcn};
                    for (int i=0;i<6;i++) params[3+i] = h->factor[i];
                    if (early) leave_ahead();
                    enqueue_tess(ds,width,s->cp,s->pc,s->args,params,work_bytes(s));
                    if (early && nreplay) flush_geo();
                    at += n;
                    if ((npatches += n) >= patches_max()) retire(s), s = nil;
                    continue;
                }
                u32 points = n*w;
                int measured = 0;
                if (hs) {
                    if (!patches(s,hs,first,length,n)) goto stop;
                    points = n*MaxDomain;
                    // Read one total only when the worst case would require multiple windows.
                    if (points > b.window || (gs && points/input*instances > b.jobs)) {
                        end_enc();
                        send();
                        [cmd waitUntilCompleted];
                        int error = cmd.status == MTLCommandBufferStatusError;
                        cmd = nil;
                        if (error) goto stop;
                        points = MIN(points, *(u32 *)s->args.contents);
                        measured = 1;
                    }
                }
                u32 window = hs ? MIN(points,b.window) : points;
                u32 jobs = gs ? MIN(window/input*instances,b.jobs) : 0;
                if (hs && window && (s->uv.length < window*16 || s->domain.length < window*dsrec*16)) {
                    s->uv = scratch(window*16,0), s->domain = scratch(window*dsrec*16,0);
                    if (!s->uv || !s->domain) goto stop;
                }
                if (gs && jobs && (s->draw.length < 36+jobs*4 || s->out.length < jobs*maxout*gsrec*16 || s->ix.length < jobs*maxout*12)) {
                    s->out = scratch(jobs*maxout*gsrec*16,0), s->ix = scratch(jobs*maxout*12,0), s->draw = scratch(36+jobs*4,0);
                    if (!s->out || !s->ix || !s->draw) goto stop;
                }
                for (u32 offset = 0; offset < points;) {
                    u32 size = MIN(points-offset,window);
                    if (offset) end_enc();
                    if (hs) {
                        if (measured && window < points) {
                            if (!helper(@"window_")) goto stop;
                            [ce setBuffer:s->args offset:0 atIndex:0];
                            [ce setBytes:&size length:4 atIndex:1];
                            run_threads(1);
                        }
                        if (!domain_kernel(s,&hs->info,n,0,offset,size)) goto stop;
                        if (!run_stage(ds,s->uv,s->domain,(u32[7]){ocp,first,0,cpn,length,n,pcn},s->cp,s->pc,s->args,size)) goto stop;
                    }
                    if (!gs) {
                        Buffer v = hs ? s->domain : s->vert;
                        Shader *last = hs ? ds : vs;
                        if (so && !capture(so,0,v,nil,hs ? s->args : nil,size,width,last->info.record)) goto stop;
                        if (!raster && width <= 3) {
                            if (!hs) {
                                if (!s->args) s->args = scratch(32,1);
                                if (!s->args || !helper(@"list_args")) goto stop;
                                [ce setBuffer:s->args offset:0 atIndex:0];
                                [ce setBytes:&size length:4 atIndex:1];
                                run_threads(1);
                            }
                            enqueue_geo(last,width,v,nil,s->args,work_bytes(s));
                        }
                    } else for (u32 base = 0; base < size/input*instances;) {
                        if (base) end_enc();
                        u32 m = MIN(size/input*instances-base,jobs);
                        if (!hs) [ce setBytes:&size length:4 atIndex:30];
                        u32 params[] = {input,first,!!hs,base,length,hs ? dsrec : vrec,pid};
                        if (!run_stage(gs,hs ? s->domain : s->vert,s->out,params,zeros,zeros,hs ? s->args : nil,m)) goto stop;
                        u32 streams = raster < 4 ? 1u<<raster : 0;
                        if (so)
                            for (int i = 0; i < 4; i++)
                                if ((so->used>>i & 1) && g->so[i]) streams |= 1u<<so->stream[i];
                        while (streams) {
                            u32 stream = __builtin_ctz(streams);
                            if (!strip_indices(s,&gs->info,width,m,stream)) goto stop;
                            if (so && !capture(so,stream,s->out,s->ix,s->draw,m*maxout*width,width,gsrec)) goto stop;
                            if (stream == raster) {
                                enqueue_geo(gs,width,s->out,s->ix,s->draw,work_bytes(s));
                                if (streams & (streams-1)) end_enc();
                            }
                            streams &= streams-1;
                        }
                        base += m;
                    }
                    offset += size;
                }
                at += n;
                if (hs && (npatches += n) >= patches_max()) retire(s), s = nil;
            }
            if (end == a[0]) break;
            start = end+1, end = strip_end(indices,start,a[0],k), pid += length;
        }
        inst += repeat;
    }
stop:
    leave_ahead();
    if (s) retire(s);
    return 1;
}
