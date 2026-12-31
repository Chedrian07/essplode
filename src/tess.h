// SPDX-License-Identifier: GPL-3.0-only
// The domain generator is shared with the host-side tests. Write a list of
// locations so the domain kernel and geometry kernel need no index lookup.
MSL(
struct Edge { uint n; float f; };
struct UV { float x,y,z,w; };
struct Mesh { device struct UV *v; uint n, mode, countOnly, patchIndex, skip, capacity; struct UV one; uint walk; };
// inv65536[n] is rint(65536/n)
static constant float inv65536[65] = {
    0, 65536, 32768, 21845, 16384, 13107, 10923, 9362, 8192,
    7282, 6554, 5958, 5461, 5041, 4681, 4369, 4096,
    3855, 3641, 3449, 3277, 3121, 2979, 2849, 2731,
    2621, 2521, 2427, 2341, 2260, 2185, 2114, 2048,
    1986, 1928, 1872, 1820, 1771, 1725, 1680, 1638,
    1598, 1560, 1524, 1489, 1456, 1425, 1394, 1365,
    1337, 1311, 1285, 1260, 1237, 1214, 1192, 1170,
    1150, 1130, 1111, 1092, 1074, 1057, 1040, 1024
};
static struct Edge edge_(float f, uint part) {
    float lo = part == 4u ? 2.0f : 1.0f, hi = part == 3u ? 63.0f : 64.0f;
    f = fmin(hi, fmax(lo, f));
    uint n = uint(ceil(f));
    if (n - 1u > 63u) n = 1u; // not a number: Metal's fast math may let one through
    if (part == 2u && n > 1u) n = 1u << (32u - clz(n - 1u));
    if (part == 3u) n |= 1u;
    if (part == 4u) n += n & 1u;
    struct Edge e = {n, part < 3u ? float(n) : f};
    return e;
}
static float place(struct Edge e, uint i) {
    uint n = e.n, j = min(i, n - i);
    if (j == 0u) return i == 0u ? 0.0f : 1.0f;
    if (2u * i == n) return 0.5f;
    float u = float(j) * inv65536[n];
    if (e.f < float(n) && n > 2u) {
        uint h = n >> 1;
        uint split = h == 1u ? 1u : 2u * (h - (1u << (31u - clz(h - 1u))));
        float prev = float(j - uint(j >= split)) * inv65536[n - 2u];
        u += (prev - u) * ((float(n) - e.f) * 0.5f);
    }
    u = floor(u + 0.5f) * (1.0f / 65536.0f);
    return i == j ? u : 1.0f - u;
}
static void point_(thread struct Mesh *m, struct UV p) {
    if (m->n >= 24576) return;
    uint i = m->n++ - m->skip;
    if (i < m->capacity && !m->countOnly) {
        p.w = float(m->patchIndex);
        if (m->v) m->v[i] = p;
        else m->one = p;
    }
}
static void triangle_(thread struct Mesh *m, struct UV a, struct UV b, struct UV c) {
    if (m->mode == 1 || m->n > 24573) return;
    point_(m,a);
    point_(m,m->mode == 3 ? b : c);
    point_(m,m->mode == 3 ? c : b);
}
static struct UV uv(float x, float y, float z) {
    struct UV p = {x,y,z,0};
    return p;
}
static struct UV side_(uint d, uint s, float t, float u, float v) {
    if (d == 2) {
        // Use one representative for each shared corner and the centre.
        if (u == 0.5f) return uv(21845.0f/65536,21846.0f/65536,21845.0f/65536);
        if (t == 1-u) s = (s+1)%3, t = u;
        float offset = floor(u*43690.0f+0.5f);
        float a = offset/65536.0f;
        float b = t - floor((offset+float(s == 1 && t != u))*0.5f)/65536.0f, c = 1.0f-a-b;
        return s == 0 ? uv(a,c,b) : s == 1 ? uv(b,a,c) : uv(c,b,a);
    }
    return s == 0 ? uv(u,1-t,0) : s == 1 ? uv(t,v,0) : s == 2 ? uv(1-u,t,0) : uv(1-t,1-v,0);
}
// Bisect intervals in order. Merge the two half-edges, taking an
// inside segment first on a tie, then mirror around the midpoint.
static uint rank_(uint n, uint i) {
    uint s = 31u - clz(n);
    uint k = 2u * (n - (1u << s));
    return (i <= k ? i : 2u * i - k) << (5u - s);
}
static bool outside_(uint i, uint j, uint n, uint h, uint r) {
    if (j == h) return true;
    if (i == n) return false;
    uint a = n/2, b = h/2;
    if (i<a || j<b) {
        if (i==a) return false;
        if (j==b) return true;
        return r ? i<=j : rank_(a,i)<rank_(b+1,j+1);
    }
    if (j<h-b) return false;
    if (i<n-a) return true;
    return r ? n-i>h-j : rank_(a,n-i-1)>=rank_(b+1,h-j);
}
static void tess(thread struct Mesh *m, thread float *f, uint d, uint part) {
    struct Edge e[6];
    uint sides = d+1;
    for (uint j=0;j<sides;j++) {
        if (!(f[j]>0)) return;
        e[j] = edge_(f[j],d == 1 && !j ? 1 : part);
    }
    if (d == 1) {
        if (m->countOnly) {
            m->n = e[0].n*(m->mode == 1 ? e[1].n+1 : e[1].n*2);
            return;
        }
        uint per = m->mode == 1 ? e[1].n+1 : e[1].n*2;
        uint j0 = m->skip/per;
        m->n = j0*per;
        for (uint j=j0;j<e[0].n && m->n<m->skip+m->capacity;j++) {
            struct UV last = uv(0,float(j)/float(e[0].n),0);
            for (uint i=0;i<=e[1].n;i++) {
                struct UV p = uv(place(e[1],i),last.y,0);
                if (m->mode == 1) point_(m,p);
                else if (i) { point_(m,last); point_(m,p); }
                last = p;
                if (m->n >= m->skip+m->capacity) return;
            }
        }
        return;
    }
    uint allone = 1;
    for (uint j=0;j<sides+ d-1;j++) if (f[j]>1) allone = 0;
    if (allone && part != 4) {
        struct UV a = uv(0,0,d==2 ? 1 : 0), b = uv(1,0,0), c = uv(0,1,0), q = uv(1,1,0);
        if (m->mode == 1) {
            point_(m,a); point_(m,b); point_(m,c);
            if (d == 3) point_(m,q);
        } else {
            triangle_(m,a,b,c);
            if (d == 3) triangle_(m,c,b,q);
        }
        return;
    }
    for (uint j=sides;j<sides+d-1;j++)
        e[j] = edge_(fmax(f[j],part == 3 ? 1.0001f : 2.0f),part);
    struct Edge x = e[sides], y = d == 2 ? x : e[5];
    uint rings = min(x.n,y.n)/2;
    if (m->countOnly) {
        uint boundary = e[0].n+e[1].n+e[2].n+(d == 3 ? e[3].n : 0);
        uint interior = d == 3 ? (x.n-1)*(y.n-1) : 3*rings*(x.n-rings-1)+1-(x.n&1);
        m->n = m->mode == 1 ? boundary+interior : 3*(boundary+2*interior-2);
        return;
    }
    for (uint s=0;s<sides;s++) {
        struct Edge along = d == 2 || (s&1) ? x : y;
        struct Edge outer = e[s];
        for (uint r=0;r<rings;r++) {
            uint n = outer.n-2*r, h = along.n-2*r-2;
            uint step = m->mode == 1 ? n : 3*(n+h);
            if (m->n+step <= m->skip) {
                m->n += step;
                outer = along;
                continue;
            }
            float u = place(x,r), v = place(y,r), nu = place(x,r+1), nv = place(y,r+1);
            uint i = 0, j = 0;
            if (!m->walk && m->mode != 1 && m->skip > m->n) {
                // Jump to the first triangle wanted: the walk below is a merge of two ordered
                // edges, so bisect for how many of the t steps before it were outside ones.
                uint t = (m->skip-m->n)/3, hi = min(n,t);
                i = t > h ? t-h : 0;
                while (i<hi) {
                    uint k = (i+hi)/2;
                    if (outside_(k,t-1-k,n,h,r)) i = k+1;
                    else hi = k;
                }
                j = t-i;
                m->n += 3*t;
            }
            struct UV a = side_(d,s,place(outer,r+i),u,v);
            struct UV b = side_(d,s,place(along,r+1+j),nu,nv);
            while (i<n || j<h) {
                if (outside_(i,j,n,h,r)) {
                    struct UV c = side_(d,s,place(outer,r+(++i)),u,v);
                    if (m->mode == 1) point_(m,a);
                    else triangle_(m,a,c,b);
                    a = c;
                } else {
                    struct UV c = side_(d,s,place(along,r+1+(++j)),nu,nv);
                    triangle_(m,a,c,b);
                    b = c;
                }
                if (m->n >= m->skip+m->capacity) return;
            }
            outer = along;
        }
    }
    if (d == 2) {
        float t = place(x,rings);
        struct UV a = side_(2,0,t,t,t), b = side_(2,1,t,t,t), c = side_(2,2,t,t,t);
        if (m->mode == 1) {
            point_(m,a);
            if (x.n&1) { point_(m,b); point_(m,c); }
        } else if (x.n&1) triangle_(m,a,b,c);
    } else {
        for (uint j=rings;j<=y.n-rings;j++)
            for (uint i=rings;i<=x.n-rings;i++) {
                float u = place(x,i), v = place(y,j);
                struct UV a = uv(u,v,0);
                if (m->mode == 1) point_(m,a);
                else if (i>rings && j>rings) {
                    float l = place(x,i-1), t = place(y,j-1);
                    struct UV b = uv(l,v,0), c = uv(u,t,0), q = uv(l,t,0);
                    triangle_(m,q,c,b); triangle_(m,b,c,a);
                }
                if (m->n >= m->skip+m->capacity) return;
            }
    }
}
// The corner that tess() would write at idx, without the ones before it: rings have a closed form, and of the
// two edges that a ring's triangles lie between only one point is worked out.
static struct UV corner_(thread float *f, uint d, uint part, uint mode, uint idx) {
    if (idx >= 24576u) return uv(0,0,0);
    part &= 7u;
    struct Edge e[6];
    uint sides = d + 1u;
    for (uint j = 0; j < sides; j++) {
        if (!(f[j] > 0.0f)) return uv(0,0,0);
        e[j] = edge_(f[j], d == 1u && !j ? 1u : part);
    }
    if (d == 1u) {
        uint per = mode == 1u ? e[1].n + 1u : e[1].n * 2u;
        uint j = idx / per, rem = idx - j * per;
        if (j >= e[0].n) return uv(0,0,0);
        uint i = mode == 1u ? rem : (rem + 1u) >> 1;
        return uv(place(e[1], i), float(j) / float(e[0].n), 0);
    }
    uint allone = 1u;
    for (uint j = 0; j < sides + d - 1u; j++) if (f[j] > 1.0f) allone = 0u;
    if (allone && part != 4u) {
        struct UV a = uv(0, 0, d == 2u ? 1 : 0), b = uv(1, 0, 0), c = uv(0, 1, 0), q = uv(1, 1, 0);
        struct UV p = {0, 0, 0, 0};
        if (mode == 1u) {
            p = idx == 0u ? a : idx == 1u ? b : idx == 2u ? c : (d == 3u && idx == 3u ? q : p);
        } else {
            uint c1 = mode == 3u ? 1u : 2u;
            if (idx < 3u) p = idx == 0u ? a : idx == c1 ? b : c;
            else if (d == 3u && idx < 6u) p = idx == 3u ? c : idx == 3u + c1 ? b : q;
        }
        return p;
    }
    for (uint j = sides; j < sides + d - 1u; j++)
        e[j] = edge_(fmax(f[j], part == 3u ? 1.0001f : 2.0f), part);
    struct Edge x = e[sides], y = d == 2u ? x : e[5];
    uint rings = min(x.n, y.n) >> 1;

    uint rem = idx;
    for (uint s = 0; s < sides; s++) {
        struct Edge along = (d == 2u || (s & 1u)) ? x : y;
        uint A = along.n, outer0 = e[s].n;
        uint step0 = mode == 1u ? outer0 : 3u * (outer0 + A - 2u);
        uint inner = mode == 1u ? (rings - 1u) * (A - rings)
                                : 6u * (rings - 1u) * (A - 1u - rings);
        uint total = step0 + inner;
        if (rem >= total) { rem -= total; continue; }

        uint r = 0u;
        struct Edge outer = e[s];
        if (rem >= step0) {
            rem -= step0;
            outer = along;
            uint M = mode == 1u ? A - 1u : A - 2u;
            uint q = mode == 1u ? rem : rem / 6u;
            float disc = fmax(0.0f, float(M * M) - 4.0f * float(q));
            uint k = uint(fmax(0.0f, 0.5f * (float(M) - sqrt(disc))));
            if (k + 1u < rings - 1u && (k + 1u) * (M - (k + 1u)) <= q) k++;
            else if (k > 0u && k * (M - k) > q) k--;
            rem -= (mode == 1u ? 1u : 6u) * k * (M - k);
            r = k + 1u;
        }
        struct Edge perp = (d == 3u && (s & 1u)) ? y : x;
        if (mode == 1u) {
            float rv = place(perp, r);
            struct UV p = side_(d, s, place(outer, r + rem), rv, rv);
            return p;
        }
        uint n = outer.n - 2u * r, h = A - 2u * r - 2u;
        uint t = rem / 3u, corner = rem - 3u * t;
        uint c_corner = mode == 3u ? 1u : 2u;
        uint i, j;
        bool is_out = false;
        if (r != 0u || outer.n == A) {
            uint mid = n + (n & 1u);
            i = (t + 1u + uint(t >= mid)) >> 1;
            j = t - i;
            if (corner == c_corner) is_out = ((t + 2u + uint(t + 1u >= mid)) >> 1) > i;
        } else {
            uint hi = min(n, t);
            i = t > h ? t - h : 0u;
            while (i < hi) {
                uint k = (i + hi) >> 1;
                if (outside_(k, t - 1u - k, n, h, 0u)) i = k + 1u;
                else hi = k;
            }
            j = t - i;
            if (corner == c_corner) is_out = outside_(i, j, n, h, 0u);
        }
        bool use_outer = (corner == 0u) || (corner == c_corner && is_out);
        struct Edge ed = use_outer ? outer : along;
        uint e_idx = use_outer ? (r + i + uint(corner == c_corner))
                               : (r + 1u + j + uint(corner == c_corner));
        uint r_idx = use_outer ? r : (r + 1u);
        float rv = place(perp, r_idx);
        struct UV p = side_(d, s, place(ed, e_idx), rv, rv);
        return p;
    }

    if (d == 2u) {
        float t = place(x, rings);
        if (mode == 1u) {
            if (rem == 0u || ((x.n & 1u) && rem < 3u)) {
                struct UV p = side_(2u, rem, t, t, t);
                return p;
            }
        } else if ((x.n & 1u) && rem < 3u) {
            uint cs = rem == 0u ? 0u : (rem == 1u ? (mode == 3u ? 1u : 2u) : (mode == 3u ? 2u : 1u));
            struct UV p = side_(2u, cs, t, t, t);
            return p;
        }
        return uv(0,0,0);
    }
    uint W = x.n - 2u * rings, H = y.n - 2u * rings;
    if (mode == 1u) {
        uint stride = W + 1u, dj = rem / stride, di = rem - dj * stride;
        if (dj <= H) return uv(place(x, rings + di), place(y, rings + dj), 0);
        return uv(0,0,0);
    }
    uint qidx = rem / 6u, c = rem - 6u * qidx;
    if (W == 0u || H == 0u || qidx >= W * H) return uv(0,0,0);
    uint dj = qidx / W, di = qidx - dj * W;
    uint ox = 0u, oy = 0u;
    if (c == 1u) { ox = mode == 3u ? 1u : 0u; oy = 1u - ox; }
    else if (c == 2u) { ox = mode == 3u ? 0u : 1u; oy = 1u - ox; }
    else if (c == 3u) { oy = 1u; }
    else if (c == 4u) { ox = 1u; oy = mode == 3u ? 0u : 1u; }
    else if (c == 5u) { ox = 1u; oy = mode == 3u ? 1u : 0u; }
    return uv(place(x, rings + di + ox), place(y, rings + dj + oy), 0);
}
)
