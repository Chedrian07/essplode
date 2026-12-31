// SPDX-License-Identifier: GPL-3.0-only
// The same C kernels natively, under Rosetta 2, in superfast and in QEMU. Prints name, milliseconds, checksum.
#ifdef BARE
#include "../guest/guest.h"
static double ns_per_tick = 1;
static u64 now(void) { return (u64)(rdtsc() * ns_per_tick); }
static u32 pit(void) { outb(0x43, 0); u32 l, h; __asm__ volatile("inb $0x40,%%al\n movzbl %%al,%0\n inb $0x40,%%al\n movzbl %%al,%1" : "=&r"(l), "=r"(h)::"eax"); return l | h << 8; }
static void calibrate(void) { // superfast's TSC counts nanoseconds; elsewhere measure it with the PIT
    if (inl(0x510) == 0x53464d4d) return;
    outb(0x43, 0x34), outb(0x40, 0), outb(0x40, 0);
    u64 t0 = rdtsc(), n = 0;
    u32 p = pit();
    while (n < 119318) { u32 q = pit(); n += (p - q) & 0xffff; p = q; }
    ns_per_tick = 1e8 / (double)(rdtsc() - t0);
}
void *memset(void *d, int c, unsigned long n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return r; }
void *memcpy(void *d, const void *s, unsigned long n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); return r; }
#else
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64; typedef long long s64;
static u64 now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static void puts_(const char *s) { fputs(s, stdout); }
static void hex(u64 v) { printf("%llx", v); }
static void dec(u64 v) { printf("%llu", v); }
static void putch(char c) { putchar(c); }
static void calibrate(void) {}
#endif
#define NI __attribute__((noinline))
static u8 mem[64 << 20] __attribute__((aligned(4096)));
static u64 seed;
static u32 rnd(void) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return seed >> 33; }

static NI u64 fib(u64 n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static NI u64 k_fib(void) { return fib(38); }
static NI u64 k_sieve(void) {
    u64 c = 0;
    for (int r = 0; r < 12; r++) {
        int n = 4 << 20;
        memset(mem, 1, n);
        for (int i = 2; i * i < n; i++) if (mem[i]) for (int j = i * i; j < n; j += i) mem[j] = 0;
        for (int i = 2; i < n; i++) c += mem[i];
    }
    return c;
}
static const u32 K[64] = {0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))
static NI void sha_block(u32 *h, const u8 *p) {
    u32 w[64], s[8];
    for (int i = 0; i < 16; i++) w[i] = __builtin_bswap32(((const u32 *)p)[i]);
    for (int i = 16; i < 64; i++) w[i] = w[i - 16] + w[i - 7] + (ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ w[i - 15] >> 3) + (ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ w[i - 2] >> 10);
    for (int i = 0; i < 8; i++) s[i] = h[i];
    for (int i = 0; i < 64; i++) {
        u32 t1 = s[7] + (ROR(s[4], 6) ^ ROR(s[4], 11) ^ ROR(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[i] + w[i];
        u32 t2 = (ROR(s[0], 2) ^ ROR(s[0], 13) ^ ROR(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        s[7] = s[6], s[6] = s[5], s[5] = s[4], s[4] = s[3] + t1, s[3] = s[2], s[2] = s[1], s[1] = s[0], s[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += s[i];
}
static NI u64 k_sha(void) {
    u32 h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    for (int i = 0; i < 1 << 20; i++) mem[i] = i * 7;
    for (int r = 0; r < 128; r++) for (int i = 0; i < 1 << 20; i += 64) sha_block(h, mem + i);
    return (u64)h[0] << 32 | h[7];
}
static NI u64 k_crc(void) {
    static u32 t[256];
    for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xedb88320 : c >> 1; t[i] = c; }
    u32 c = ~0u;
    for (int r = 0; r < 160; r++) for (int i = 0; i < 1 << 20; i++) c = t[(c ^ mem[i]) & 255] ^ c >> 8;
    return c;
}
typedef int (*Cmp)(const void *, const void *);
static int cmp_int(const void *a, const void *b) { int x = *(int *)a, y = *(int *)b; return x < y ? -1 : x > y; }
static NI void qs(int *a, long n, Cmp f) {
    while (n > 1) {
        int pv = a[n / 2];
        long i = 0, j = n - 1;
        while (i <= j) {
            while (f(&a[i], &pv) < 0) i++;
            while (f(&a[j], &pv) > 0) j--;
            if (i <= j) { int t = a[i]; a[i++] = a[j], a[j--] = t; }
        }
        qs(a, j + 1, f);
        a += i, n -= i;
    }
}
static Cmp volatile the_cmp = cmp_int;
static NI u64 k_sort(void) {
    int *a = (int *)mem, n = 3 << 20;
    seed = 5;
    for (int i = 0; i < n; i++) a[i] = rnd();
    qs(a, n, the_cmp);
    u64 s = 0;
    for (int i = 0; i < n; i += 1000) s = s * 31 + a[i];
    return s;
}
static NI u64 k_matmul(void) {
    enum { N = 320 };
    double *a = (double *)mem, *b = a + N * N, *c = b + N * N;
    for (int i = 0; i < N * N; i++) a[i] = i % 17, b[i] = i % 13;
    for (int r = 0; r < 12; r++) {
        for (int i = 0; i < N * N; i++) c[i] = 0;
        for (int i = 0; i < N; i++) for (int k = 0; k < N; k++) { double x = a[i * N + k]; for (int j = 0; j < N; j++) c[i * N + j] += x * b[k * N + j]; }
    }
    double s = 0;
    for (int i = 0; i < N * N; i++) s += c[i];
    return (u64)s;
}
static NI u64 k_nbody(void) {
    double p[5][7] = {{0, 0, 0, 0, 0, 0, 39.47841760435743}, {4.84143144246472090, -1.16032004402742839, -0.103622044471123109, 0.606326392995832, 2.81198684491626016, -0.02521836165988763, 0.03769367487038949},
        {8.34336671824457987, 4.12479856412430479, -0.403523417114151186, -1.01077434617879236, 1.82566237123041186, 0.008415761376584154, 0.011286326131968767},
        {12.8943695621391310, -15.1111514016986312, -0.223307578892655734, 1.08279100644153536, 0.868713018169608219, -0.010832637401363636, 0.0017237240570597112},
        {15.3796971148509165, -25.9193146099879641, 0.179258772950371181, 0.979090732243897976, 0.594698998647676169, -0.034755955504078104, 0.0020336868699246304}};
    for (int s = 0; s < 3000000; s++) {
        for (int i = 0; i < 5; i++) for (int j = i + 1; j < 5; j++) {
            double x = p[i][0] - p[j][0], y = p[i][1] - p[j][1], z = p[i][2] - p[j][2], d = x * x + y * y + z * z, m = 0.001 / (d * __builtin_sqrt(d));
            p[i][3] -= x * p[j][6] * m, p[i][4] -= y * p[j][6] * m, p[i][5] -= z * p[j][6] * m;
            p[j][3] += x * p[i][6] * m, p[j][4] += y * p[i][6] * m, p[j][5] += z * p[i][6] * m;
        }
        for (int i = 0; i < 5; i++) p[i][0] += 0.001 * p[i][3], p[i][1] += 0.001 * p[i][4], p[i][2] += 0.001 * p[i][5];
    }
    u64 r;
    __builtin_memcpy(&r, &p[0][0], 8);
    return r;
}
static NI u64 k_chase(void) { // a random walk over 64 MiB: caches and address translation
    u32 *a = (u32 *)mem, n = sizeof mem / 64;
    for (u32 i = 0; i < n; i++) a[i * 16] = i;
    seed = 9;
    for (u32 i = n - 1; i > 0; i--) { u32 j = rnd() % i, t = a[i * 16]; a[i * 16] = a[j * 16], a[j * 16] = t; }
    u32 x = 0;
    u64 s = 0;
    for (int i = 0; i < 6000000; i++) x = a[x * 16], s += x;
    return s;
}
static NI u64 k_vm(void) { // a bytecode interpreter: indirect jumps
    static const u8 code[] = {0, 1, 2, 3, 1, 4, 2, 5, 6, 0, 7, 3, 2, 1, 8, 4, 9};
    u64 a = 1, b = 2, c = 3, pc = 0, n = 0;
    for (;;) switch (code[pc++]) {
        case 0: a += b; break;
        case 1: b ^= a >> 3; break;
        case 2: c += a * 5; break;
        case 3: a = a << 7 | a >> 57; break;
        case 4: b -= c; break;
        case 5: if (a & 1) c++; break;
        case 6: ((u64 *)mem)[c & 1023] += a; break;
        case 7: b += ((u64 *)mem)[a & 1023]; break;
        case 8: c ^= b; break;
        case 9: if (++n == 12000000) return a ^ b ^ c; pc = 0; break;
        }
}
static NI u64 k_strings(void) { // word counting with a hash table: bytes, branches, small loops
    char *txt = (char *)mem;
    static struct { char w[12]; u32 n; } tab[4096];
    int n = 4 << 20;
    seed = 77;
    for (int i = 0; i < n;) { int l = 1 + rnd() % 4; u32 v = rnd() % 500; while (l-- && i < n) txt[i++] = 'a' + v % 26, v /= 3; if (i < n) txt[i++] = ' '; }
    memset(tab, 0, sizeof tab);
    for (int r = 0; r < 12; r++) for (int i = 0; i < n;) {
        char w[12];
        int l = 0;
        u32 h = 5381;
        while (i < n && txt[i] != ' ') { if (l < 11) w[l++] = txt[i]; h = h * 33 ^ txt[i++]; }
        i++, w[l] = 0;
        for (h &= 4095;; h = (h + 1) & 4095) {
            if (!tab[h].n) { for (int k = 0; k <= l; k++) tab[h].w[k] = w[k]; tab[h].n = 1; break; }
            int k = 0;
            while (w[k] && w[k] == tab[h].w[k]) k++;
            if (w[k] == tab[h].w[k]) { tab[h].n++; break; }
        }
    }
    u64 s = 0;
    for (int i = 0; i < 4096; i++) s = s * 7 + tab[i].n;
    return s;
}
static NI u64 k_copy(void) { // memcpy of 4 KiB to 256 KiB
    for (int i = 0; i < 1 << 20; i++) mem[i] = i * 13;
    for (int r = 0; r < 60000; r++) { u32 n = 4096 << (r % 7), o = (r * 4096u) & 0xfffff; __asm__ volatile("" ::: "memory"); memcpy(mem + (32 << 20) + o, mem + o / 2, n); }
    u64 s = 0;
    for (int i = 0; i < 1 << 20; i += 8) s = s * 31 + *(u64 *)(mem + (32 << 20) + i);
    return s;
}
static const struct { const char *n; u64 (*f)(void); } B[] = {{"calls (fib)", k_fib}, {"sieve", k_sieve}, {"sha256", k_sha}, {"crc32", k_crc}, {"sort, callbacks", k_sort}, {"matrix, SSE2", k_matmul}, {"n-body, scalar FP", k_nbody}, {"random walk 64 MB", k_chase}, {"bytecode, jumps", k_vm}, {"word count", k_strings}, {"memcpy", k_copy}};
static int run(void) {
    calibrate();
    for (unsigned i = 0; i < sizeof B / sizeof *B; i++) {
        u64 t = now(), r = B[i].f();
        t = now() - t;
        puts_(B[i].n), putch('|'), dec(t / 10000), putch('|'), hex(r), putch('\n'); // in 10 us
    }
    return 0;
}
#ifdef BARE
static u8 stack[1 << 20] __attribute__((aligned(16)));
void start(void) { __asm__ volatile("mov %0,%%rsp\n jmp _kmain" ::"r"(stack + sizeof stack - 8)); }
void kmain(void) { run(); quit(0); }
#else
int main(void) { return run(); }
#endif
