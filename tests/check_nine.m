// SPDX-License-Identifier: GPL-3.0-only
#include "../src/render.m"
#include <stdlib.h>
#include <unistd.h>

void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void pc_kick(void) {}
u64 host_ns(void) { return 0; }

typedef struct { u32 w[256]; int n, model; } Sh;
static u32 fb(float f) { u32 u; memcpy(&u, &f, 4); return u; }
static void fresh(void) {
    g = [Ctx new], g->dirty = 1;
    g->queries = [NSMutableArray array], g->statistics = [NSMutableArray array];
}
static int bad(const char *name, const char *msg) { fprintf(stderr, "%s: %s\n", name, msg); return 0; }
static Sh start9(int ps, int model) { return (Sh){{(ps ? 0xffff0000 : 0xfffe0000) | (u32)model}, 1, model}; }
static u32 reg9(u32 t, int i) { return 0x80000000 | (t & 7) << 28 | (t & 24) << 8 | (u32)i; }
static u32 dst9(int t, int i) { return reg9(t, i) | 0xf0000; }
static u32 src9(int t, int i) { return reg9(t, i) | 0xe40000; }
static u32 decl9(int usage, int index) { return 0x80000000 | (u32)(usage & 15) | (u32)(index & 15) << 16; }
static void emit9(Sh *s, u32 op, const u32 *a, int n) {
    if (s->n + 1 + n < 256) {
        s->w[s->n++] = op | (s->model >= 0x200 ? (u32)n << 24 : 0);
        while (n--) s->w[s->n++] = *a++;
    }
}
#define ins9(s,op,...) emit9(s,op,(u32[]){__VA_ARGS__},(int)(sizeof((u32[]){__VA_ARGS__})/4))
static RView *mkview(int w, int h, u32 fmt, u32 vfmt, u32 kind) {
    Res *r = [Res new];
    RView *v = [RView new];
    r->d.dim = 3, r->d.format = fmt, r->d.width = w, r->d.height = h, r->d.depth = 1, r->d.mips = 1, r->d.array = 1;
    r->f = format(fmt).f;
    v->r = r, v->format = vfmt, v->kind = kind, v->mips = 1, v->layers = 1;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:r->f width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
    d.storageMode = MTLStorageModePrivate;
    r->t = [dev newTextureWithDescriptor:d];
    return v;
}
static int shader9obj(u32 id, Sh *s, int pixel) {
    u32 *a = malloc((size_t)(2 + s->n) * 4);
    if (!a) return 0;
    a[0] = 0, a[1] = (u32)s->n * 4;
    memcpy(a + 2, s->w, (size_t)s->n * 4);
    int ok = command(SFC_BLOB, a, (u32)(2 + s->n), 0, 0);
    free(a);
    return ok && command(SFC_SHADER9, (u32[]){id, (u32)pixel, (u32)s->n}, 3, 0, 0);
}
static int send9(const Sf9Shadow *sh) {
    u32 n = (u32)(sizeof *sh / 4);
    u32 *a = malloc((size_t)(n + 1) * 4);
    if (!a) return 0;
    a[0] = 0;
    memcpy(a + 1, sh, sizeof *sh);
    int ok = command(SFC_SET9, a, n + 1, 0, 0);
    free(a);
    return ok;
}
static int setpx9(float r, float g_, float b, float a) {
    u32 c[5] = {(u32)(sizeof(Sf9Const) / 4), fb(r), fb(g_), fb(b), fb(a)};
    return command(SFC_SET9, c, 5, 0, 0);
}
static int layout9(u32 id, const u32 *e, u32 n) {
    u32 a[2 + 16 * 6];
    a[0] = id, a[1] = n;
    memcpy(a + 2, e, (size_t)n * 24);
    return command(SFC_LAYOUT, a, 2 + n * 6, 0, 0) && command(SFC_SET_LAYOUT, (u32[]){id}, 1, 0, 0);
}
static int vb9(u32 id, const void *p, u32 n, u32 stride) {
    Res *r = [Res new];
    r->size = n, r->s = store(n, 1);
    if (!r->s) return 0;
    memcpy(bytes(r->s), p, n);
    set_object(id, r);
    return command(SFC_SET_VB, (u32[]){0, 1, id, stride, 0}, 5, 0, 0);
}
static int topo9(u32 t) { return command(SFC_SET_TOPOLOGY, &t, 1, 0, 0); }
static int targets9(u32 d, u32 n, const u32 *rt) {
    u32 a[10] = {d, n};
    memcpy(a + 2, rt, (size_t)n * 4);
    return command(SFC_SET_TARGETS, a, 2 + n, 0, 0);
}
static int viewport9(int w, int h) {
    return command(SFC_SET_VIEWPORT, (u32[]){1, fb(0), fb(0), fb((float)w), fb((float)h), fb(0), fb(1)}, 7, 0, 0);
}
static int raster9(u32 id) {
    return command(SFC_RASTER, (u32[]){id, 3, 1, 0, 0, 0, 0, 1, 0, 0}, 10, 0, 0) &&
        command(SFC_SET_RASTER, (u32[]){id}, 1, 0, 0);
}
static int resource9(u32 id, u32 dim, u32 fmt, u32 w, u32 h, u32 depth, u32 mips, u32 array) {
    return command(SFC_RESOURCE, (u32[]){id, ~0u, dim, fmt, w, h, depth, mips, array, 1, 0, 0, 0}, 13, 0, 0);
}
static int view9(u32 id, u32 res, u32 kind, u32 fmt, u32 dim, u32 mips, u32 layers, u32 flags) {
    return command(SFC_VIEW, (u32[]){id, res, kind, fmt, dim, 0, mips, 0, layers, flags}, 10, 0, 0);
}
static int update9(u32 res, u32 sub, u32 x, u32 y, u32 z, u32 w, u32 h, u32 d, const void *p) {
    u32 bytes_ = w * h * d * 4, words = (bytes_ + 3) / 4;
    u32 *a = malloc((size_t)(11 + words) * 4);
    if (!a) return 0;
    a[0] = res, a[1] = sub, a[2] = 0, a[3] = x, a[4] = y, a[5] = z;
    a[6] = w, a[7] = h, a[8] = d, a[9] = w * 4, a[10] = w * h * 4;
    memset(a + 11, 0, (size_t)words * 4);
    memcpy(a + 11, p, bytes_);
    int ok = command(SFC_UPDATE, a, 11 + words, 0, 0);
    free(a);
    return ok;
}
static int sampler9(u32 id) {
    return command(SFC_SAMPLER, (u32[]){id, 0, 3, 3, 3, fb(0), 1, 0, fb(0), fb(0), fb(0), fb(0), fb(0), fb(1000)}, 14, 0, 0) &&
        command(SFC_SET_SAMPLER, (u32[]){0, 0, id}, 3, 0, 0);
}
static void tex_ps(Sh *s, int type) {
    *s = start9(1, 0x200);
    u32 d = type == 1 ? 2 : type == 2 ? 4 : 3;
    ins9(s, 31, 0x80000000u | d << 27, dst9(10, 0));
    ins9(s, 66, dst9(0, 0), src9(2, 0), src9(10, 0));
    ins9(s, 1, dst9(8, 0), src9(0, 0));
    ins9(s, 65535);
}
static int draw9(u32 n, u32 first) { return command(SFC_DRAW, (u32[]){n, 1, first, 0}, 4, 0, 0); }
static int finishn(RView *__unsafe_unretained *v, u8 **out, int n, int w, int h) {
    id<MTLBuffer> b[8];
    u32 bytes_ = (u32)(w * h * 4);
    for (int i = 0; i < n; i++) {
        b[i] = [dev newBufferWithLength:bytes_ options:MTLResourceStorageModeShared];
        [blit() copyFromTexture:view_texture(v[i], 0) sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
            sourceSize:MTLSizeMake(w, h, 1) toBuffer:b[i] destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:bytes_];
    }
    end_enc();
    if (!cmd) return 0;
    send();
    [cmd waitUntilCompleted];
    if (cmd.error) {
        fprintf(stderr, "%s\n", cmd.error.localizedDescription.UTF8String);
        cmd = nil;
        return 0;
    }
    for (int i = 0; i < n; i++)
        memcpy(out[i], b[i].contents, bytes_);
    cmd = nil;
    return 1;
}
static int finish(RView *v, u8 *out, int w, int h) {
    RView *__unsafe_unretained a[1] = {v};
    u8 *o[1] = {out};
    return finishn(a, o, 1, w, h);
}
static int chk9(const char *name, const u8 *p, int x0, int y0, int x1, int y1, int w, int r, int g_, int b, int a) {
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const u8 *q = p + (y * w + x) * 4;
            if (abs(q[0] - r) > 1 || abs(q[1] - g_) > 1 || abs(q[2] - b) > 1 || abs(q[3] - a) > 1) {
                fprintf(stderr, "%s: pixel %d,%d is %u,%u,%u,%u, expected %d,%d,%d,%d\n",
                    name, x, y, q[0], q[1], q[2], q[3], r, g_, b, a);
                return 0;
            }
        }
    return 1;
}
static void basic_vs(Sh *s, int model) {
    *s = start9(0, model);
    if (model >= 0x200) ins9(s, 31, decl9(0, 0), dst9(1, 0));
    if (model == 0x300) ins9(s, 31, decl9(0, 0), dst9(6, 0));
    ins9(s, 1, dst9(model == 0x300 ? 6 : 4, 0), src9(1, 0));
    ins9(s, 65535);
}
static void basic_ps(Sh *s, int model) {
    *s = start9(1, model);
    ins9(s, 1, dst9(model == 0x101 ? 0 : 8, 0), src9(2, 0));
    ins9(s, 65535);
}
static int g1(void) {
    const char *name = "test 1";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x101), basic_ps(&ps, 0x101);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 1, sh.c[1].c[0][1] = .5f, sh.c[1].c[0][2] = .25f, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    return chk9(name, out, 0, 0, 16, 16, 16, 255, 128, 64, 255);
}
static int g2(void) {
    const char *name = "test 2";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 1, sh.c[1].c[0][1] = .25f, sh.c[1].c[0][2] = .75f, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    return chk9(name, out, 0, 0, 16, 16, 16, 255, 64, 191, 255);
}
static int g3(void) {
    const char *name = "test 3";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x300), basic_ps(&ps, 0x300);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = .25f, sh.c[1].c[0][1] = .25f, sh.c[1].c[0][2] = .25f, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    return chk9(name, out, 0, 0, 16, 16, 16, 64, 64, 64, 255);
}
static int g4(void) {
    const char *name = "test 4";
    fresh();
    RView *tv = mkview(32, 32, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    sh.key[0].pretransformed = 1;
    sh.key[0].in[0] = (Sf9In){9, 0, 0, 1};
    sh.key[0].in[1] = (Sf9In){10, 0, 0, 1};
    sh.key[1].targets = 1;
    static const u8 stage0[] = {2, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0};
    memcpy(sh.key[1].stage[0], stage0, sizeof stage0);
    sh.key[1].stage[1][0] = 1;
    sh.st.half[0] = 2.f / 32, sh.st.half[1] = -2.f / 32;
    sh.st.half[2] = -1 + 1.f / 32, sh.st.half[3] = 1 - 1.f / 32;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {
        2, 3, 0, 1, .2f, .4f, .6f, 1,  10, 3, 0, 1, .2f, .4f, .6f, 1,  2, 9, 0, 1, .2f, .4f, .6f, 1,
        10, 3, 0, 1, .2f, .4f, .6f, 1,  10, 9, 0, 1, .2f, .4f, .6f, 1,  2, 9, 0, 1, .2f, .4f, .6f, 1
    };
    u32 el[] = {0, 0, 0, 2, 0, 0, 1, 0, 16, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 32) || !layout9(3, el, 2) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(32, 32) || !raster9(5) ||
        !command(SFC_FILL9, (u32[]){20, 0, fb(0), fb(0), fb(0), fb(1), 0}, 7, 0, 0) || !draw9(6, 0))
        return bad(name, "commands");
    u8 out[32 * 32 * 4];
    if (!finish(tv, out, 32, 32)) return bad(name, "readback");
    if (!chk9(name, out, 2, 3, 10, 9, 32, 51, 102, 153, 255) ||
        !chk9(name, out, 0, 0, 32, 3, 32, 0, 0, 0, 255) ||
        !chk9(name, out, 0, 9, 32, 32, 32, 0, 0, 0, 255) ||
        !chk9(name, out, 0, 3, 2, 9, 32, 0, 0, 0, 255) ||
        !chk9(name, out, 10, 3, 32, 9, 32, 0, 0, 0, 255)) return 0;
    return 1;
}
static int g5(void) {
    const char *name = "test 5";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh ps;
    basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[1] = 2;
    sh.key[0].pretransformed = 1;
    sh.key[0].in[0] = (Sf9In){9, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.st.half[0] = 2.f / 16, sh.st.half[1] = -2.f / 16;
    sh.st.half[2] = -1 + 1.f / 16, sh.st.half[3] = 1 - 1.f / 16;
    sh.c[1].c[0][0] = .5f, sh.c[1].c[0][1] = .25f, sh.c[1].c[0][2] = 1, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {
        0, 0, 0, 1, 16, 0, 0, 1, 0, 16, 0, 1, 16, 0, 0, 1, 16, 16, 0, 1, 0, 16, 0, 1
    };
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(6, 0))
        return bad(name, "fixed vertex");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    if (!chk9(name, out, 0, 0, 16, 16, 16, 128, 64, 255, 255)) return 0;

    fresh();
    tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs;
    vs = start9(0, 0x200);
    ins9(&vs, 31, decl9(0, 0), dst9(1, 0));
    ins9(&vs, 31, decl9(10, 0), dst9(1, 1));
    ins9(&vs, 1, dst9(4, 0), src9(1, 0));
    ins9(&vs, 1, dst9(5, 0), src9(1, 1));
    ins9(&vs, 65535);
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0)) return bad(name, "shader vs");
    sh.shader[0] = 1;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[0].in[1] = (Sf9In){10, 0, 0, 1};
    sh.key[1].targets = 1;
    static const u8 stage0[] = {2, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0};
    memcpy(sh.key[1].stage[0], stage0, sizeof stage0);
    sh.key[1].stage[1][0] = 1;
    if (!send9(&sh)) return bad(name, "set9 vs");
    static const float v2[] = {
        -1, -1, 0, 1, 0, 1, 0, 1,  3, -1, 0, 1, 0, 1, 0, 1,  -1, 3, 0, 1, 0, 1, 0, 1
    };
    u32 el2[] = {0, 0, 0, 2, 0, 0, 1, 0, 16, 2, 0, 0};
    if (!vb9(4, v2, sizeof v2, 32) || !layout9(3, el2, 2) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "vs2 fixed pixel");
    if (!finish(tv, out, 16, 16)) return bad(name, "readback 2");
    return chk9(name, out, 0, 0, 16, 16, 16, 0, 255, 0, 255);
}
static int g6(void) {
    const char *name = "test 6";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.key[1].alphafunc = 5;
    sh.st.alpharef = .5f;
    sh.c[1].c[0][0] = 1, sh.c[1].c[0][1] = 0, sh.c[1].c[0][2] = 0, sh.c[1].c[0][3] = .25f;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) ||
        !command(SFC_FILL9, (u32[]){20, 0, fb(0), fb(0), fb(0), fb(1), 0}, 7, 0, 0) || !draw9(3, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    if (!chk9(name, out, 0, 0, 16, 16, 16, 0, 0, 0, 255)) return 0;
    if (!setpx9(1, 0, 0, .75f) || !draw9(3, 0)) return bad(name, "second draw");
    if (!finish(tv, out, 16, 16)) return bad(name, "readback 2");
    return chk9(name, out, 0, 0, 16, 16, 16, 255, 0, 0, 191);
}
static int g7(void) {
    const char *name = "test 7";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.key[1].fogt = 3;
    sh.st.fog[0] = .25f, sh.st.fog[1] = .75f;
    sh.st.fogcolor[0] = 1, sh.st.fogcolor[1] = 0, sh.st.fogcolor[2] = 0;
    sh.c[1].c[0][0] = 0, sh.c[1].c[0][1] = 0, sh.c[1].c[0][2] = 1, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, .5f, 1, 3, -1, .5f, 1, -1, 3, .5f, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    return chk9(name, out, 0, 0, 16, 16, 16, 128, 0, 128, 255);
}
static int g8(void) {
    static const struct { const char *label; int type; u32 dim, depth, array, vdim, layers; float coord[3]; int r, g, b; } c[] = {
        {"2D", 1, 3, 1, 1, 3, 1, {.75f, .25f, 0}, 0, 255, 0},
        {"3D", 2, 4, 2, 1, 4, 1, {.25f, .25f, .25f}, 0, 0, 255},
        {"cube", 3, 3, 1, 6, 5, 6, {1, 0, 0}, 0, 255, 0},
    };
    for (int i = 0; i < 3; i++) {
        char name[32];
        snprintf(name, sizeof name, "test 8 %s", c[i].label);
        fresh();
        if (!resource9(10, c[i].dim, 28, 2, 2, c[i].depth, 1, c[i].array)) return bad(name, "resource");
        if (c[i].type == 1) {
            u32 px[4] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff};
            if (!update9(10, 0, 0, 0, 0, 2, 2, 1, px)) return bad(name, "update");
        } else if (c[i].type == 2) {
            u32 px[8];
            for (int j = 0; j < 8; j++) px[j] = 0xffff0000;
            if (!update9(10, 0, 0, 0, 0, 2, 2, 2, px)) return bad(name, "update");
        } else {
            u32 px[4] = {0xff00ff00, 0xff00ff00, 0xff00ff00, 0xff00ff00};
            for (u32 j = 0; j < 6; j++)
                if (!update9(10, j, 0, 0, 0, 2, 2, 1, px)) return bad(name, "update");
        }
        if (!view9(11, 10, SFV_SRV, 0, c[i].vdim, 1, c[i].layers, 0) ||
            !command(SFC_SET_SRV, (u32[]){0, 0, 11}, 3, 0, 0) || !sampler9(12))
            return bad(name, "view");
        RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
        set_object(20, tv);
        Sh vs, ps;
        basic_vs(&vs, 0x200), tex_ps(&ps, c[i].type);
        Sf9Shadow sh;
        memset(&sh, 0, sizeof sh);
        if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
        sh.shader[0] = 1, sh.shader[1] = 2;
        sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
        sh.key[1].targets = 1;
        sh.key[1].sampler[0] = (u8)c[i].type;
        sh.c[1].c[0][0] = c[i].coord[0], sh.c[1].c[0][1] = c[i].coord[1], sh.c[1].c[0][2] = c[i].coord[2], sh.c[1].c[0][3] = 1;
        if (!send9(&sh)) return bad(name, "set9");
        static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
        u32 el[] = {0, 0, 0, 2, 0, 0};
        if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
            !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
            return bad(name, "commands");
        u8 out[16 * 16 * 4];
        if (!finish(tv, out, 16, 16)) return bad(name, "readback");
        if (!chk9(name, out, 0, 0, 16, 16, 16, c[i].r, c[i].g, c[i].b, 255)) return 0;
    }
    return 1;
}
static int g9(void) {
    const char *name = "test 9";
    fresh();
    if (!resource9(10, 3, 28, 2, 2, 1, 1, 1)) return bad(name, "resource");
    u32 px[4] = {0x281e140a, 0x281e140a, 0x281e140a, 0x281e140a};
    u32 sw = 2 | 3 << 3 | 4 << 6 | 1 << 9;
    if (!update9(10, 0, 0, 0, 0, 2, 2, 1, px) ||
        !view9(11, 10, SFV_SRV, 0, 3, 1, 1, sw << 8) ||
        !command(SFC_SET_SRV, (u32[]){0, 0, 11}, 3, 0, 0) || !sampler9(12))
        return bad(name, "view");
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), tex_ps(&ps, 1);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.key[1].sampler[0] = 1;
    sh.c[1].c[0][0] = .25f, sh.c[1].c[0][1] = .25f, sh.c[1].c[0][2] = 0, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    return chk9(name, out, 0, 0, 16, 16, 16, 20, 30, 40, 10);
}
static int g10(void) {
    const char *name = "test 10";
    fresh();
    RView *tv = mkview(16, 16, 87, 91, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = .5f, sh.c[1].c[0][1] = .5f, sh.c[1].c[0][2] = .5f, sh.c[1].c[0][3] = .5f;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    return chk9(name, out, 0, 0, 16, 16, 16, 188, 188, 188, 128);
}
static int g11(void) {
    const char *name = "test 11";
    fresh();
    RView *t0 = mkview(16, 16, 28, 28, SFV_RTV), *t1 = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, t0), set_object(21, t1);
    Sh vs, ps;
    basic_vs(&vs, 0x200);
    ps = start9(1, 0x200);
    ins9(&ps, 1, dst9(8, 0), src9(2, 0));
    ins9(&ps, 1, dst9(8, 1), src9(2, 1));
    ins9(&ps, 65535);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 3;
    sh.c[1].c[0][0] = 1, sh.c[1].c[0][1] = 0, sh.c[1].c[0][2] = 0, sh.c[1].c[0][3] = 1;
    sh.c[1].c[1][0] = 0, sh.c[1].c[1][1] = 0, sh.c[1].c[1][2] = 1, sh.c[1].c[1][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    u32 rt[] = {20, 21};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 2, rt) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 o0[16 * 16 * 4], o1[16 * 16 * 4];
    RView *__unsafe_unretained tv[2] = {t0, t1};
    u8 *oo[2] = {o0, o1};
    if (!finishn(tv, oo, 2, 16, 16)) return bad(name, "readback");
    if (!chk9(name, o0, 0, 0, 16, 16, 16, 255, 0, 0, 255)) return 0;
    return chk9(name, o1, 0, 0, 16, 16, 16, 0, 0, 255, 255);
}
static int g12(void) {
    const char *name = "test 12";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 1, sh.c[1].c[0][1] = 0, sh.c[1].c[0][2] = 0, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {
        -1, -1, 0, 1,  0, -1, 0, 1,  0, 1, 0, 1,
        -1, -1, 0, 1,  0, 1, 0, 1,  -1, 1, 0, 1,
        0, -1, 0, 1,  1, -1, 0, 1,  1, 1, 0, 1,
        0, -1, 0, 1,  1, 1, 0, 1,  0, 1, 0, 1
    };
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5))
        return bad(name, "commands");
    u64 passes = st.passes;
    if (!draw9(6, 0) || !setpx9(0, 1, 0, 1) || !draw9(6, 6)) return bad(name, "draw");
    if (st.passes != passes + 1) return bad(name, "second draw started a new pass");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    if (!chk9(name, out, 0, 0, 8, 16, 16, 255, 0, 0, 255)) return 0;
    return chk9(name, out, 8, 0, 16, 16, 16, 0, 255, 0, 255);
}
static int g13(void) {
    const char *name = "test 13";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[0].clips = 1;
    sh.st.clip[0][0] = 1;
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 0, sh.c[1].c[0][1] = 1, sh.c[1].c[0][2] = 0, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {
        -1, -1, 0, 1,  1, -1, 0, 1,  1, 1, 0, 1,
        -1, -1, 0, 1,  1, 1, 0, 1,  -1, 1, 0, 1
    };
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) ||
        !command(SFC_FILL9, (u32[]){20, 0, fb(0), fb(0), fb(0), fb(1), 0}, 7, 0, 0) || !draw9(6, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    if (!chk9(name, out, 0, 0, 8, 16, 16, 0, 0, 0, 255)) return 0;
    return chk9(name, out, 8, 0, 16, 16, 16, 0, 255, 0, 255);
}
static int g14(void) {
    const char *name = "test 14";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV), *dv = mkview(16, 16, 40, 40, SFV_DSV);
    set_object(20, tv), set_object(21, dv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 0, sh.c[1].c[0][1] = 1, sh.c[1].c[0][2] = 0, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {
        -1, -1, .75f, 1,  1, -1, .75f, 1,  1, 1, .75f, 1,
        -1, -1, .75f, 1,  1, 1, .75f, 1,  -1, 1, .75f, 1
    };
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(21, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) ||
        !command(SFC_DEPTH, (u32[]){30, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 15, 0, 0) ||
        !command(SFC_SET_DEPTH, (u32[]){30, 0}, 2, 0, 0) ||
        !command(SFC_FILL9, (u32[]){20, 0, fb(0), fb(0), fb(0), fb(1), 0}, 7, 0, 0) ||
        !command(SFC_FILL9, (u32[]){21, 1, fb(1), 0, 0, 0, 0}, 7, 0, 0) ||
        !command(SFC_FILL9, (u32[]){20, 0, fb(1), fb(0), fb(0), fb(1), 1, 0, 0, 8, 16}, 11, 0, 0) ||
        !command(SFC_FILL9, (u32[]){21, 1, fb(.5f), 0, 0, 0, 1, 0, 0, 8, 16}, 11, 0, 0) ||
        !draw9(6, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    if (!chk9(name, out, 0, 0, 8, 16, 16, 255, 0, 0, 255)) return 0;
    return chk9(name, out, 8, 0, 16, 16, 16, 0, 255, 0, 255);
}
static int g15(void) {
    const char *name = "test 15";
    fresh();
    if (!resource9(10, 3, 28, 2, 2, 1, 1, 1)) return bad(name, "resource");
    u32 px[4] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff};
    if (!update9(10, 0, 0, 0, 0, 2, 2, 1, px) || !view9(11, 10, SFV_SRV, 0, 3, 1, 1, 0))
        return bad(name, "source");
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    u32 b1[] = {20, 11, 0, 0, 2, 2, 0, 0, 4, 4, 0};
    u32 b2[] = {20, 11, 0, 0, 2, 2, 8, 0, 4, 4, 0};
    u32 b3[] = {20, 11, 0, 0, 2, 2, 12, 0, 16, 4, 1};
    if (!command(SFC_FILL9, (u32[]){20, 0, fb(0), fb(0), fb(0), fb(1), 0}, 7, 0, 0) ||
        !command(SFC_BLT9, b1, 11, 0, 0) || !command(SFC_BLT9, b2, 11, 0, 0) ||
        !command(SFC_BLT9, b3, 11, 0, 0))
        return bad(name, "blt");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    if (!chk9(name, out, 0, 0, 2, 2, 16, 255, 0, 0, 255) ||
        !chk9(name, out, 2, 0, 4, 2, 16, 0, 255, 0, 255) ||
        !chk9(name, out, 0, 2, 2, 4, 16, 0, 0, 255, 255) ||
        !chk9(name, out, 2, 2, 4, 4, 16, 255, 255, 255, 255) ||
        !chk9(name, out, 4, 0, 6, 2, 16, 0, 255, 0, 255) ||
        !chk9(name, out, 6, 0, 8, 2, 16, 255, 0, 0, 255) ||
        !chk9(name, out, 4, 2, 6, 4, 16, 255, 255, 255, 255) ||
        !chk9(name, out, 6, 2, 8, 4, 16, 0, 0, 255, 255) ||
        !chk9(name, out, 13, 1, 14, 2, 16, 159, 64, 64, 255) ||
        !chk9(name, out, 14, 2, 15, 3, 16, 159, 191, 191, 255) ||
        !chk9(name, out, 8, 0, 12, 4, 16, 0, 0, 0, 255) ||
        !chk9(name, out, 0, 4, 16, 16, 16, 0, 0, 0, 255))
        return 0;
    return 1;
}
static int g16(void) {
    const char *name = "test 16";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 1, sh.c[1].c[0][1] = 0, sh.c[1].c[0][2] = 0, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {
        -1, -1, 0, 1,  1, -1, 0, 1,  1, 1, 0, 1,
        -1, -1, 0, 1,  1, 1, 0, 1,  -1, 1, 0, 1
    };
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) ||
        !command(SFC_QUERY, (u32[]){30, 1}, 2, 0, 0) ||
        !command(SFC_BEGIN, (u32[]){30}, 1, 0, 0) || !draw9(6, 0) ||
        !command(SFC_END, (u32[]){30, 0, 0}, 3, 0, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    RState *q = state(30, SFC_QUERY);
    if (!q) return bad(name, "query object");
    u64 samples = 0;
    for (NSArray *p in q->parts)
        samples += ((u64 *)bytes(p[0]))[[p[1] unsignedIntValue]];
    if (samples != 256) {
        fprintf(stderr, "%s: occlusion count is %llu, expected 256\n", name, samples);
        return 0;
    }
    return chk9(name, out, 0, 0, 16, 16, 16, 255, 0, 0, 255);
}
static int g17(void) {
    const char *name = "test 17";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV), *dv = mkview(16, 16, 40, 40, SFV_DSV);
    set_object(20, tv), set_object(21, dv);
    int r = 0;
    u32 z[16] = {0};
    r |= command(SFC_SET9, z, 1, 0, 0);
    r |= command(SFC_FILL9, z, 6, 0, 0);
    r |= command(SFC_BLT9, z, 10, 0, 0);
    r |= command(SFC_SHADER9, z, 1, 0, 0);
    u32 ne1[11] = {4321, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1};
    r |= command(SFC_FILL9, ne1, 11, 0, 0);
    u32 ne2[11] = {4321, 4322, 0, 0, 2, 2, 0, 0, 4, 4, 0};
    r |= command(SFC_BLT9, ne2, 11, 0, 0);
    u32 o1[2] = {(u32)(sizeof(Sf9Shadow) / 4), 0}, o2[2] = {0xffffffffu, 0}, o3[2] = {8, 4};
    r |= command(SFC_SET9, o1, 2, 0, 0);
    r |= command(SFC_SET9, o2, 2, 0, 0);
    r |= command(SFC_BLOB, o3, 2, 0, 0);
    u32 nf[7] = {21, 1, 0x7fc00000u, 0, 0, 0, 0};
    r |= command(SFC_FILL9, nf, 7, 0, 0);
    if (r != 0 && r != 1) return bad(name, "bad return");
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 1, sh.c[1].c[0][1] = 1, sh.c[1].c[0][2] = 0, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 out[16 * 16 * 4];
    if (!finish(tv, out, 16, 16)) return bad(name, "readback");
    return chk9(name, out, 0, 0, 16, 16, 16, 255, 255, 0, 255);
}
static int g18(void) {
    const char *name = "test 18";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 0, sh.c[1].c[0][1] = 0, sh.c[1].c[0][2] = 1, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-.5f, -.5f, 0, 1, .5f, -.5f, 0, 1, 0, .5f, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5))
        return bad(name, "commands");
    for (int run = 0; run < 2; run++) {
        double t0 = [NSProcessInfo processInfo].systemUptime;
        u64 d0 = st.draws;
        for (u32 i = 0; i < 10000; i++)
            if (!setpx9((i & 1) ? 1.f : 0.f, (float)(i & 3) / 3.f, .5f, 1) || !draw9(3, 0))
                return bad(name, "loop");
        double tenc = ([NSProcessInfo processInfo].systemUptime - t0) * 1000;
        end_enc();
        if (!cmd) return bad(name, "no command buffer");
        send();
        [cmd waitUntilCompleted];
        double tall = ([NSProcessInfo processInfo].systemUptime - t0) * 1000;
        if (cmd.error) {
            fprintf(stderr, "%s: %s\n", name, cmd.error.localizedDescription.UTF8String);
            cmd = nil;
            return 0;
        }
        cmd = nil;
        if (st.draws != d0 + 10000) return bad(name, "draw count");
        if (run) printf("test 18: 10000 draws, %.3f ms encoding, %.3f ms all\n", tenc, tall);
    }
    return 1;
}
static int snap9(void) {
    const char *name = "test snap";
    fresh();
    RView *tv = mkview(16, 16, 28, 28, SFV_RTV);
    set_object(20, tv);
    Sh vs, ps;
    basic_vs(&vs, 0x200), basic_ps(&ps, 0x200);
    Sf9Shadow sh;
    memset(&sh, 0, sizeof sh);
    if (!shader9obj(1, &vs, 0) || !shader9obj(2, &ps, 1)) return bad(name, "shader");
    sh.shader[0] = 1, sh.shader[1] = 2;
    sh.key[0].in[0] = (Sf9In){0, 0, 0, 1};
    sh.key[1].targets = 1;
    sh.c[1].c[0][0] = 1, sh.c[1].c[0][1] = .25f, sh.c[1].c[0][2] = .75f, sh.c[1].c[0][3] = 1;
    if (!send9(&sh)) return bad(name, "set9");
    static const float v[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    u32 el[] = {0, 0, 0, 2, 0, 0};
    if (!vb9(4, v, sizeof v, 16) || !layout9(3, el, 1) || !topo9(4) ||
        !targets9(0, 1, (u32[]){20}) || !viewport9(16, 16) || !raster9(5) || !draw9(3, 0))
        return bad(name, "commands");
    u8 a[16 * 16 * 4], b[16 * 16 * 4];
    if (!finish(tv, a, 16, 16) || !chk9(name, a, 0, 0, 16, 16, 16, 255, 64, 191, 255)) return bad(name, "first");
    char path[] = "build/nine_snapXXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return bad(name, "temp");
    close(fd);
    Snap *sp = snap_create(path);
    if (!sp) return bad(name, "create");
    render_save(sp);
    if (snap_close(sp)) return bad(name, "close");
    sp = snap_open(path);
    if (!sp) return bad(name, "open");
    render_load(sp);
    snap_close(sp);
    unlink(path);
    RView *tv2 = typed(20, [RView class]);
    if (!tv2 || !typed(1, [Shader9 class]) || !typed(2, [Shader9 class])) return bad(name, "handles");
    if (!finish(tv2, b, 16, 16) || memcmp(a, b, sizeof a)) return bad(name, "target contents");
    if (!draw9(3, 0) || !finish(tv2, b, 16, 16) || memcmp(a, b, sizeof a)) return bad(name, "redraw");
    return 1;
}
// Copies between colour orders: a full screen RGBA or 10-bit swap chain onto the BGRA screen (DXGI's Blt)
static int recolour_case(const char *name, u32 sf, u32 df, int samples, u32 op, const int *want, int part) {
    fresh();
    RView *sv = mkview(16, 16, sf, sf, SFV_RTV), *dv = mkview(16, 16, df, df, SFV_RTV);
    if (samples > 1) {
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:sv->r->f width:16 height:16 mipmapped:NO];
        t.textureType = MTLTextureType2DMultisample, t.sampleCount = samples, t.storageMode = MTLStorageModePrivate;
        t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
        sv->r->t = [dev newTextureWithDescriptor:t], sv->r->d.samples = samples;
    }
    set_object(20, sv), set_object(21, dv), set_object(22, sv->r), set_object(23, dv->r);
    if (!command(SFC_CLEAR_RT, (u32[]){20, fb(1), fb(.5f), fb(0), fb(1)}, 5, 0, 0) || !command(SFC_CLEAR_RT, (u32[]){21, fb(0), fb(1), fb(0), fb(1)}, 5, 0, 0))
        return bad(name, "clear");
    int ok = op == SFC_COPY ? command(op, part ? (u32[]){23, 0, 4, 6, 0, 22, 0, 1, 2, 0, 5, 3, 1} : (u32[]){23, 0, 0, 0, 0, 22, 0, 0, 0, 0, 0, 0, 0}, 13, 0, 0)
           : op == SFC_COPY_ALL ? command(op, (u32[]){23, 22}, 2, 0, 0) : command(op, (u32[]){23, part == 2, 22, part == 3, df}, 5, 0, 0); // part 2, 3: a slice that is not there
    if (!ok) return bad(name, "copy");
    u8 out[16 * 16 * 4];
    if (!finish(dv, out, 16, 16)) return bad(name, "readback");
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int in = !part || (part == 1 && x >= 4 && x < 9 && y >= 6 && y < 9);
            const int green[4] = {0, 255, 0, 255}, *w = in ? want : green;
            for (int k = 0; k < 4; k++)
                if (abs(out[(y * 16 + x) * 4 + k] - w[k]) > 1) {
                    fprintf(stderr, "%s: %d,%d byte %d is %d, expected %d\n", name, x, y, k, out[(y * 16 + x) * 4 + k], w[k]);
                    return 0;
                }
        }
    return 1;
}
static int g19(void) {
    const int bgra[4] = {0, 128, 255, 255}, rgba[4] = {255, 128, 0, 255}, kept[4] = {0, 188, 255, 255}; // half of the light is byte 188 in sRGB
    return recolour_case("RGBA to the screen", 28, 87, 1, SFC_COPY, bgra, 0) && recolour_case("sRGB RGBA to the screen", 29, 87, 1, SFC_COPY, kept, 0) &&
           recolour_case("a part of RGBA to BGRA", 28, 87, 1, SFC_COPY, bgra, 1) && recolour_case("BGRA to RGBA", 87, 28, 1, SFC_COPY_ALL, rgba, 0) &&
           recolour_case("10-bit to the screen", 24, 87, 1, SFC_COPY, bgra, 0) && recolour_case("smoothed RGBA to the screen", 29, 87, 4, SFC_RESOLVE, kept, 0) &&
           recolour_case("a resolve to no slice", 87, 87, 4, SFC_RESOLVE, bgra, 2) && recolour_case("a resolve from no slice", 87, 87, 4, SFC_RESOLVE, bgra, 3) &&
           recolour_case("a smoothed RGBA to no slice", 28, 87, 4, SFC_RESOLVE, bgra, 2) &&
           recolour_case("a plain copy", 87, 87, 1, SFC_COPY, bgra, 0);
}
int main(void) {
    @autoreleasepool {
        dev = MTLCreateSystemDefaultDevice();
        if (!dev) {
            puts("no Metal device");
            return 77;
        }
        queue = [dev newCommandQueue];
        pipes = [NSMutableDictionary dictionary], chunks = [NSMutableArray array], fifo = [NSMutableArray array];
        now = [Sub new], now->after = [NSMutableArray array];
        zeros = [dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
        if (!g1() || !g2() || !g3() || !g4() || !g5() || !g6() || !g7() || !g8() || !g9() || !g10() || !g11() || !g12() || !g13() || !g14() || !g15() || !g16() || !g17() || !g18() || !g19() || !snap9()) return 1;
        return 0;
    }
}
