// SPDX-License-Identifier: GPL-3.0-only
#import <Metal/Metal.h>
#include "../src/sm3.h"
#include <math.h>
#include <assert.h>

typedef uint32_t U;
typedef struct { U w[256];int n,model; } Shader;
static U seed=9;
static U rnd(int n) {
    seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;
    return seed%n;
}
static U bits(float f) { U u;memcpy(&u,&f,4);return u; }
static U reg9(U t,int i) { return 0x80000000|((t&7)<<28)|((t&24)<<8)|i; }
static U dst(int t,int i) { return reg9(t,i)|0xf0000; }
static U src(int t,int i) { return reg9(t,i)|0xe40000; }
static U scalar(int t,int i) { return reg9(t,i); }
static Shader start(int ps,int model) {
    return (Shader){{(ps?0xffff0000:0xfffe0000)|model},1,model};
}
static void emit(Shader *s,U op,const U *args,int n) {
    assert(s->n+1+n<256);
    s->w[s->n++]=op|(s->model>=0x200?n<<24:0);
    for (int j=0;j<n;j++) s->w[s->n++]=args[j];
}
#define ins(s,op,...) emit(s,op,(U[]){__VA_ARGS__},sizeof((U[]){__VA_ARGS__})/4)
static void def(Shader *s,int j,float x) { ins(s,81,dst(2,j),bits(x),bits(x),bits(x),bits(x)); }
static Shader vertex9(int model) {
    Shader s=start(0,model);
    if (model>=0x200) ins(&s,31,0x80000000,dst(1,0));
    if (model==0x300) ins(&s,31,0x80000000,dst(6,0));
    ins(&s,1,dst(model==0x300?6:4,0),src(1,0));
    ins(&s,65535);
    return s;
}
static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static int pairs,checks;
static id<MTLFunction> compile9(char *s) {
    NSError *e=nil;
    MTLCompileOptions *opt=[MTLCompileOptions new];
    opt.mathMode=MTLMathModeSafe;
    id<MTLLibrary> lib=[dev newLibraryWithSource:@(s) options:opt error:&e];
    if (!lib) { fprintf(stderr,"%s\n%s\n",s,e.description.UTF8String);exit(1); }
    return [lib newFunctionWithName:@"main0"];
}
static void evaluate(id<MTLRenderPipelineState> p,float expect) {
    MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float width:1 height:1 mipmapped:NO];
    td.usage=MTLTextureUsageRenderTarget;
    td.storageMode=MTLStorageModeShared;
    id<MTLTexture> tex=[dev newTextureWithDescriptor:td];
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=tex;
    pass.colorAttachments[0].loadAction=MTLLoadActionClear;
    pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    id<MTLCommandBuffer> cmd=[queue commandBuffer];
    id<MTLRenderCommandEncoder> enc=[cmd renderCommandEncoderWithDescriptor:pass];
    [enc setRenderPipelineState:p];
    float vertices[]={-1,-1,0,1,3,-1,0,1,-1,3,0,1};
    [enc setVertexBytes:vertices length:sizeof vertices atIndex:2];
    Sf9Const cb={0};Sf9State state={0};
    for (int j=0;j<4;j++) {
        state.world[0][j][j]=state.view[j][j]=state.proj[j][j]=1;
        state.factor[j]=.25f;state.stageconstant[0][j]=.5f;
    }
    id<MTLBuffer> b=[dev newBufferWithBytes:&cb length:sizeof cb options:MTLResourceStorageModeShared];
    [enc setVertexBuffer:b offset:0 atIndex:0];
    [enc setFragmentBuffer:b offset:0 atIndex:0];
    [enc setVertexBytes:&state length:sizeof state atIndex:1];
    [enc setFragmentBytes:&state length:sizeof state atIndex:1];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];[cmd commit];[cmd waitUntilCompleted];
    float v[4]={0};
    [tex getBytes:v bytesPerRow:16 fromRegion:MTLRegionMake2D(0,0,1,1) mipmapLevel:0];
    if (cmd.error || !isfinite(v[0]) || fabsf(v[0]-expect)>0.0002f) {
        fprintf(stderr,"pair %d: expected %g got %g %s\n",pairs,expect,v[0],cmd.error.description.UTF8String);
        exit(1);
    }
    checks++;
}
static char *translate(Shader *s,int ps,Sf9Key *k,Sf9Info *f) {
    char err[160];
    char *r=sm3_msl(s?s->w:0,s?s->n:0,ps,k,f,err);
    if (!r) { fprintf(stderr,"pair %d stage %d: %s\n",pairs,ps,err);exit(1); }
    assert(strstr(r,"main0("));
    return r;
}
static void pair9(Shader *vs,Shader *ps,Sf9Key k,float expect) {
    @autoreleasepool {
        pairs++;
        k.ps_major=ps?ps->model>>8:0;
        k.in[0]=(Sf9In){k.pretransformed?9:0,0,0,1};
        if (!k.targets) k.targets=1;
        Sf9Info vi,pi;
        char *v=translate(vs,0,&k,&vi),*p=translate(ps,1,&k,&pi);
        if (ps && ps->model==0x300 && k.targets==15) {
            assert(vi.samplers==(1u<<16) && pi.color==15 && pi.depth);
            assert(strstr(v,"clamp(0+int(") && strstr(p,"clamp(0+al"));
        }
        if (dev) {
            MTLRenderPipelineDescriptor *d=[MTLRenderPipelineDescriptor new];
            d.vertexFunction=compile9(v);d.fragmentFunction=compile9(p);
            MTLVertexDescriptor *vd=[MTLVertexDescriptor vertexDescriptor];
            for (int j=0;j<16;j++) if (k.in[j].present) {
                vd.attributes[j].format=MTLVertexFormatFloat4;
                vd.attributes[j].bufferIndex=2;
                vd.attributes[j].offset=16*j;
                vd.layouts[2].stride=16*(j+1);
            }
            d.vertexDescriptor=vd;
            for (int j=0;j<4;j++) if (k.targets>>j&1) d.colorAttachments[j].pixelFormat=MTLPixelFormatRGBA32Float;
            if (pi.depth) d.depthAttachmentPixelFormat=MTLPixelFormatDepth32Float;
            d.inputPrimitiveTopology=k.points?MTLPrimitiveTopologyClassPoint:MTLPrimitiveTopologyClassTriangle;
            NSError *err=nil;
            id<MTLRenderPipelineState> pipe=[dev newRenderPipelineStateWithDescriptor:d error:&err];
            if (!pipe) { fprintf(stderr,"%s\n%s\n%s\n",v,p,err.description.UTF8String);exit(1); }
            if (isfinite(expect)) evaluate(pipe,expect);
        }
        free(v);free(p);
    }
}
static void arithmetic(void) {
    static const struct { int op,n;float value; } tests[]={
        {1,1,.25},{2,2,.75},{3,2,-.25},{4,3,.875},{5,2,.125},{6,1,4},{7,1,2},{8,2,.375},{9,2,.5},
        {10,2,.25},{11,2,.5},{12,2,1},{13,2,0},{14,1,1.1892071},{15,1,-2},{16,1,1},{17,2,1},
        {18,3,.6875},{19,1,.25},{20,2,.5},{21,2,.5},{22,2,.375},{23,2,.375},{24,2,.375},
        {32,2,.5},{33,2,0},{34,3,1},{35,1,.25},{36,1,.57735027},{37,1,.96891242},
        {78,1,1.1892071},{79,1,-2},{88,3,.5},{90,3,1},{91,1,0},{92,1,0}
    };
    for (int j=0;j<sizeof tests/sizeof *tests;j++) {
        Shader v=vertex9(0x200),p=start(1,0x300);
        def(&p,0,.25);def(&p,1,.5);def(&p,2,.75);
        U a[]={dst(0,0),src(2,0),src(2,1),src(2,2)};
        emit(&p,tests[j].op,a,tests[j].n+1);
        ins(&p,1,dst(8,0),src(0,0));ins(&p,65535);
        pair9(&v,&p,(Sf9Key){0},tests[j].value);
    }
}
static void legacy(void) {
    for (int j=1;j<=4;j++) {
        Shader v=vertex9(0x101),p=start(1,0x100+j);
        if (j<4) ins(&p,64,dst(3,0));
        else { ins(&p,64,dst(0,0),src(3,0));ins(&p,65533);ins(&p,66,dst(0,0),src(3,0)); }
        ins(&p,1,dst(0,0),src(1,0));ins(&p,65535);
        pair9(&v,&p,(Sf9Key){.sampler={1}},NAN);
    }
    for (int op=65;op<=89;op++) {
        if (op==75 || op==78 || op==79 || op==81 || op==88) continue;
        int m=op==87 || op==89?4:op==84?3:op>=82?2:1;
        Shader v=vertex9(0x300),p=start(1,0x100+m);
        U t=dst(3,3),a=src(3,0);
        if (op==72 || op==84) ins(&p,71,dst(3,2),a);
        if (op==74 || op==76 || op==77 || op==86) {ins(&p,73,dst(3,1),a);ins(&p,73,dst(3,2),a);}
        if (op==65 || op==66) ins(&p,op,t);
        else if (op==76) ins(&p,op,t,a,src(2,0));
        else if (op==80) ins(&p,op,dst(0,0),src(0,0)|0xff0000,src(1,0),src(1,1));
        else if (op==87) ins(&p,op,dst(0,5));
        else if (op==89) ins(&p,op,dst(0,0),src(0,1),src(0,2));
        else ins(&p,op,t,a);
        ins(&p,1,dst(0,0),src(3,3));ins(&p,65535);
        pair9(&v,&p,(Sf9Key){.sampler={1,1,1,op==74 || op==76 || op==77?3:1}},NAN);
    }
    for (int j=0;j<11;j++) {
        Shader v=vertex9(0x101),p=start(1,0x104);
        int shifts[]={1,2,3,13,14,15};
        ins(&p,1,reg9(0,0)|0x170000|(shifts[j%6]<<24),src(3,0)|(j<<24));
        ins(&p,0x40000001,reg9(0,0)|0x80000,src(1,0));ins(&p,65535);
        pair9(&v,&p,(Sf9Key){0},NAN);
    }
}
static void modern(void) {
    Shader v=vertex9(0x201),p=start(1,0x201);
    v.n--;
    ins(&v,37,reg9(0,0)|0x30000,scalar(2,0),src(2,1),src(2,2));
    ins(&v,1,dst(5,0),src(0,0));ins(&v,65535);
    ins(&p,31,0x80000000,dst(1,0)|0x400000);
    ins(&p,35,dst(0,0)|0x200000,src(1,0)|0xb000000);
    ins(&p,1,dst(8,0),src(0,0));ins(&p,65535);
    pair9(&v,&p,(Sf9Key){.flat=1},NAN);
    v=vertex9(0x300);p=start(1,0x300);
    v.n--;
    ins(&v,31,0x80000005,dst(6,1));
    ins(&v,31,0x90000000,dst(10,0));
    ins(&v,46,dst(3,0),src(1,0));
    ins(&v,1,dst(0,0),src(2,0)|8192,scalar(3,0));
    ins(&v,95,dst(6,1),src(0,0),src(10,0));
    ins(&v,65535);
    ins(&p,31,0x80000005,dst(1,0));ins(&p,31,0x80030005,dst(1,1));
    ins(&p,31,0x80000000,dst(17,0));ins(&p,31,0x80000000,dst(17,1));
    ins(&p,0);
    ins(&p,48,dst(7,0),3,0,1,0);ins(&p,47,dst(14,0),1);
    ins(&p,27,src(15,0),src(7,0));
    ins(&p,1,dst(0,0),src(1,0)|8192,scalar(15,0));
    ins(&p,0x10029,scalar(0,0),scalar(2,1));
    ins(&p,44);ins(&p,42);ins(&p,0x3002d,scalar(0,0),scalar(2,0));ins(&p,43);ins(&p,29);
    ins(&p,38,scalar(7,0));ins(&p,0x4005e,dst(19,0),src(0,0),src(2,0));
    ins(&p,96,scalar(19,0));ins(&p,39);
    ins(&p,40,scalar(14,0));ins(&p,25,src(18,0));ins(&p,43);
    ins(&p,26,src(18,0),scalar(14,0));
    ins(&p,0x10000001,dst(8,0),src(19,0)|0xd000000,src(0,0));
    ins(&p,1,dst(8,1),src(17,0));ins(&p,1,dst(8,2),src(17,1));
    ins(&p,1,dst(8,3),src(1,1));ins(&p,1,dst(9,0),scalar(0,0));
    ins(&p,28);ins(&p,30,src(18,0));ins(&p,1,dst(0,0),src(2,0)|0xc000000);ins(&p,28);ins(&p,65535);
    pair9(&v,&p,(Sf9Key){.targets=15,.missing={[5]=8},.sampler={[16]=1}},NAN);
    for (int j=0;j<8;j++) {
        v=vertex9(0x200);p=start(1,j<3?0x200:0x300);
        int dim=j==5?3:j==6?2:1;
        ins(&p,31,0x80000000u|((U)(dim==3?3:dim==2?4:2)<<27),dst(10,0));
        if (j==3 || j==5 || j==6) ins(&p,93,dst(0,0),src(2,0),src(10,0),src(2,1),src(2,2));
        else ins(&p,j==4?95:66|((j%3)<<16),dst(0,0),src(2,0),src(10,0));
        ins(&p,1,dst(8,0),src(0,0));ins(&p,65535);
        pair9(&v,&p,(Sf9Key){.sampler={dim+(j==7?8:0)}},NAN);
    }
    v=vertex9(0x101);v.n--;
    ins(&v,1,reg9(3,0)|65536,scalar(1,0));ins(&v,1,dst(5,0),src(2,0)|8192);ins(&v,65535);
    pair9(&v,0,(Sf9Key){0},NAN);
}
static void fixed(void) {
    for (int n=0;n<200;n++) {
        Sf9Key k={0};
        k.pretransformed=rnd(6)==0;
        k.lighting=!k.pretransformed && rnd(2);k.nlights=rnd(9);
        k.specular=rnd(2);k.localviewer=rnd(2);k.normalize=rnd(2);k.colorvertex=rnd(2);
        k.blendw=k.pretransformed?0:rnd(4);k.indexed=k.blendw && rnd(2);
        k.fogv=rnd(4);k.fogt=k.fogv?0:rnd(4);k.rangefog=rnd(2);
        k.alphafunc=1+rnd(8);k.srgbwrite=rnd(2);k.flat=rnd(2);
        k.clips=k.pretransformed?0:rnd(64);k.points=rnd(2);k.sprites=k.points && rnd(2);
        for (int j=0;j<4;j++) k.source[j]=rnd(3);
        for (int j=1;j<4;j++) k.in[j]=(Sf9In){j,0,0,1};
        k.in[4]=(Sf9In){10,0,0,1};k.in[5]=(Sf9In){10,1,0,1};
        int count=1+rnd(8);
        for (int j=0;j<count;j++) {
            k.in[6+j]=(Sf9In){5,j,0,1};
            uint8_t *s=k.stage[j];
            s[0]=2+rnd(25);
            if (j==count-1 && (s[0]==22 || s[0]==23 || s[0]==17)) s[0]=4;
            s[4]=2+rnd(14);
            for (int x=1;x<=7;x++) if (x!=4) s[x]=rnd(7)|(rnd(4)<<4);
            s[8]=j<count-1 && rnd(2)?5:1;s[9]=j;
            s[10]=k.pretransformed?0:rnd(5);s[11]=k.pretransformed?0:rnd(5);
            k.sampler[j]=1;
            if (s[11]>=3 && rnd(2)) k.projected[j]=s[11];
        }
        pair9(0,0,k,NAN);
    }
}
static void results(void) {
    static const struct { int op;float x; } ops[]={
        {2,.25},{3,.5},{4,.125},{5,.25},{6,.5},{7,.75},{8,.25},{9,.5},{10,0},{11,.625},
        {12,.25},{14,.4375},{16,.25},{18,.375},{19,.375},{20,.625},{21,.625},{24,0},{25,1},{26,.25}
    };
    for (int j=0;j<sizeof ops/sizeof *ops;j++) {
        Sf9Key k={.stage={{ops[j].op,3,6,0,2,0,1,0,1}}};
        pair9(0,0,k,ops[j].x);
    }
    pair9(0,0,(Sf9Key){.stage={{2,3,1,0,2,0,1,0,5},{4,5,3,0,2,0,1,0,1}}},.0625);
    Shader v=vertex9(0x300),p=start(1,0x300);
    ins(&p,31,0x80030005,dst(1,0));
    ins(&p,1,dst(8,0),src(1,0));ins(&p,65535);
    Sf9Key k={.ps_major=3};Sf9Info vi,pi;
    free(translate(&v,0,&k,&vi));free(translate(&p,1,&k,&pi));
    for (int j=0;j<16;j++) k.missing[j]=pi.varying[j]&~vi.varying[j];
    assert(k.missing[5]==8);
    char *code=translate(&p,1,&k,&pi);
    assert(!strstr(code,"user(texcoord3)"));free(code);
    pair9(&v,&p,k,0);
    v=vertex9(0x200);
    code=translate(&v,0,&k,&vi);
    assert(strstr(code,"user(color0)") && strstr(code,"user(color1)") &&
        strstr(code,"user(texcoord7)") && strstr(code,"user(fog)"));free(code);
    p=start(1,0x300);
    def(&p,0,0);def(&p,1,INFINITY);def(&p,2,.75);
    ins(&p,4,dst(0,0),src(2,0),src(2,1),src(2,2));
    ins(&p,1,dst(8,0),src(0,0));ins(&p,65535);
    pair9(&v,&p,(Sf9Key){0},.75);
    p=start(1,0x300);
    def(&p,0,.25);def(&p,1,0);ins(&p,48,dst(7,0),3,0,1,0);
    ins(&p,1,dst(0,0),src(2,1));ins(&p,38,scalar(7,0));
    ins(&p,25,src(18,0));ins(&p,39);ins(&p,1,dst(8,0),src(0,0));ins(&p,28);
    ins(&p,30,src(18,0));ins(&p,2,dst(0,0),src(0,0),src(2,0));ins(&p,28);ins(&p,65535);
    pair9(&v,&p,(Sf9Key){0},.75);
    p=start(1,0x103);def(&p,0,.25);def(&p,1,.5);
    ins(&p,1,dst(0,0),src(2,0));
    ins(&p,1,reg9(0,0)|0x70000,src(2,1));
    ins(&p,0x40000001,reg9(0,0)|0x80000,scalar(0,0));
    ins(&p,1,dst(0,0),reg9(0,0)|0xff0000);ins(&p,65535);
    pair9(&v,&p,(Sf9Key){0},.25);
    p=start(1,0x104);def(&p,0,1);
    ins(&p,1,dst(0,0)|0x03000000,src(2,0));
    ins(&p,2,dst(0,0),src(0,0),src(2,0));ins(&p,65535);
    pair9(&v,&p,(Sf9Key){0},8);
}
static void bad(void) {
    Shader p=start(1,0x300);
    char err[160];
    ins(&p,25,src(18,0));ins(&p,28);ins(&p,30,src(18,0));ins(&p,25,src(18,0));ins(&p,28);ins(&p,65535);
    assert(!sm3_msl(p.w,p.n,1,0,0,err) && *err);
    p=start(1,0x300);
    for (int j=0;j<40;j++) ins(&p,40,scalar(14,0));
    ins(&p,65535);
    assert(!sm3_msl(p.w,p.n,1,0,0,err) && *err);
    p=start(1,0x300);ins(&p,1,dst(0,0),src(2,0)|8192);ins(&p,65535);
    assert(!sm3_msl(p.w,p.n,1,0,0,err) && *err);
    Shader v=vertex9(0x300);
    for (int j=0;j<v.n;j++) assert(!sm3_msl(v.w,j,0,0,0,err) && *err);
}
static void fuzz(void) {
    Shader base[4]={vertex9(0x101),vertex9(0x300),start(1,0x103),start(1,0x300)};
    ins(&base[2],66,dst(3,0));ins(&base[2],67,dst(3,1),src(3,0));ins(&base[2],1,dst(0,0),src(3,1));ins(&base[2],65535);
    Shader *p=base+3;
    def(p,0,1);ins(p,38,scalar(7,0));ins(p,4,dst(0,0),src(2,0),src(1,0),src(0,0));ins(p,39);
    ins(p,1,dst(8,0),src(0,0));ins(p,65535);
    for (int j=0;j<100000;j++) {
        int x=rnd(4);
        Shader s=base[x];
        int n=1+rnd(5);
        while (n--) {
            int at=1+rnd(s.n-1);
            switch(rnd(4)) {
            case 0:s.w[at]^=1u<<rnd(32);break;
            case 1:s.w[at]=rnd(65536)|(rnd(65536)<<16);break;
            case 2:s.w[at]=(s.w[at]&0xffff0000)|rnd(97);break;
            default:s.w[at]=s.w[rnd(s.n)];break;
            }
        }
        if (!rnd(8)) s.n=rnd(s.n);
        char err[160];
        char *out=sm3_msl(s.w,s.n,x>=2,0,0,err);
        assert(out || *err);free(out);
    }
}
int main(void) {
    @autoreleasepool {
        dev=MTLCreateSystemDefaultDevice();queue=[dev newCommandQueue];
        arithmetic();legacy();modern();results();fixed();bad();fuzz();
        printf("sm3: %d pairs translated, 100000 mutations, %d pixel checks%s\n",pairs,checks,dev?"":" (no Metal device)");
        if (!dev) return 77;
        assert(checks>=30);
    }
    return 0;
}
