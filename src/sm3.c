// SPDX-License-Identifier: GPL-3.0-only
#include "sm3.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32;
_Static_assert(offsetof(Sf9State,world)==28*16 && offsetof(Sf9State,light)==90*16 &&
    offsetof(Sf9State,stageconstant)==146*16 && offsetof(Sf9State,tween)==154*16,"state layout");
enum {
    NOP,MOV,ADD,SUB,MAD,MUL,RCP,RSQ,DP3,DP4,MIN9,MAX9,SLT,SGE,EXP,LOG,LIT,DST,LRP,FRC,
    M4X4,M4X3,M3X4,M3X3,M3X2,CALL,CALLNZ,LOOP,RET,ENDLOOP,LABEL,DCL,POW9,CRS,SGN,ABS9,NRM,
    SINCOS,REP,ENDREP,IF9,IFC,ELSE9,ENDIF,BREAK9,BREAKC,MOVA,DEFB,DEFI,
    TEXCOORD=64,TEXKILL,TEX,TEXBEM,TEXBEML,TEXREG2AR,TEXREG2GB,TEXM3X2PAD,TEXM3X2TEX,
    TEXM3X3PAD,TEXM3X3TEX,RES,TEXM3X3SPEC,TEXM3X3VSPEC,EXPP,LOGP,CND,DEF,TEXREG2RGB,
    TEXDP3TEX,TEXM3X2DEPTH,TEXDP3,TEXM3X3,TEXDEPTH,CMP,BEM,DP2ADD,DSX,DSY,TEXLDD,SETP,TEXLDL,BREAKP,PHASE=65533
};
typedef struct { u32 t, rel; } Arg;
typedef struct { int op; u32 token; Arg dst, src[4], pred; } Ins;
typedef struct {
    jmp_buf jb;
    char *s, *err;
    size_t len, cap;
    const Sf9Key *k;
    Sf9Info *info;
    Ins *code;
    int n, labels[2048], count, ps, major, minor, dim[20], defs, loops, pts, fog;
    Sf9In link[64];
    int nlink, slot[64], mask[64];
} Gen;
static _Noreturn void fail(Gen *g, const char *msg) {
    if (g->err) snprintf(g->err,160,"%s",msg);
    longjmp(g->jb,1);
}
static void put(Gen *g, const char *fmt, ...) __attribute__((format(printf,2,3)));
static void put(Gen *g, const char *fmt, ...) {
    for (;;) {
        va_list ap;
        va_start(ap,fmt);
        int n=vsnprintf(g->s+g->len,g->cap-g->len,fmt,ap);
        va_end(ap);
        if (n<0 || g->len+n>=4194304) fail(g,"shader too long");
        if (g->len+n<g->cap) { g->len+=n; return; }
        char *p=realloc(g->s,g->cap*=2);
        if (!p) fail(g,"out of memory");
        g->s=p;
    }
}
static int type(u32 t) { return (t>>28&7)|(t>>8&24); }
static int reg(u32 t) { return t&2047; }
static int arity(Gen *g,int op) {
    switch(op) {
    case NOP: case RET: case ENDLOOP: case ENDREP: case ELSE9: case ENDIF: case BREAK9: case PHASE:return 0;
    case CALL: case LABEL: case REP: case IF9: case BREAKP: case TEXKILL: case TEXDEPTH:return 1;
    case TEXCOORD: return g->minor==4?2:1;
    case TEX:return g->major>1?3:g->minor==4?2:1;
    case CALLNZ: case LOOP: case IFC: case BREAKC: case DCL: case DEFB:
    case MOV: case RCP: case RSQ: case EXP: case LOG: case LIT: case FRC: case ABS9: case NRM:
    case MOVA: case EXPP: case LOGP: case DSX: case DSY:return 2;
    case SINCOS:return g->major==3?2:4;
    case MAD: case LRP: case SGN: case CND: case CMP: case DP2ADD:return 4;
    case DEF: case DEFI: case TEXLDD:return 5;
    case TEXM3X3SPEC: case BEM: case SETP: case TEXLDL:return 3;
    default:
        if (op>=TEXBEM && op<=TEXM3X3VSPEC && op!=RES) return 2;
        if (op>=TEXREG2RGB && op<=TEXM3X3) return 2;
        if ((op>=ADD && op<=SGE) || op==DST || (op>=M4X4 && op<=M3X2) || op==POW9 || op==CRS) return 3;
        fail(g,"unknown opcode");
    }
}
static int samples(int op) {
    return (op>=TEX && op<=TEXREG2GB) || op==TEXM3X2TEX || op==TEXM3X3TEX || op==TEXM3X3SPEC ||
        op==TEXM3X3VSPEC || op==TEXREG2RGB || op==TEXDP3TEX || op==TEXLDD || op==TEXLDL;
}
static int unit(Gen *g, Ins *i) {
    int n=reg(g->major<2?i->dst.t:i->src[1].t);
    if (n>=(g->ps?16:4)) fail(g,"bad sampler");
    return n+(g->ps?0:16);
}
static void decode(Gen *g,const u32 *p,u32 words) {
    if (!words || words>65536) fail(g,"bad shader size");
    const u32 *end=p+words;
    u32 v=*p++;
    Sf9Info *f=g->info;
    g->major=f->major=v>>8&255;
    g->minor=f->minor=v&255;
    if ((v>>16)!=65534+g->ps || !g->major || g->major>3 || g->minor>(g->major==1?4:1)) fail(g,"bad shader version");
    g->code=calloc(words<2048?words:2048,sizeof(Ins));
    if (!g->code) fail(g,"out of memory");
    while (p<end) {
        u32 tok=*p++;
        int op=tok&65535;
        if (op==65535) return;
        if (op==65534) {
            int n=tok>>16&32767;
            if (end-p<n) fail(g,"short comment");
            p+=n;
            continue;
        }
        if (g->n>=2048) fail(g,"too many instructions");
        Ins *i=&g->code[g->n++];
        i->token=tok,i->op=op;
        int n=arity(g,op), pred=!!(tok&0x10000000);
        int dst=!(op==CALL || op==CALLNZ || op==LOOP || op==LABEL || op==REP || op==IF9 || op==IFC || op==BREAKC || op==BREAKP);
        int len=g->major==1?n:tok>>24&15;
        if (end-p<len || len<n+pred || (pred && (!dst || !n))) fail(g,"short instruction");
        const u32 *e=p+len;
        for (int j=0;j<n+pred;j++) {
            if (p>=e) fail(g,"short operand");
            Arg *a=dst && !j?&i->dst:pred && j==1?&i->pred:&i->src[j-dst-pred];
            a->t=*p++;
            if (op==DCL || op==DEF || op==DEFI || op==DEFB) continue;
            if (!(a->t>>31)) fail(g,"bad operand");
            if (a->t&8192) {
                if (g->major==1) a->rel=0xb0000000;
                else {
                    if (p>=e) fail(g,"short relative address");
                    a->rel=*p++;
                    if (type(a->rel)!=3 && type(a->rel)!=15) fail(g,"bad address register");
                }
            }
        }
        if (p!=e) fail(g,"instruction length");
        u32 d=i->dst.t;
        int r=reg(d), t=type(d);
        if (op==DCL) {
            u32 a=i->src[0].t;
            int x=reg(a);
            Sf9In in={d&15,d>>16&15,0,1};
            if (x>=16) fail(g,"declaration index");
            if ((type(a)==6 && !g->ps) || (type(a)==1 && g->ps)) {
                int j=g->nlink++;
                if (j>=64 || !(a&0xf0000)) fail(g,"bad varying declaration");
                g->link[j]=in,g->slot[j]=x,g->mask[j]=a>>16&15;
            }
            if (type(a)==10) {
                int s=x+(g->ps?0:16);
                if (s>=20) fail(g,"sampler declaration");
                g->info->dim[(g->ps?0:16)+(s&(g->ps?15:3))]=g->dim[s]=(d>>27&15)==3?3:(d>>27&15)==4?2:1;
            } else if (type(a)==6) {
                if (in.usage==4) g->pts=1;
                if (in.usage==11) g->fog=1;
            } else if (type(a)==1) {
                f->in[x]=in;
                if (f->ninputs<=x) f->ninputs=x+1;
            }
        } else if (op==LABEL) g->labels[reg(i->src[0].t)]=g->n;
        else if (op==DEF || op==DEFI || op==DEFB) g->defs|=1<<(op==DEF?0:op==DEFI?1:2);
        else {
            if (samples(op)) f->samplers|=1u<<unit(g,i);
            if (t==8 && r<4) f->color|=1<<r;
            if (t==9 || op==TEXDEPTH || op==TEXM3X2DEPTH) f->depth=1;
            if (t==4 && r==2) g->pts=1;
            if (t==4 && r==1) g->fog=1;
            if (op==LOOP || op==REP) g->loops=1;
        }
    }
    fail(g,"missing END");
}
static const char xyzw[]="xyzw";
static void suffix(Gen *g,int m) {
    if (!m) fail(g,"empty mask");
    put(g,".");
    for (int j=0;j<4;j++) if (m>>j&1) put(g,"%c",xyzw[j]);
}
static void operand(Gen *g,Arg a,int offset,int write) {
    int t=type(a.t), r=reg(a.t)+offset, n=1;
    const char *name=0;
    if (write && !(t==0 || t==3 || t==4 || t==5 || t==6 || t==8 || t==9 || t==16 || t==19))
        fail(g,"invalid destination");
    switch(t) {
    case 0: case 16:name="r";n=32;break;
    case 1:name="v";n=16;break;
    case 2: case 11: case 12: case 13:name=g->defs&1?"C":"cb.c";n=256;if (t!=2) r=255;break;
    case 3:if (!g->ps) { put(g,"addr");return; } name="t";n=8;break;
    case 4:name="ras";n=3;break;
    case 5:name="col";n=2;break;
    case 6:name="o";n=16;break;
    case 7:put(g,"float4(");name=g->defs&2?"I":"cb.i";n=16;break;
    case 8:name="oc";n=4;break;
    case 9:put(g,"dep");return;
    case 14:put(g,"float4(");name=g->defs&4?"B":"cb.b";n=16;break;
    case 15:put(g,"float4(al)");return;
    case 17:if (!g->ps) fail(g,"pixel input in vertex shader");put(g,"%s",r?"face9":"pos9");return;
    case 19:put(g,"pr");return;
    default:fail(g,"invalid register");
    }
    int lookup=name[0]>='A' && name[0]<='Z';
    if (lookup) put(g,"read%s(cb,",name);
    else put(g,"%s[",name);
    if (a.rel) {
        if (type(a.rel)==15) put(g,"clamp(%d+al,0,%d)",r,n-1);
        else put(g,"clamp(%d+int(clamp(addr.%c,-4096.0f,4096.0f)),0,%d)",r,xyzw[a.rel>>16&3],n-1);
    } else put(g,"%d",r<n?r:n-1);
    put(g,"%c",lookup?')':']');
    if (t==7 || t==14) put(g,")");
}
static void source(Gen *g,Arg a,int off,const char *s) {
    static const char *mod[]={"u","-u","u-0.5f","0.5f-u","u*2.0f-1.0f","1.0f-u*2.0f","1.0f-u",
        "u*2.0f","u*(-2.0f)","u/u.z","u/u.w","abs(u)","-abs(u)","select(float4(0),float4(1),u==0.0f)"};
    int m=a.t>>24&15;
    if (m>13) fail(g,"bad modifier");
    put(g,"float4 %s;{float4 u=",s);
    operand(g,a,off,0);
    put(g,".%c%c%c%c;%s=",xyzw[a.t>>16&3],xyzw[a.t>>18&3],xyzw[a.t>>20&3],xyzw[a.t>>22&3],s);
    put(g,"%s;}\n",mod[m]);
}
static void store(Gen *g,Ins *i) {
    int m=i->dst.t>>16&15, shift=i->dst.t>>24&15;
    if (shift) put(g,"z*=%d.0f/%d.0f;",shift<8?1<<shift:1,shift<8?1:1<<(16-shift));
    if (i->dst.t&0x100000) put(g,"z=saturate(z);");
    if (g->ps && g->major==1) put(g,"z=clamp(z,-8.0f,8.0f);");
    if (!g->ps && type(i->dst.t)==3) put(g,"z=%s(z);",g->major==1?"floor":"rint");
    if (i->pred.t) {
        put(g,"z=select(");operand(g,i->dst,0,0);put(g,",z,pred!=0.0f);");
    }
    operand(g,i->dst,0,1);suffix(g,m);put(g,"=z");suffix(g,m);put(g,";\n");
}
static int dimension(Gen *g,int s) {
    int n=g->k->sampler[s]&7;
    return n>=1 && n<=3?n:g->dim[s]?g->dim[s]:1;
}
static void sample(Gen *g,int s,int op,int flags) {
    int dim=dimension(g,s), cmp=g->k->sampler[s]&8;
    if (cmp && dim==2) fail(g,"volume depth comparison");
    if (flags&1) put(g,"q/=q.w;");
    put(g,"float4 z=float4(tx%d.sample%s(sm%d,q.%s",s,cmp?"_compare":"",s,dim==1?"xy":"xyz");
    if (cmp) put(g,",q.%c",dim==1?'z':'w');
    if (op==TEXLDL) put(g,",level(q.w)");
    else if (op==TEXLDD) put(g,",gradient%s(c.%s,d.%s)",dim==1?"2d":dim==2?"3d":"cube",dim==1?"xy":"xyz",dim==1?"xy":"xyz");
    else if (!g->ps) put(g,",level(0.0f)");
    else if (flags&2) put(g,",bias(q.w)");
    put(g,"));\n");
}
static void project(Gen *g,int s) {
    int n=g->k->projected[s]&7;
    if (n>=2 && n<=4) put(g,"q/=q.%c;",xyzw[n-1]);
}
static void texture9(Gen *g,Ins *i) {
    int op=i->op, r=reg(i->dst.t), s=unit(g,i);
    if (g->major>=2) {
        if (!samples(op) || (op!=TEX && op!=TEXLDD && op!=TEXLDL)) fail(g,"legacy texture instruction");
        put(g,"float4 q=a;");
        sample(g,s,op,i->token>>16&3);
        u32 a=i->src[1].t;
        put(g,"z=z.%c%c%c%c;",xyzw[a>>16&3],xyzw[a>>18&3],xyzw[a>>20&3],xyzw[a>>22&3]);
        return;
    }
    if (r>=8 || !g->ps || op==TEXLDD || op==TEXLDL) fail(g,"legacy texture register");
    if (g->minor==4) put(g,"float4 q=a;");
    else {
        put(g,"float4 q=tc[%d];",r);
        project(g,r);
    }
    switch(op) {
    case TEXBEM: case TEXBEML: case BEM:
        if (op==BEM) put(g,"q=a;float4 du=b;");
        else put(g,"float4 du=a;");
        put(g,"q.xy+=float2(dot(st[%d].xy,du.xy),dot(st[%d].zw,du.xy));",12+r,12+r);
        break;
    case TEXREG2AR:put(g,"q=float4(a.wx,0,1);");break;
    case TEXREG2GB:put(g,"q=float4(a.yz,0,1);");break;
    case TEXREG2RGB:put(g,"q.xyz=a.xyz;");break;
    case TEXDP3:put(g,"q=float4(dot(q.xyz,a.xyz));");break;
    case TEXDP3TEX:put(g,"q=float4(dot(q.xyz,a.xyz),0,0,1);");break;
    case TEXM3X2PAD: case TEXM3X3PAD:
        put(g,"pads[min(np,1)]=dot(q.xyz,a.xyz);eye9[min(np,1)]=q.w;np=min(np+1,2);");break;
    case TEXM3X2DEPTH: case TEXM3X2TEX:
        put(g,"q=float4(pads.x,dot(q.xyz,a.xyz),0,1);np=0;");break;
    case TEXM3X3: case TEXM3X3TEX: case TEXM3X3SPEC: case TEXM3X3VSPEC:
        put(g,"eye9.z=q.w;q=float4(pads,dot(q.xyz,a.xyz),1);np=0;");
        if (op==TEXM3X3SPEC || op==TEXM3X3VSPEC) put(g,"q.xyz=reflect(-%s,normalize(q.xyz));",op==TEXM3X3SPEC?"b.xyz":"eye9");
        break;
    case TEXCOORD:if (g->minor!=4) put(g,"q=float4(saturate(q.xyz),1);");break;
    }
    if (samples(op)) sample(g,s,op,0);
    else put(g,"float4 z=q;");
    if (op==TEXBEML) put(g,"z*=saturate(a.z*st[%d].x+st[%d].y);",20+r,20+r);
}
static const char *comparison(Gen *g,u32 t) {
    static const char *ops[]={"",">","==",">=","<","!=","<="};
    int c=t>>16&7;
    if (!c || c==7) fail(g,"comparison");
    return ops[c];
}
static void compute(Gen *g,Ins *i) {
    static const char *expr[]={
        [MOV]="a",[ADD]="a+b",[SUB]="a-b",[MAD]="mul9(a,b)+c",[MUL]="mul9(a,b)",
        [RCP]="float4(a.x==0.0f?3.4028234e38f:1.0f/a.x)",[RSQ]="float4(a.x==0.0f?3.4028234e38f:rsqrt(abs(a.x)))",
        [DP3]="float4(sum9(mul9(a,b).xyz))",[DP4]="float4(sum9(mul9(a,b)))",[MIN9]="min(a,b)",[MAX9]="max(a,b)",
        [SLT]="select(float4(0),float4(1),a<b)",[SGE]="select(float4(0),float4(1),a>=b)",
        [EXP]="float4(exp2(a.x))",[LOG]="float4(log9(a.x))",[LIT]="float4(1,max(a.x,0.0f),a.x>0.0f?pow(max(a.y,0.0f),clamp(a.w,-128.0f,128.0f)):0.0f,1)",
        [DST]="float4(1,mul9(a,b).y,a.z,b.w)",[LRP]="mul9(a,b)+mul9(1.0f-a,c)",[FRC]="fract(a)",
        [POW9]="float4(pow(abs(a.x),b.x))",[CRS]="float4(cross(a.xyz,b.xyz),1)",[SGN]="sign(a)",[ABS9]="abs(a)",
        [NRM]="mul9(a,float4(rsqrt(dot(a.xyz,a.xyz))))",[SINCOS]="float4(cos(a.x),sin(a.x),0,0)",[MOVA]="a",
        [EXPP]="float4(exp2(floor(a.x)),fract(a.x),exp2(a.x),1)",[LOGP]="float4(floor(log9(a.x)),abs(a.x)/exp2(floor(log9(a.x))),log9(a.x),1)",
        [CND]="select(c,b,a>0.5f)",[CMP]="select(c,b,a>=0.0f)",[DP2ADD]="float4(dot(mul9(a,b).xy,float2(1))+c.x)",
        [DSX]="dfdx(a)",[DSY]="dfdy(a)"
    };
    int op=i->op;
    if (op>=M4X4 && op<=M3X2) {
        int rows=op==M4X4 || op==M3X4?4:op==M3X2?2:3;
        put(g,"float4 z=float4(0);");
        for (int j=0;j<rows;j++) {
            put(g,"{");source(g,i->src[1],j,"row9");
            put(g,"z.%c=sum9(mul9(a,row9)%s);}",xyzw[j],op>=M3X4?".xyz":"");
        }
    } else if (op==SETP) put(g,"float4 z=select(float4(0),float4(1),a%s b);",comparison(g,i->token));
    else if (op==CND && g->minor<4) put(g,"float4 z=a.w>0.5f?b:c;");
    else if (op==EXPP && g->major>1) put(g,"float4 z=float4(exp2(a.x));");
    else if (op==LOGP && g->major>1) put(g,"float4 z=float4(log9(a.x));");
    else if (op<sizeof expr/sizeof *expr && expr[op]) put(g,"float4 z=%s;",expr[op]);
    else texture9(g,i);
}
static void args(Gen *g,Ins *i,int dst) {
    static const char *names[]={"a","b","c","d"};
    if (i->pred.t) source(g,i->pred,0,"pred");
    for (int j=0;j<arity(g,i->op)-dst;j++) {
        if ((!j && (i->op==CALL || i->op==CALLNZ || i->op==LOOP)) ||
            (j==1 && g->major>1 && samples(i->op))) continue;
        source(g,i->src[j],0,names[j]);
    }
}
static void body(Gen *g,int pc,int level) {
    int stack[32], sp=0, loops=0;
    if (level>4) fail(g,"call depth");
    put(g,"{bool done%d=false;do{\n",level);
    for (;pc<g->n;pc++) {
        Ins *i=&g->code[pc];
        int op=i->op;
        if (++g->count>8192) fail(g,"call expansion");
        if (op==LABEL) break;
        if (op==NOP || op==PHASE || op==DCL || op==DEF || op==DEFI || op==DEFB) continue;
        if (op==RET) {
            put(g,"done%d=true;break;\n",level);
            if (!sp) break;
            continue;
        }
        if (op==ELSE9) {
            if (!sp || stack[sp-1]!=IF9) fail(g,"unexpected else");
            stack[sp-1]=ELSE9;
            put(g,"}else{\n");
            continue;
        }
        if (op==ENDIF || op==ENDREP || op==ENDLOOP) {
            if (!sp) fail(g,"unmatched block");
            int start=stack[--sp];
            if (op==ENDIF && (start==IF9 || start==ELSE9)) put(g,"}}\n");
            else if ((op==ENDLOOP && start==LOOP) || (op==ENDREP && start==REP)) {
                loops--;
                put(g,"}al=save9;if(done%d)break;}\n",level);
            } else fail(g,"block mismatch");
            continue;
        }
        put(g,"{");
        if (op==LOOP || op==REP || op==IF9 || op==IFC) {
            if (sp>=32) fail(g,"nesting");
            args(g,i,0);
            if (op==IF9 || op==IFC) {
                stack[sp++]=IF9;
                put(g,"if(a.x%s%s){\n",op==IF9?"!=":comparison(g,i->token),op==IF9?"0.0f":"b.x");
            } else {
                stack[sp++]=op,loops++;
                put(g,"int save9=al;for(int j9=0;j9<int(clamp(%s.x,0.0f,255.0f)) && fuel>0;j9++){--fuel;",op==REP?"a":"b");
                if (op==LOOP) put(g,"al=int(clamp(b.y+float(j9)*b.z,-65536.0f,65536.0f));");
            }
            continue;
        }
        if (op==BREAK9 || op==BREAKC || op==BREAKP) {
            if (!loops) fail(g,"break outside loop");
            args(g,i,0);
            if (op==BREAKC) put(g,"if(a.x%s b.x)",comparison(g,i->token));
            if (op==BREAKP) put(g,"if(a.x!=0.0f)");
            put(g,"break;");
        } else if (op==CALL || op==CALLNZ) {
            int target=g->labels[reg(i->src[0].t)];
            if (!target) fail(g,"missing label");
            args(g,i,0);
            if (op==CALLNZ) put(g,"if(b.x!=0.0f)");
            body(g,target,level+1);
        } else if (op==TEXKILL || op==TEXDEPTH) {
            if (!g->ps) fail(g,"pixel instruction");
            args(g,i,1);
            put(g,"float4 q=");operand(g,i->dst,0,0);put(g,";");
            if (i->pred.t) put(g,"if(pred.x!=0.0f)");
            if (op==TEXKILL) put(g,"if(any(q.xyz<0.0f))discard_fragment();");
            else put(g,"dep=float4(q.y==0.0f?1.0f:q.x/q.y);");
        } else {
            args(g,i,1);
            compute(g,i);
            if (g->major==1 && pc+1<g->n && (i[1].token&0x40000000)) {
                Ins *j=&g->code[++pc];
                if (!j->dst.t || j->op>=65533 || arity(g,j->op)<2 || j->op==DCL || j->op==DEF || j->op==DEFI || j->op==DEFB)
                    fail(g,"invalid coissue");
                put(g,"{");args(g,j,1);compute(g,j);store(g,j);put(g,"}");
            }
            if (op==TEXM3X2DEPTH) put(g,"dep=float4(q.y==0.0f?1.0f:q.x/q.y);");
            else if (op!=TEXM3X2PAD && op!=TEXM3X3PAD) store(g,i);
        }
        put(g,"}\n");
    }
    if (sp) fail(g,"unterminated block");
    put(g,"}while(false);}\n");
}
static void constants(Gen *g) {
    static const int op[]={DEF,DEFI,DEFB};
    static const char *type[]={"float4","int4","uint"};
    for (int x=0;x<3;x++) if (g->defs>>x&1) {
        int seen[256]={0};
        put(g,"inline %s read%c(constant CB& cb,int n){switch(n){\n",type[x],"CIB"[x]);
        for (int j=g->n-1;j>=0;j--) {
            Ins *i=&g->code[j];
            if (i->op!=op[x]) continue;
            int r=reg(i->dst.t);
            if (r>=(x?16:256)) fail(g,"constant definition index");
            if (seen[r]++) continue;
            if (x==2) put(g,"case %d:return %du;\n",r,!!i->src[0].t);
            else put(g,"case %d:return as_type<%s>(uint4(%uu,%uu,%uu,%uu));\n",r,type[x],
                i->src[0].t,i->src[1].t,i->src[2].t,i->src[3].t);
        }
        put(g,"default:return cb.%c[n];}}\n","cib"[x]);
    }
}
static int attribute(Gen *g,int u,int x) {
    for (int j=0;j<16;j++) {
        Sf9In a=g->k->in[j];
        if (a.present && a.usage==u && a.index==x) return j;
    }
    return -1;
}
static void input(Gen *g,int u,int x) {
    int j=attribute(g,u,x);
    if (j<0) put(g,"float4(0,0,0,1)");
    else put(g,"float4(in9.v%d)",j);
}
static const char *semantic(Sf9In a,char name[32]) {
    static const char *names[]={"position","blendweight","blendindices","normal","psize","texcoord","tangent","binormal",
        "tessfactor","positiont","color","fog","depth","sample","usage14","usage15"};
    if (a.usage==11 && !a.index) return "fog";
    snprintf(name,32,"%s%d",names[a.usage],a.index);
    return name;
}
static void varyings(Gen *g,int decl) {
    const Sf9Key *k=g->k;
    int old=g->major<3 || (!g->ps && k->ps_major<3);
    uint16_t seen[16]={0};
    for (int j=0;j<11+g->nlink;j++) {
        int slot=j<11?0:g->slot[j-11];
        Sf9In a;
        if (j<11) {
            if (!old && !(g->ps && k->fogv && j==10 && !(k->missing[11]&1))) continue;
            a=(Sf9In){j<2?10:j<10?5:11,j<2?j:j<10?j-2:0,0,1};
        } else {
            if (g->major!=3) continue;
            a=g->link[j-11];
            if (!a.present || a.usage==0 || a.usage==4) continue;
        }
        g->info->varying[a.usage]|=1<<a.index;
        if (g->ps && j>=11 && (k->missing[a.usage]>>a.index&1)) continue;
        char buf[32];
        const char *name=semantic(a,buf);
        int first=!(seen[a.usage]>>a.index&1);
        seen[a.usage]|=1<<a.index;
        if (decl) {
            if (first) put(g,"float4 u%s [[user(%s)%s]];\n",name,name,g->ps && k->flat && a.usage==10?", flat":"");
        } else if (g->ps) {
            if (j<2) put(g,"v[%d]=in9.u%s;",j,name);
            else if (j<10) put(g,"tc[%d]=in9.u%s;",j-2,name);
            else if (j==10) put(g,"fog9=in9.ufog.x;");
            else {
                int m=g->mask[j-11];
                put(g,"v[%d]",slot);suffix(g,m);put(g,"=in9.u%s",name);suffix(g,m);put(g,";");
                if (a.usage==11) put(g,"fog9=in9.u%s.x;",name);
                if (a.usage==5 && k->sprites) put(g,"v[%d]=float4(pt,0,1);",slot);
            }
        } else if (j<2) put(g,g->major==3?"res.u%s=col[%d];":"res.u%s=saturate(col[%d]);",name,j); // before they are interpolated
        else if (j<10) put(g,"res.u%s=tc[%d];",name,j-2);
        else if (j==10) put(g,"res.ufog=float4(fog9);");
        else {
            int m=g->mask[j-11];
            put(g,"res.u%s",name);suffix(g,m);put(g,"=o[%d]",slot);suffix(g,m);put(g,";");
        }
    }
}
static void fog(Gen *g,int mode,const char *dist) {
    put(g,"{float dist9=%s;",dist);
    if (mode==3) put(g,"fog9=saturate((st[7].y-dist9)/(st[7].y-st[7].x));");
    else if (mode==1) put(g,"fog9=exp(-dist9*st[7].z);");
    else put(g,"float f9=dist9*st[7].z;fog9=exp(-f9*f9);");
    put(g,"}\n");
}
static void lighting(Gen *g) {
    const Sf9Key *k=g->k;
    for (int j=0;j<4;j++) {
        int src=k->source[j], mat=j==1?2:j==2?1:j;
        put(g,"float4 m%d=",j);
        if (k->colorvertex && (src==1 || src==2) && attribute(g,10,src-1)>=0) input(g,10,src-1);
        else put(g,"st[%d]",85+mat);
        put(g,";\n");
    }
    put(g,"float3 diff=float3(0),amb=st[84].xyz,spec=float3(0),V=%s;\n",
        k->localviewer?"normalize(-eye.xyz)":"float3(0,0,-1)");
    if (k->nlights) put(g,
        "for(int l=0;l<%d;l++){int h=90+l*7;float4 p=st[h+5],at=st[h+6];"
        "float3 dir=normalize((view9*float4(st[h+4].xyz,0)).xyz);"
        "float3 D=(view9*float4(st[h+3].xyz,1)).xyz-eye.xyz;float d9=length(D);"
        "float3 L=-dir;float att=1.0f;if(at.w!=3.0f){L=D/max(d9,1e-20f);"
        "att=d9>p.x?0.0f:1.0f/dot(at.xyz,float3(1,d9,d9*d9));"
        "if(at.w==2.0f){float rho=dot(-L,dir),lo=cos(p.w*0.5f),hi=cos(p.z*0.5f);"
        "att*=rho>=hi?1.0f:rho<=lo?0.0f:pow((rho-lo)/(hi-lo),p.y);}}"
        "float nd=max(dot(N,L),0.0f);amb+=att*st[h+2].xyz;diff+=att*nd*st[h].xyz;"
        "if(nd>0.0f && st[89].x>0.0f)spec+=att*st[h+1].xyz*pow(max(0.0f,dot(N,normalize(L+V))),st[89].x);}\n",
        k->nlights>8?8:k->nlights);
    put(g,"col[0]=saturate(float4(m3.xyz+amb*m2.xyz+diff*m0.xyz,m0.w));");
    if (k->specular) put(g,"col[1]=saturate(float4(spec*m1.xyz,0));");
}
static void fixedvs(Gen *g) {
    const Sf9Key *k=g->k;
    put(g,"float4 P=");input(g,k->pretransformed?9:0,0);
    put(g,";float4x4 view9=mat9(st+44);float3 N=");
    input(g,3,0);put(g,".xyz;float4 eye=P;\n");
    if (k->pretransformed) put(g,"world9=P;ras[0]=float4(P.xy*st[0].xy+st[0].zw,P.z,1)/(P.w==0?1.0f:P.w);");
    else {
        int n=k->blendw<=3?k->blendw:0;
        if (k->blendw==255) {
            put(g,"P=mix(P,");input(g,0,1);put(g,",st[154].x);N=mix(N,");input(g,3,1);put(g,".xyz,st[154].x);");
        }
        put(g,"float4 weights=");input(g,1,0);put(g,";float4 idx=");
        int ix=attribute(g,2,0);
        input(g,2,0);
        if (ix>=0 && k->in[ix].type==1) put(g,".zyxw*255.0f");
        put(g,";float rem=1.0f;float4x4 W=float4x4(0.0f);float3 blended=float3(0);\n");
        for (int j=0;j<=n;j++) {
            put(g,"{int ix=");
            if (k->indexed && k->blendw!=255) put(g,"clamp(int(clamp(idx[%d],0.0f,3.0f)),0,3)",j);
            else put(g,"%d",j);
            put(g,";float w9=%s;float4x4 M=mat9(st+28+ix*4);W+=M*w9;rem-=w9;"
                "float4x4 X=view9*M;float3 x9=X[0].xyz,y9=X[1].xyz,z9=X[2].xyz;"
                "float3x3 cof=float3x3(cross(y9,z9),cross(z9,x9),cross(x9,y9));"
                "if(w9!=0.0f)blended+=w9*((cof*N)/dot(x9,cof[0]));}\n",
                j==n?"rem":j==0?"weights.x":j==1?"weights.y":"weights.z");
        }
        put(g,"world9=W*float4(P.xyz,1);eye=view9*world9;ras[0]=mat9(st+48)*eye;N=blended;\n");
        if (k->normalize) put(g,"N=normalize(N);");
    }
    if (k->lighting && !k->pretransformed) lighting(g);
    else for (int j=0;j<2;j++) if (attribute(g,10,j)>=0) {
        put(g,"col[%d]=",j);input(g,10,j);put(g,";");
    }
    if (k->fogv) {
        if (k->pretransformed) put(g,"fog9=col[1].w;");
        else fog(g,k->fogv,k->rangefog?"length(eye.xyz)":"abs(eye.z)");
    }
    if (attribute(g,4,0)>=0) { put(g,"size9=");input(g,4,0);put(g,".x;"); }
    if (k->points && !k->pretransformed) put(g,"if(st[10].w>0.0f){float ed=length(eye.xyz);size9*=st[10].w*rsqrt(dot(st[10].xyz,float3(1,ed,ed*ed)));}");
    for (int j=0;j<8;j++) {
        const uint8_t *s=k->stage[j];
        put(g,"{float4 q=");
        switch(s[10]) {
        case 1:put(g,"float4(N,1)");break;
        case 2:put(g,"float4(eye.xyz,1)");break;
        case 3: case 4:put(g,"float4(reflect(normalize(eye.xyz),N),1)");break;
        default:input(g,5,s[9]);break;
        }
        if (s[10]==4) put(g,";q=float4(0.5f+float2(0.5f,-0.5f)*q.xy/length(q.xyz+float3(0,0,1)),0,1)");
        int n=s[11]&7;
        if (n && n<=4 && !k->pretransformed) {
            put(g,";q=mat9(st+%d)*q",52+4*j);
            for (int x=n;x<4;x++) put(g,";q[%d]=%d.0f",x,x==3);
        }
        put(g,";tc[%d]=q;}\n",j);
    }
}
static void combine(Gen *g,const uint8_t *s,int alpha,int j) {
    static const char *expr[]={
        "cur","cur","a","b","a*b","2.0f*a*b","4.0f*a*b","a+b","a+b-0.5f","2.0f*(a+b-0.5f)",
        "a-b","a+b-a*b","mix(b,a,v[0].w)","mix(b,a,tex9.w)","mix(b,a,st[11].w)","a+b*(1.0f-tex9.w)",
        "mix(b,a,cur.w)","a*b","a+b*a.w","a*b+a.w","a+b*(1.0f-a.w)","(1.0f-a)*b+a.w",
        "cur","cur","float4(dot(a.xyz*2.0f-1.0f,b.xyz*2.0f-1.0f))","a*b+c","mix(b,a,c)"
    };
    static const char *arg[]={"v[0]","cur","tex9","st[11]","v[1]","tmp9"};
    int op=s[0];
    if (op>26) fail(g,"texture operation");
    put(g,"{");
    for (int x=0;x<3;x++) {
        int a=s[x+1]&15;
        put(g,"float4 %c=%s",'a'+x,s[x+1]&16?"1.0f-":"");
        if (a==6) put(g,"st[%d]",146+j);
        else put(g,"%s",a<6?arg[a]:"float4(0)");
        put(g,"%s;",s[x+1]&32?".wwww":"");
    }
    put(g,"float4 val=%s;next9.%s=saturate(val.%s);}",expr[op],alpha?"w":"xyz",alpha?"w":"xyz");
}
static void fixedps(Gen *g) {
    const Sf9Key *k=g->k;
    put(g,"float4 cur=v[0],tmp9=float4(0);float2 shift9=float2(0);float lum9=1.0f;float4 pre9=float4(1);\n");
    for (int j=0;j<8 && k->stage[j][0]>1;j++) {
        const uint8_t *s=k->stage[j];
        put(g,"{float4 q=tc[%d];",j);
        project(g,j);
        put(g,"q.xy+=shift9;shift9=float2(0);");
        if (g->info->samplers>>j&1) sample(g,j,TEX,0);
        else put(g,"float4 z=float4(1);");
        put(g,"float4 tex9=z*lum9*pre9,next9=cur;lum9=1.0f;pre9=float4(1);");
        if (s[0]==17) put(g,"pre9=tex9;");
        else if (s[0]==22 || s[0]==23) {
            put(g,"shift9=float2(dot(st[%d].xy,z.xy),dot(st[%d].zw,z.xy));",12+j,12+j);
            if (s[0]==23) put(g,"lum9=saturate(st[%d].x*z.z+st[%d].y);",20+j,20+j);
        } else {
            combine(g,s,0,j);
            if (s[4]>1) combine(g,s+4,1,j);
            else if (s[0]==24) put(g,"next9.w=next9.x;");
            put(g,"%s=next9;",(s[8]&15)==5?"tmp9":"cur");
        }
        put(g,"}\n");
    }
    if (k->specular) put(g,"cur.xyz=saturate(cur.xyz+v[1].xyz);");
    put(g,"oc[0]=cur;\n");
}
#define SM3_HELPERS_DEF                                                                                                 \
    Q "float4 mul9(float4 a,float4 b){return select(a*b,float4(0),(a==0.0f)|(b==0.0f));}\n"                             \
    Q "float sum9(float3 a){return a.x+a.y+a.z;}\n"                                                                     \
    Q "float sum9(float4 a){return a.x+a.y+a.z+a.w;}\n"                                                                 \
    Q "float log9(float a){return a==0.0f?-3.4028234e38f:log2(abs(a));}\n"                                              \
    Q "float4x4 mat9(constant float4 *p){return float4x4(p[0],p[1],p[2],p[3]);}\n"
#define Q "inline "
static const char sm3_prelude_inline[] = SM3_HELPERS_DEF;
#undef Q
#define Q ""
static const char sm3_prelude_lib[] = SM3_HELPERS_DEF;
#undef Q
static const char sm3_prelude_decl[] =
    "float4 mul9(float4 a,float4 b);\n"
    "float sum9(float3 a);\n"
    "float sum9(float4 a);\n"
    "float log9(float a);\n"
    "float4x4 mat9(constant float4 *p);\n";

const char *sm3_prelude_source(void) { return sm3_prelude_lib; }

static void header(Gen *g, int dyn) {
    const Sf9Key *k=g->k;
    int attrs=0;
    put(g,"#include <metal_stdlib>\nusing namespace metal;\n"
        "struct CB{float4 c[256];int4 i[16];uint b[16];};\n%s",
        dyn ? sm3_prelude_decl : sm3_prelude_inline);
    constants(g);
    put(g,"struct Link9{float4 p [[position]];\n");
    varyings(g,1);
    if (!g->ps) {
        if (k->points) put(g,"float size9 [[point_size]];\n");
        if (k->clips&63) put(g,"float clip9 [[clip_distance]][%d];\n",__builtin_popcount(k->clips&63));
        put(g,"};\nstruct Input9{\n");
        for (int j=0;j<16;j++) if (k->in[j].present) {
            put(g,"%s4 v%d [[attribute(%d)]];\n",k->in[j].type==2?"uint":k->in[j].type==3?"int":"float",j,j);
            attrs++;
        }
        put(g,"};\nvertex Link9 main0(%s",attrs?"Input9 in9 [[stage_in]],":"");
    } else {
        put(g,"};\nstruct Result9{\n");
        for (int j=0;j<4;j++) if (k->targets & g->info->color & (1<<j)) put(g,"float4 c%d [[color(%d)]];\n",j,j);
        if (g->info->depth) put(g,"float depth9 [[depth(any)]];\n");
        put(g,"};\nfragment %s main0(Link9 in9 [[stage_in]],bool front9 [[front_facing]],%s",
            (k->targets&g->info->color) || g->info->depth?"Result9":"void",k->sprites?"float2 pt [[point_coord]],":"");
    }
    put(g,"constant CB& cb [[buffer(0)]],constant float4 *st [[buffer(1)]]");
    for (int j=0;j<20;j++) if (g->info->samplers>>j&1) {
        int n=dimension(g,j);
        put(g,",\n%s%s<float> tx%d [[texture(%d)]],sampler sm%d [[sampler(%d)]]",
            k->sampler[j]&8?"depth":"texture",n==3?"cube":n==2?"3d":"2d",j,j,j,j&15);
    }
    put(g,"){\nfloat4 r[32]={},v[16]={},o[16]={},t[8]={},tc[8]={},oc[4]={},ras[3]={},col[2]={float4(1),float4(0)};"
        "float4 addr=float4(0),pr=float4(0),dep=float4(0),world9=float4(0);float fog9=1.0f,size9=st[9].y;"
        "int al=0,np=0;float2 pads=float2(0);float3 eye9=float3(0);\n");
    if (g->loops) put(g,"int fuel=65536;\n");
    if (g->ps) {
        put(g,"float4 pos9=float4(floor(in9.p.xy),in9.p.zw),face9=float4(front9?1.0f:-1.0f);\n");
        varyings(g,0);
        if (k->sprites) put(g,"for(int j=0;j<8;j++)tc[j]=float4(pt,0,1);");
        put(g,"for(int j=0;j<8;j++)t[j]=tc[j];\n");
    } else if (g->major) {
        for (int j=0;j<16;j++) {
            Sf9In a=g->info->in[j];
            put(g,"v[%d]=",j);
            if (a.present) input(g,a.usage,a.index);
            else if (k->in[j].present) put(g,"float4(in9.v%d)",j);
            else put(g,"float4(0,0,0,1)");
            put(g,";\n");
        }
    }
}
static void vertex(Gen *g) {
    const Sf9Key *k=g->k;
    if (g->major==3) {
        for (int j=0;j<g->nlink;j++) {
            int u=g->link[j].usage, slot=g->slot[j];
            if (!u && !g->link[j].index) put(g,"ras[0]=o[%d];",slot);
            if (u==4) put(g,"size9=o[%d].%c;",slot,xyzw[__builtin_ctz(g->mask[j])]);
            if (u==11) put(g,"fog9=o[%d].%c;",slot,xyzw[__builtin_ctz(g->mask[j])]);
        }
    } else if (g->major) {
        put(g,"for(int j=0;j<8;j++)tc[j]=o[j];");
        if (g->pts) put(g,"size9=ras[2].x;");
        if (g->fog) put(g,"fog9=ras[1].x;");
    }
    put(g,"Link9 res={};res.p=ras[0];");
    if (!k->pretransformed) put(g,"res.p.xy+=st[0].xy*res.p.w;");
    else if (g->major) put(g,"res.p=float4(res.p.xy*st[0].xy+st[0].zw,res.p.z,1)/(res.p.w==0?1.0f:res.p.w);"); // the runtime's own shader passes such vertices through
    if (k->points) put(g,"res.size9=clamp(size9,st[9].z,st[9].w);");
    for (int j=0,x=0;j<6;j++) if (k->clips>>j&1)
        put(g,"res.clip9[%d]=dot(%s,st[%d]);",x++,g->major?"ras[0]":"world9",1+j);
    varyings(g,0);
    put(g,"return res;\n}\n");
}
static void pixel(Gen *g) {
    const Sf9Key *k=g->k;
    static const char *cmp[]={"","","<","==","<=",">","!=",">="};
    if (g->major==1) put(g,"oc[0]=r[0];");
    if (k->alphafunc==1) put(g,"discard_fragment();");
    if (k->alphafunc>=2 && k->alphafunc<8) put(g,"if(!(oc[0].w%s st[9].x))discard_fragment();",cmp[k->alphafunc]);
    if (k->fogt) fog(g,k->fogt,k->wfog?"1.0f/in9.p.w":"in9.p.z");
    if (k->fogt || k->fogv) put(g,"oc[0].xyz=mix(st[8].xyz,oc[0].xyz,saturate(fog9));");
    if ((k->targets&g->info->color) || g->info->depth) {
        put(g,"Result9 res={};");
        for (int j=0;j<4;j++) if (k->targets&g->info->color&(1<<j)) {
            put(g,"res.c%d=oc[%d];",j,j); // an sRGB target encodes on write; encoding here too would double it
        }
        if (g->info->depth) put(g,"res.depth9=dep.x;");
        put(g,"return res;");
    }
    put(g,"\n}\n");
}
char *sm3_msl_dyn(const u32 *tokens,u32 words,int pixel9,const Sf9Key *k,Sf9Info *info,char err[160],int dyn) {
    static const Sf9Key empty={.ps_major=3};
    Sf9Info local={0};
    Gen *g=calloc(1,sizeof *g);
    if (!g) { if (err) strcpy(err,"out of memory");return 0; }
    if (err) *err=0;
    if (setjmp(g->jb)) {
        free(g->code);free(g->s);free(g);
        return 0;
    }
    g->k=k?k:&empty,g->err=err,g->info=info?info:&local;
    *g->info=(Sf9Info){.pixel=!!pixel9};
    g->ps=!!pixel9;
    if (tokens) decode(g,tokens,words);
    if (g->ps && g->major<2) g->info->color=1;
    if (!tokens && g->ps)
        for (int j=0;j<8 && g->k->stage[j][0]>1;j++)
            if (g->k->sampler[j]) g->info->samplers|=1u<<j;
    g->s=malloc(g->cap=4096);
    if (!g->s) fail(g,"out of memory");
    header(g, dyn);
    if (tokens) body(g,0,0);
    else if (g->ps) fixedps(g);
    else fixedvs(g);
    if (g->ps) pixel(g);
    else vertex(g);
    char *s=g->s;
    free(g->code);free(g);
    return s;
}
char *sm3_msl(const u32 *tokens,u32 words,int pixel9,const Sf9Key *k,Sf9Info *info,char err[160]) {
    return sm3_msl_dyn(tokens,words,pixel9,k,info,err,0);
}
