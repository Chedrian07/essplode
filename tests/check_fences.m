// SPDX-License-Identifier: GPL-3.0-only
#include "../src/render.m"
#include <assert.h>

void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void pc_kick(void) {}
u64 host_ns(void) { return 0; }

// Hold both shader variants unfinished until the entire DMA copy has been
// scanned. No Metal device is needed, and no draw should be encoded here.
static void check_preflight(void) {
    g = [Ctx new];
    ctxs = [@{@1:g} mutableCopy];
    pipes = [NSMutableDictionary dictionary];
    Shader *vs = [Shader new];
    vs->stage = SM_VS, vs->num = ++nums, vs->var = [NSMutableDictionary dictionary];
    set_object(7, vs);
    Job *gate = [Job new];
    gate->wait = dispatch_group_create();
    dispatch_group_enter(gate->wait);
    for (int i = 0; i <= 1; i++) {
        SmLink l = {.points = i};
        vs->var[[NSData dataWithBytes:&l length:sizeof l]] = gate;
    }
    u32 data[] = {
        SF_MAGIC, 1, 0, 17*4,
        SF_OP(SFC_SET_SHADER,3), SM_VS, 7,
        SF_OP(SFC_LAYOUT,3), 8, 0,
        SF_OP(SFC_SET_TOPOLOGY,2), 1,
        SF_OP(SFC_DRAW,5), 3, 1, 0, 0,
        SF_MAGIC, 2, 0, 6*4, SF_OP(SFC_DESTROY,2), 7,
        SF_MAGIC, 1, 0, 20*4,
        SF_OP(SFC_SET_TOPOLOGY,2), 4,
        SF_OP(SFC_DRAW_INDEXED,6), 3, 1, 0, 0, 0,
        SF_OP(SFC_DRAW,5), 3, 1, 0, 0,
        SF_OP(SFC_RESET,1), SF_OP(SFC_DESTROY,2), 7
    };
    u64 q0 = atomic_load(&sstat.preflight_queued);
    preflight_submission(data, &(SfEntry){.size = sizeof data});
    assert(g == ctxs[@1] && ctxs.count == 1 && !g->topo && !g->sh[SM_VS]);
    assert(typed(7, Shader.class) == vs && !state(8, SFC_LAYOUT) && planned.count == 1);
    assert(!st.commands && !st.draws && pipes.count == 2);
    assert(atomic_load(&sstat.preflight_queued) == q0 + 2);
    dispatch_group_leave(gate->wait);
    for (Job *j in pipes.allValues) {
        assert([j isKindOfClass:Job.class]);
        assert(!dispatch_group_wait(j->wait, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC)));
    }
    assert(command(SFC_LAYOUT, data + 8, 2, NULL, 0));
    assert(state(8, SFC_LAYOUT) == planned.allValues.firstObject);
    planned = nil;
}

static void check_preflight_wait(void) {
    g = [Ctx new];
    ctxs = [@{@1:g} mutableCopy];
    pipes = [NSMutableDictionary dictionary];
    Shader *vs = [Shader new];
    vs->stage = SM_VS, vs->num = ++nums, vs->var = [NSMutableDictionary dictionary];
    g->sh[SM_VS] = vs;
    g->topo = 4; // triangle list -> tclass = 3
    Key k = {0};
    k.vs = vs->num, k.layout = ~0u, k.tclass = 3;
    PKey *pk = [PKey new];
    pk->k = k;

    // Seed an already-finished preflight job: pipeline() promotes it without waiting.
    Job *done_job = [Job new];
    done_job->wait = dispatch_group_create();
    id sentinel = [NSObject new];
    done_job->f = sentinel;
    pipes[pk] = done_job;

    u64 ready0 = atomic_load(&sstat.preflight_ready);
    u64 waited0 = atomic_load(&sstat.preflight_waited);
    u64 hit0 = atomic_load(&sstat.cache_hit);

    assert((id)pipeline(vs, 3) == sentinel);
    assert(pipes[pk] == sentinel);
    assert(atomic_load(&sstat.preflight_ready) == ready0 + 1);
    assert(atomic_load(&sstat.preflight_waited) == waited0);

    // Next lookup hits cache directly.
    assert((id)pipeline(vs, 3) == sentinel);
    assert(atomic_load(&sstat.cache_hit) == hit0 + 1);

    // Seed an unfinished preflight job completed asynchronously: pipeline() waits and never drops.
    PKey *pk2 = [PKey new];
    pk2->k = k;
    pk2->k.tclass = 2;
    Job *wait_job = [Job new];
    wait_job->wait = dispatch_group_create();
    dispatch_group_enter(wait_job->wait);
    pipes[pk2] = wait_job;
    id sentinel2 = [NSObject new];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        usleep(5000);
        wait_job->f = sentinel2;
        dispatch_group_leave(wait_job->wait);
    });
    assert((id)pipeline(vs, 2) == sentinel2);
    assert(pipes[pk2] == sentinel2);
    assert(atomic_load(&sstat.preflight_waited) == waited0 + 1);

    // Speculative failure removes the entry (retry = 1) instead of poisoning with NSNull.
    PKey *pk3 = [PKey new];
    pk3->k = k;
    pk3->k.tclass = 1;
    Job *spec = [Job new];
    spec->wait = dispatch_group_create();
    spec->speculative = 1;
    spec->f = nil;
    pipes[pk3] = spec;
    int retry = 0;
    assert(finished_job(pipes, pk3, spec, &retry) == nil);
    assert(retry == 1 && pipes[pk3] == nil);

    // Non-speculative failure caches NSNull (retry = 0).
    Job *real = [Job new];
    real->wait = dispatch_group_create();
    real->speculative = 0;
    real->f = nil;
    pipes[pk3] = real;
    retry = 1;
    assert(finished_job(pipes, pk3, real, &retry) == nil);
    assert(retry == 0 && pipes[pk3] == NSNull.null);
}

static void check_dynlib_preludes(void) {
    const char *s4 = sm4_prelude_source();
    const char *s3 = sm3_prelude_source();
    assert(s4 && *s4 && s3 && *s3);
    assert(!strstr(s4, "static inline"));
    assert(!strstr(s4, "template<"));
    assert(!strstr(s3, "inline "));
    assert(strstr(s4, "float4 bordered(") && strstr(s4, "uint4 cbr(") && strstr(s4, "float4 sat(") && strstr(s4, "int4 toint("));
    assert(strstr(s3, "float4 mul9(") && strstr(s3, "float4x4 mat9("));

    // Confirm declaration-only SM3 fixed-function output omits helper bodies.
    Sf9Key k = {0};
    Sf9Info info;
    char err[160];
    char *m_inline = sm3_msl_dyn(NULL, 0, 0, &k, &info, err, 0);
    char *m_dyn = sm3_msl_dyn(NULL, 0, 0, &k, &info, err, 1);
    assert(m_inline && m_dyn);
    assert(strstr(m_inline, "inline float4 mul9(float4 a,float4 b){"));
    assert(!strstr(m_dyn, "inline float4 mul9(") && strstr(m_dyn, "float4 mul9(float4 a,float4 b);"));
    assert(!strstr(m_dyn, "float4x4 mat9(constant float4 *p){"));
    assert(strstr(m_dyn, "float4x4 mat9(constant float4 *p);"));
    free(m_inline);
    free(m_dyn);
}

// A damaged suspend file whose counters claim work in flight must not leave the next drain waiting for ever.
static void check_load_counters(void) {
    render_load_tail((SRender){.serial = 10, .done = 0});
    assert(serial == 10 && done == 9);
    render_load_tail((SRender){.serial = 0, .done = ~0ull});
    assert(serial == 1 && done == 0);
    render_load_tail((SRender){.serial = 1});
}

// SFC_ROTATE finds the views by a mark per slot. The marks must follow every way a slot changes: compared with a plain
// model through 200,000 random sets, replacements, removals and rotations over the whole range of handles.
static void check_rotate(void) {
    enum { NVIEW = 4096, NBUF = 3 };
    g = [Ctx new];
    ctxs = [@{@1:g} mutableCopy];
    static u32 handle[NVIEW];
    static int model[NVIEW]; // 0: no view, else 1 + which of res
    Res *res[NBUF + 1];
    u32 rot[NBUF + 1] = {NBUF}, seed = 7, rotations = 0;
    int have[NBUF]; // which of res handle 1 + i is now
    for (int i = 0; i <= NBUF; i++) {
        res[i] = [Res new];
        if (i < NBUF)
            set_object(rot[1 + i] = 1 + (u32)i, res[i]), have[i] = i;
    }
    for (u32 i = 0; i < NVIEW; i++) // the first page, the last, every edge of a word, and others between
        handle[i] = i < 1024 ? 16 + i : i < 2048 ? OBJ_MAX - 1 - (i - 1024) : 2048 + (i - 2048) * 509;
    for (int step = 0; step < 200000; step++) {
        seed = seed * 1664525 + 1013904223;
        u32 k = (seed >> 8) % NVIEW, what = (seed >> 24) % 5;
        if (step % 1000 == 999) {
            assert(command(SFC_ROTATE, rot, 1 + NBUF, NULL, 0) == 1);
            int first = have[0];
            for (int i = 0; i < NBUF; i++)
                have[i] = i + 1 < NBUF ? have[i + 1] : first;
            for (u32 i = 0; i < NVIEW; i++) // a view of res[n] now shows the one after it, as its buffer does
                if (model[i] && model[i] <= NBUF)
                    model[i] = model[i] % NBUF + 1;
            for (u32 i = 0; i < NVIEW; i++) {
                RView *v = VIEW(handle[i]);
                assert(!v == !model[i] && (!v || v->r == res[model[i] - 1]));
            }
            for (int i = 0; i < NBUF; i++)
                assert(RES(1 + (u32)i) == res[have[i]]);
            rotations++;
        } else if (what < 2) {
            RView *v = [RView new];
            v->r = res[seed % (NBUF + 1)];
            set_object(handle[k], v), model[k] = 1 + (int)(seed % (NBUF + 1));
        } else {
            set_object(handle[k], what == 2 ? [Res new] : what == 3 ? [RState new] : nil), model[k] = 0;
        }
    }
    assert(rotations == 200);
    g = nil, ctxs = nil;
}

static void check_handle_limit(void) {
    g = [Ctx new];
    g->num = 42;
    set_object(0, [Res new]);
    assert(!g->handle_full);
    scanning = 1;
    set_object(OBJ_MAX, [Res new]);
    scanning = 0;
    assert(!g->handle_full);
    set_object(OBJ_MAX, [Res new]);
    assert(g->handle_full && !RES(OBJ_MAX));
    set_object(OBJ_MAX + 1, [Res new]);
    assert(g->handle_full && !RES(OBJ_MAX + 1));
    g = nil;
}

static void check_query_leaks(void) {
    g = [Ctx new];
    g->queries = [NSMutableArray array];
    u32 qocc[2] = {10, 1}, qstat[2] = {11, 6}, h10 = 10, h11 = 11;
    assert(command(SFC_QUERY, qocc, 2, NULL, 0));
    assert(command(SFC_QUERY, qstat, 2, NULL, 0));
    RState *qo = state(10, SFC_QUERY), *qs = state(11, SFC_QUERY);
    assert(qo && qs);
    // Repeated SFC_BEGIN on the same occlusion query must not duplicate it.
    assert(command(SFC_BEGIN, &h10, 1, NULL, 0));
    assert(command(SFC_BEGIN, &h10, 1, NULL, 0));
    assert(g->queries.count == 1);
    [qo->parts addObject:@1];
    // SFC_DESTROY removes a running occlusion query and clears its parts.
    assert(command(SFC_DESTROY, &h10, 1, NULL, 0));
    assert(g->queries.count == 0 && qo->parts.count == 0);
    // Replacing a handle via set_object also stops running occlusion and statistics queries.
    assert(command(SFC_QUERY, qocc, 2, NULL, 0));
    qo = state(10, SFC_QUERY);
    assert(command(SFC_BEGIN, &h10, 1, NULL, 0));
    assert(command(SFC_BEGIN, &h11, 1, NULL, 0));
    assert(g->queries.count == 1 && g->statistics.count == 1);
    [qo->parts addObject:@1];
    [qs->parts addObject:@1];
    set_object(10, [Res new]);
    set_object(11, [Res new]);
    assert(g->queries.count == 0 && g->statistics.count == 0 && qo->parts.count == 0 && qs->parts.count == 0);
    g = nil;
}

static void check_trim_pipes(void) {
    g = [Ctx new];
    ctxs = [@{@1:g} mutableCopy];
    pipes = [NSMutableDictionary dictionary];
    pipes_old = [NSMutableDictionary dictionary];
    pipes_cool = 0;
    Shader *vs = [Shader new];
    vs->stage = SM_VS, vs->num = ++nums, vs->var = [NSMutableDictionary dictionary];
    g->sh[SM_VS] = vs;
    g->topo = 4;
    // Compiling job in pipes_old must survive rotation.
    Job *busy_job = [Job new];
    busy_job->wait = dispatch_group_create();
    dispatch_group_enter(busy_job->wait);
    PKey *jkey = [PKey new];
    jkey->k.vs = 999999;
    pipes_old[jkey] = busy_job;
    pipes_old[@(1)] = [NSObject new];
    // Fill pipes to PIPE_CAP (8192) including a warm pipeline we will look up after rotation.
    PKey *hot = [PKey new];
    hot->k.vs = vs->num, hot->k.layout = ~0u, hot->k.tclass = 3;
    id sentinel = [NSObject new];
    pipes[hot] = sentinel;
    for (u32 i = 1; i < 8192; i++) {
        PKey *k = [PKey new];
        k->k.vs = 100000 + i;
        pipes[k] = sentinel;
    }
    trim_pipes();
    assert(pipes.count == 1 && pipes[jkey] == busy_job);
    assert(pipes_old.count == 8192 && pipes_old[hot] == sentinel && !pipes_old[@(1)]);
    // Warm hit promotes from pipes_old back into pipes.
    assert((id)pipeline(vs, 3) == sentinel);
    assert(pipes[hot] == sentinel && !pipes_old[hot]);
    // Hysteresis: exceeding the cap again must not rotate during cooldown.
    for (u32 i = 0; i < 8192; i++) {
        PKey *k = [PKey new];
        k->k.vs = 200000 + i;
        pipes[k] = sentinel;
    }
    NSUInteger over = pipes.count;
    for (int i = 0; i < 4096; i++) trim_pipes();
    assert(pipes.count == over && pipes_old.count == 8191);
    trim_pipes();
    assert(pipes.count == 0 && pipes_old.count == over);
    dispatch_group_leave(busy_job->wait);
    pipes = [NSMutableDictionary dictionary], pipes_old = nil, pipes_cool = 0, g = nil, ctxs = nil;
}

static void check_trim_chunks(void) {
    chunks = [NSMutableArray array];
    chunk_now = nil;
    done = 10;
    Chunk *c[7];
    for (int i = 0; i < 7; i++) {
        c[i] = [Chunk new];
        c[i]->use = 5;
        [chunks addObject:c[i]];
    }
    chunk_now = c[0]; // active current chunk
    c[1]->live = 1;   // pinned by a live store
    c[2]->use = 11;   // still in use by GPU (use > done)
    // c[3..6] are 4 idle chunks (<= CHUNK_KEEP): none freed.
    for (int i = 0; i < 150; i++) trim_chunks();
    assert(chunks.count == 7);
    // Add 2 more idle chunks (6 idle total -> 2 excess).
    Chunk *extra0 = [Chunk new], *extra1 = [Chunk new];
    extra0->use = 5, extra1->use = 5;
    [chunks addObject:extra0];
    [chunks addObject:extra1];
    for (int i = 0; i < 127; i++) trim_chunks();
    assert(chunks.count == 9);
    trim_chunks();
    assert(chunks.count == 7 && ![chunks containsObject:extra0] && ![chunks containsObject:extra1]);
    chunks = nil, chunk_now = nil;
}

static void check_trim_fixed9(void) {
    Shader9 *s = [Shader9 new];
    s->variants = [NSMutableDictionary dictionary];
    s->variants_old = [NSMutableDictionary dictionary];
    fixed9[0] = s, fixed9[1] = nil;
    Job *busy_job = [Job new];
    busy_job->wait = dispatch_group_create();
    dispatch_group_enter(busy_job->wait);
    Sf9Key jk = {0};
    jk.targets = 255;
    NSData *jdata = [NSData dataWithBytes:&jk length:sizeof jk];
    s->variants_old[jdata] = busy_job;
    Sf9Key wk = {0};
    wk.targets = 1;
    id sentinel = [NSObject new];
    s->variants[[NSData dataWithBytes:&wk length:sizeof wk]] = sentinel;
    for (u32 i = 1; i < 2048; i++) {
        Sf9Key k = {0};
        k.missing[0] = (u16)i;
        s->variants[[NSData dataWithBytes:&k length:sizeof k]] = sentinel;
    }
    trim_fixed9();
    assert(s->variants.count == 1 && s->variants[jdata] == busy_job);
    assert(s->variants_old.count == 2048);
    assert(prepare9f(s, &wk, 0) == sentinel);
    assert(s->variants.count == 2 && s->variants_old.count == 2047);
    // Hysteresis: exceeding the cap again must not rotate during cooldown.
    for (u32 i = 0; i < 2048; i++) {
        Sf9Key k = {0};
        k.missing[1] = (u16)(i + 1);
        s->variants[[NSData dataWithBytes:&k length:sizeof k]] = sentinel;
    }
    NSUInteger over = s->variants.count;
    for (int i = 0; i < 4096; i++) trim_fixed9();
    assert(s->variants.count == over && s->variants_old.count == 2047);
    trim_fixed9();
    assert(s->variants.count == 0 && s->variants_old.count == over);
    dispatch_group_leave(busy_job->wait);
    fixed9[0] = nil;
}

int main(void) {
    check_rotate();
    check_handle_limit();
    check_query_leaks();
    check_trim_pipes();
    check_trim_chunks();
    check_trim_fixed9();
    @autoreleasepool {
        check_load_counters();
        check_preflight();
        check_preflight_wait();
        check_dynlib_preludes();
        Ctx *c = [Ctx new];
        ctxs = [@{@1:c} mutableCopy];
        RAlloc *a = [RAlloc new];
        a->a.id = 2;
        allocs = [@{@2:a} mutableCopy];
        struct { SfHead h; SfRef ref; u32 cmd[5]; } b = {
            {SF_MAGIC, 1, 1, sizeof(SfHead) + sizeof(SfRef) + 20},
            {2, 1, SF_LOCAL_BASE}, {SF_OP(SFC_DRAW, 5), 3, 1}
        };
        assert(private_draw(&b.h, b.h.bytes));
        assert(!private_draw(&b.h, b.h.bytes + 4));
        a->a.kind = SFK_LINEAR;
        assert(!private_draw(&b.h, b.h.bytes));
        a->a.kind = SFK_TEXTURE;
        b.cmd[0] = SF_OP(SFC_END, 5);
        assert(!private_draw(&b.h, b.h.bytes));
        b.cmd[0] = SF_OP(SFC_DRAW, 5);
        c->cpu_visible = 1;
        assert(!private_draw(&b.h, b.h.bytes));
        c->cpu_visible = 0;
        c->imports = [NSMutableIndexSet indexSetWithIndex:3];
        flip_have = 3;
        assert(!private_draw(&b.h, b.h.bytes));

        static SfShared ring;
        sh = &ring;
        assert(retire_draw(10) && ring.fence == 10 && !done);
        Sub *read = [Sub new], *pre = [Sub new];
        read->serial = 1, read->has = 1, read->fence = 11;
        read->after = [NSMutableArray array];
        [read->after addObject:^{ assert(ring.fence == 10 && !done); }];
        pre->serial = 2, pre->has = pre->preempt = 1, pre->fence = 99;
        fifo = [@[read, pre] mutableCopy];
        barrier = read;
        assert(!retire_draw(12) && !retire_draw(13));
        barrier = pre;
        assert(!retire_draw(14));
        pre->finished = 1;
        drain();
        assert(ring.fence == 10 && !ring.preempt);
        read->finished = 1;
        drain();
        assert(ring.preempt_last == 13 && ring.preempt == 99);
        assert(ring.fence == 14 && done == 2 && !barrier);
        puts("Renderer fence checks passed");
    }
}
