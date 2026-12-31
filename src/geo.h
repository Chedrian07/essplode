// SPDX-License-Identifier: GPL-3.0-only
// Compute helpers for primitive assembly. A vertex has the registers that its shader uses (SmInfo: inputs,
// record) and a system-value slot; the sizes of all records are arguments.
#define MSL(...) #__VA_ARGS__
static const char geo_source[] = "#include <metal_stdlib>\nusing namespace metal;\n" MSL(
static uint fetch(device const uchar *b, ulong at, uint size, uint n) {
    uint x = 0;
    if (at < size && n <= size - at)
        for (uint j = 0; j < n; j++) x |= uint(b[at+j]) << (8*j);
    return x;
}
kernel void assemble(device const uchar *ib [[buffer(0)]], device uint4 *v [[buffer(1)]],
                     constant uint *a [[buffer(2)]], uint id [[thread_position_in_grid]]) {
    ulong ordinal = ulong(a[0]) + id/a[1];
    uint p = uint(ordinal%a[4]), k = id%a[1], i = p*a[2], t = a[3];
    if (t == 5 && (p&1) && k) k = 3-k;
    if (t == 13) {
        if (p&1) k = (6-k)%6;
        if (k == 1 && p) i -= 2, k = 0;
        else if (k == 3 && a[4] > 1) k = p+1 < a[4] ? 6 : 5;
        else if (k == 5 && a[4] > 1) k = 3;
    }
    i += k;
    uint index = a[5] ? fetch(ib, ulong(a[6])+(ulong(a[7])+i)*a[5], a[8], a[5]) : i;
    uint n = a[12]-1;
    v += id*a[12];
    for (uint j=0;j<n;j++) v[j]=0;
    v[n] = uint4(index,a[9]+uint(ordinal/a[4]),index+a[10],a[11]);
}
kernel void attribute_(device const uchar *b [[buffer(0)]], device uint4 *v [[buffer(1)]],
                       constant uint *a [[buffer(2)]], uint id [[thread_position_in_grid]]) {
    v += id*a[10];
    uint4 ids = v[a[10]-1];
    uint i = a[4] ? ids.w + (a[5] ? ids.y/a[5] : 0u) : ids.z;
    ulong at = ulong(i)*a[6]+a[7]+a[2];
    uint f = a[3], n = f <= 4 ? 4 : f <= 8 ? 3 : f <= 14 ? 4 : f <= 18 ? 2 :
        f <= 32 || f == 87 ? 4 : f <= 38 || (f>=49 && f<=52) ? 2 : 1;
    uint bytes = f <= 8 || (f>=16 && f<=18) || (f>=41 && f<=43) ? 4 :
        f<=14 || (f>=34 && f<=38) || (f>=54 && f<=59) ? 2 : 1;
    uint4 val = uint4(0,0,0,a[9] == 5 ? 0x3f800000u : 1u);
    if (f == 24 || f == 26) {
        uint x = fetch(b,at,a[8],4);
        if (f == 24) val = as_type<uint4>(float4(x&1023,(x>>10)&1023,(x>>20)&1023,x>>30)/float4(1023,1023,1023,3));
        else val.xyz = as_type<uint3>(float3(as_type<half3>(ushort3((x&2047)<<4,((x>>11)&2047)<<4,(x>>22)<<5))));
    } else for (uint j=0;j<n;j++) {
        uint x = fetch(b,at+j*bytes,a[8],bytes);
        int s = as_type<int>(x<<(32-8*bytes))>>(32-8*bytes);
        if (bytes == 4 || a[9] == 4) val[j] = x;
        else if (a[9] == 3) val[j] = uint(s);
        else if (f == 10 || f == 34 || f == 54) val[j] = as_type<uint>(float(as_type<half>(ushort(x))));
        else if (f == 13 || f == 31 || f == 37 || f == 51 || f == 58 || f == 63)
            val[j] = as_type<uint>(max(-1.0f,float(s)/(bytes == 1 ? 127.0f : 32767.0f)));
        else val[j] = as_type<uint>(float(x)/(bytes == 1 ? 255.0f : 65535.0f));
    }
    v[a[0]] = f == 87 ? val.bgra : val;
}
kernel void init_patch(device const uint4 *v [[buffer(0)]], device uint4 *cp [[buffer(1)]],
                       device uint4 *pc [[buffer(2)]], constant uint *a [[buffer(3)]], uint id [[thread_position_in_grid]]) {
    uint p = id/a[1], j = id%a[1], w = a[3], n = a[4], k = a[5];
    for (uint i=0;i<n;i++) cp[id*n+i] = !a[2] && j<a[0] ? v[(p*a[0]+j)*w+i] : uint4(0);
    if (!j) for (uint i=0;i<k;i++) pc[p*k+i]=0;
}
kernel void reserve_so(device const uint *args [[buffer(0)]], device uint *stats [[buffer(1)]],
                       constant uint *a [[buffer(2)]], device uint *c0 [[buffer(3)]], device uint *c1 [[buffer(4)]],
                       device uint *c2 [[buffer(5)]], device uint *c3 [[buffer(6)]]) {
    uint n = args[0];
    for (uint k=0;k<4;k++) {
        if (!a[4+k]) continue;
        device uint *c = k==0 ? c0 : k==1 ? c1 : k==2 ? c2 : c3;
        uint pos = min(c[4],a[8+k]);
        stats[2+k] = pos;
        n = min(n,(a[8+k]-pos)/a[4+k]);
    }
    n -= n%a[1];
    for (uint k=0;k<4;k++) {
        if (!a[4+k]) continue;
        device uint *c = k==0 ? c0 : k==1 ? c1 : k==2 ? c2 : c3;
        c[0] += n;
        c[4] += n*a[4+k];
    }
    stats[0]=n/a[1]; stats[1]=args[0]/a[1];
}
kernel void write_so(device const uint *v [[buffer(0)]], device const uint *stats [[buffer(1)]],
                     constant uint *a [[buffer(2)]], device uint *b0 [[buffer(3)]], device uint *b1 [[buffer(4)]],
                     device uint *b2 [[buffer(5)]], device uint *b3 [[buffer(6)]], device const uint *ix [[buffer(7)]],
                     uint id [[thread_position_in_grid]]) {
    if (id>=stats[0]*a[1]) return;
    uint base = (a[3] ? ix[id] : id)*a[2]*4;
    for (uint i=0;i<a[0];i++) {
        uint e=a[12+i], k=(e>>8)&3, src=e&255;
        if (!a[4+k]) continue;
        device uint *b = k==0 ? b0 : k==1 ? b1 : k==2 ? b2 : b3;
        uint offset = (stats[2+k]+id*a[4+k])/4+(e>>10);
        b[offset] = src<(a[2]-1)*4 ? v[base+src] : 0;
    }
}
kernel void list_args(device uint *args [[buffer(0)]], constant uint &n [[buffer(1)]]) {
    args[0]=n; args[1]=1; args[2]=args[3]=0;
}
kernel void window_(device uint *args [[buffer(0)]], constant uint &n [[buffer(1)]]) {
    args[0]=n; args[4]=(n+31)/32;
}
// Running total of n counts, by one threadgroup: each thread adds up its share, and starts from the shares before it.
kernel void prefix_(device uint *args [[buffer(0)]], constant uint2 &config [[buffer(1)]],
                    uint lane [[thread_index_in_simdgroup]], uint width [[threads_per_simdgroup]],
                    uint group [[simdgroup_index_in_threadgroup]], uint groups [[simdgroups_per_threadgroup]]) {
    threadgroup uint totals[64];
    uint n=config.x,threads=width*groups,id=group*width+lane,share=(n+threads-1)/threads,sum=0;
    uint from=min(n,id*share),to=min(n,from+share);
    for (uint i=from;i<to;i++) sum+=min(args[8+i],24576u); // MaxDomain: no wrong number may keep the GPU busy for hours
    uint before=simd_prefix_exclusive_sum(sum),all=simd_sum(sum);
    if (lane == 0) totals[group]=all;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint i=0;i<group;i++) before+=totals[i];
    sum=before;
    for (uint i=from;i<to;i++) {
        uint k=min(args[8+i],24576u);
        args[8+i]=sum;
        sum+=k;
    }
    if (id != threads-1) return;
    args[8+n]=sum;
    args[0]=sum; args[1]=1; args[2]=args[3]=0;
    args[4]=config.y ? 0 : (sum+31)/32; args[5]=args[6]=1;
}
kernel void strips(device const uint4 *v [[buffer(0)]], device uint *ix [[buffer(1)]],
                   constant uint *a [[buffer(2)]], device uint *args [[buffer(3)]],
                   uint id [[thread_position_in_grid]]) {
    uint n = 0, w = a[1], stride = a[2];
    if (a[3]) n=args[8+id];
    for (uint i=id*a[0];i<(id+1)*a[0];i++) {
        uint4 tag = v[(i+1)*stride-1];
        uint k = tag.y;
        if (tag.z != a[4] || k < w || i-id*a[0]+1 < w) continue;
        if (!a[3]) { n+=w; continue; }
        if (w == 3) ix[n++] = i-2, ix[n++] = k&1 ? i-1 : i, ix[n++] = k&1 ? i : i-1;
        else {
            if (w == 2) ix[n++] = i-1;
            ix[n++] = i;
        }
    }
    if (!a[3]) args[8+id]=n;
}
)
#include "tess.h"
MSL(
kernel void domain_(device const float *pc [[buffer(0)]], device struct UV *v [[buffer(1)]],
                    constant uint *a [[buffer(2)]], device uint *args [[buffer(3)]], uint id [[thread_position_in_grid]]) {
    uint base=0, skip=0, cap=0;
    if (!a[9]) {
        uint begin=args[8+id], end=args[9+id];
        if (begin>=a[10]+a[11] || end<=a[10]) return;
        base=max(begin,a[10])-a[10];
        skip=max(begin,a[10])-begin;
        cap=min(end,a[10]+a[11])-a[10]-base;
    }
    float f[6];
    for (uint i=0;i<6;i++) f[i] = pc[id*a[12]*4+a[3+i]];
    struct Mesh m = {v+base,0,a[2],a[9],id,skip,cap,{0,0,0,0},a[1]>>3};
    tess(&m,f,a[0],a[1]&7);
    if (a[9]) args[8+id]=m.n;
}
)
;
#undef MSL
