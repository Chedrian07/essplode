// SPDX-License-Identifier: GPL-3.0-only
// Guest SHA-1 and SHA-256 test and benchmark using x86 SHA-NI instructions.
// Build: make build/sha.x86 (and build/sha_bench.x86 for timing).
#include "guest.h"

typedef unsigned int v4u __attribute__((vector_size(16)));

void *memset(void *d, int c, unsigned long n) {
    u8 *p = d;
    while (n--) *p++ = (u8)c;
    return d;
}
void *memcpy(void *d, const void *s, unsigned long n) {
    u8 *p = d;
    const u8 *q = s;
    while (n--) *p++ = *q++;
    return d;
}

static inline u32 bswap32(u32 x) { return __builtin_bswap32(x); }
static inline u32 ror32(u32 x, int n) { return x >> n | x << (32 - n); }

static void puthex32(u32 x) {
    for (int i = 28; i >= 0; i -= 4)
        putch("0123456789abcdef"[(x >> i) & 15]);
}

/* ---- SHA-1 using SHA-NI ---- */
static void sha1_block_ni(u32 state[5], const u8 blk[64]) {
    static const u8 shuf_mask[16] __attribute__((aligned(16))) = {
        15,14,13,12, 11,10,9,8, 7,6,5,4, 3,2,1,0
    };
    v4u abcd = {state[3], state[2], state[1], state[0]};
    v4u e0 = {0, 0, 0, state[4]};
    v4u abcd_save = abcd, e0_save = e0;
    v4u shuf = *(const v4u *)shuf_mask;

    v4u msg0, msg1, msg2, msg3, e1;
    __asm__("movdqu %1, %0; pshufb %2, %0" : "=&x"(msg0) : "m"(*(const u8 (*)[16])(blk + 0)), "x"(shuf));
    __asm__("movdqu %1, %0; pshufb %2, %0" : "=&x"(msg1) : "m"(*(const u8 (*)[16])(blk + 16)), "x"(shuf));
    __asm__("movdqu %1, %0; pshufb %2, %0" : "=&x"(msg2) : "m"(*(const u8 (*)[16])(blk + 32)), "x"(shuf));
    __asm__("movdqu %1, %0; pshufb %2, %0" : "=&x"(msg3) : "m"(*(const u8 (*)[16])(blk + 48)), "x"(shuf));

    // Rounds 0..3
    __asm__("paddd %1, %0" : "+x"(e0) : "x"(msg0));
    e1 = abcd;
    __asm__("sha1rnds4 $0, %1, %0" : "+x"(abcd) : "x"(e0));

    // Rounds 4..7
    __asm__("sha1nexte %1, %0" : "+x"(e1) : "x"(msg1));
    e0 = abcd;
    __asm__("sha1rnds4 $0, %1, %0" : "+x"(abcd) : "x"(e1));
    __asm__("sha1msg1 %1, %0" : "+x"(msg0) : "x"(msg1));

    // Rounds 8..11
    __asm__("sha1nexte %1, %0" : "+x"(e0) : "x"(msg2));
    e1 = abcd;
    __asm__("sha1rnds4 $0, %1, %0" : "+x"(abcd) : "x"(e0));
    __asm__("sha1msg1 %1, %0" : "+x"(msg1) : "x"(msg2));
    __asm__("pxor %1, %0" : "+x"(msg0) : "x"(msg2));

    // Rounds 12..15
    __asm__("sha1nexte %1, %0" : "+x"(e1) : "x"(msg3));
    e0 = abcd;
    __asm__("sha1msg2 %1, %0" : "+x"(msg0) : "x"(msg3));
    __asm__("sha1rnds4 $0, %1, %0" : "+x"(abcd) : "x"(e1));
    __asm__("sha1msg1 %1, %0" : "+x"(msg2) : "x"(msg3));
    __asm__("pxor %1, %0" : "+x"(msg1) : "x"(msg3));

#define SHA1_STEP(fn, m0, m1, m2, m3, ea, eb) do { \
    __asm__("sha1nexte %1, %0" : "+x"(ea) : "x"(m0)); \
    eb = abcd; \
    __asm__("sha1msg2 %1, %0" : "+x"(m1) : "x"(m0)); \
    __asm__("sha1rnds4 $" #fn ", %1, %0" : "+x"(abcd) : "x"(ea)); \
    __asm__("sha1msg1 %1, %0" : "+x"(m3) : "x"(m0)); \
    __asm__("pxor %1, %0" : "+x"(m2) : "x"(m0)); \
} while (0)

    SHA1_STEP(0, msg0, msg1, msg2, msg3, e0, e1); // 16..19
    SHA1_STEP(1, msg1, msg2, msg3, msg0, e1, e0); // 20..23
    SHA1_STEP(1, msg2, msg3, msg0, msg1, e0, e1); // 24..27
    SHA1_STEP(1, msg3, msg0, msg1, msg2, e1, e0); // 28..31
    SHA1_STEP(1, msg0, msg1, msg2, msg3, e0, e1); // 32..35
    SHA1_STEP(1, msg1, msg2, msg3, msg0, e1, e0); // 36..39
    SHA1_STEP(2, msg2, msg3, msg0, msg1, e0, e1); // 40..43
    SHA1_STEP(2, msg3, msg0, msg1, msg2, e1, e0); // 44..47
    SHA1_STEP(2, msg0, msg1, msg2, msg3, e0, e1); // 48..51
    SHA1_STEP(2, msg1, msg2, msg3, msg0, e1, e0); // 52..55
    SHA1_STEP(2, msg2, msg3, msg0, msg1, e0, e1); // 56..59
    SHA1_STEP(3, msg3, msg0, msg1, msg2, e1, e0); // 60..63
    SHA1_STEP(3, msg0, msg1, msg2, msg3, e0, e1); // 64..67

    // Rounds 68..71
    __asm__("sha1nexte %1, %0" : "+x"(e1) : "x"(msg1));
    e0 = abcd;
    __asm__("sha1msg2 %1, %0" : "+x"(msg2) : "x"(msg1));
    __asm__("sha1rnds4 $3, %1, %0" : "+x"(abcd) : "x"(e1));
    __asm__("pxor %1, %0" : "+x"(msg3) : "x"(msg1));

    // Rounds 72..75
    __asm__("sha1nexte %1, %0" : "+x"(e0) : "x"(msg2));
    e1 = abcd;
    __asm__("sha1msg2 %1, %0" : "+x"(msg3) : "x"(msg2));
    __asm__("sha1rnds4 $3, %1, %0" : "+x"(abcd) : "x"(e0));

    // Rounds 76..79
    __asm__("sha1nexte %1, %0" : "+x"(e1) : "x"(msg3));
    e0 = abcd;
    __asm__("sha1rnds4 $3, %1, %0" : "+x"(abcd) : "x"(e1));

    // Finalize
    __asm__("sha1nexte %1, %0" : "+x"(e0) : "x"(e0_save));
    __asm__("paddd %1, %0" : "+x"(abcd) : "x"(abcd_save));

    state[0] = abcd[3];
    state[1] = abcd[2];
    state[2] = abcd[1];
    state[3] = abcd[0];
    state[4] = e0[3];
}

static void sha1_hash_ni(const u8 *msg, u64 len, u32 out[5]) {
    out[0] = 0x67452301u;
    out[1] = 0xefcdab89u;
    out[2] = 0x98badcfeu;
    out[3] = 0x10325476u;
    out[4] = 0xc3d2e1f0u;
    u8 buf[128];
    memset(buf, 0, sizeof buf);
    memcpy(buf, msg, len);
    buf[len] = 0x80;
    u64 nblk = (len + 9 <= 64) ? 1 : 2;
    u64 bits = len * 8;
    for (int i = 0; i < 8; i++)
        buf[nblk * 64 - 1 - i] = (u8)(bits >> (i * 8));
    for (u64 b = 0; b < nblk; b++)
        sha1_block_ni(out, buf + b * 64);
}

/* ---- SHA-256 constants ---- */
static const u32 K256[64] __attribute__((aligned(16))) = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

/* ---- SHA-256 using SHA-NI ---- */
static void sha256_blocks_ni(u32 state[8], const u8 *data, u64 nblocks) {
    static const u8 shuf_mask[16] __attribute__((aligned(16))) = {
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12
    };
    v4u state0 = {state[5], state[4], state[1], state[0]}; // [F, E, B, A]
    v4u state1 = {state[7], state[6], state[3], state[2]}; // [H, G, D, C]
    v4u shuf = *(const v4u *)shuf_mask;

    for (u64 b = 0; b < nblocks; b++, data += 64) {
        v4u abef_save = state0, cdgh_save = state1;
        v4u msg0, msg1, msg2, msg3, tmp;
        register v4u msg __asm__("xmm0");

#define SHA256_RNDS4(m, kidx) do { \
    msg = m; \
    __asm__("paddd %3, %0\n\t" \
            "sha256rnds2 %1, %2\n\t" \
            "pshufd $0x0e, %0, %0\n\t" \
            "sha256rnds2 %2, %1" \
            : "+x"(msg), "+x"(state0), "+x"(state1) : "m"(*(const u32 (*)[4])(K256 + (kidx)))); \
} while (0)

#define SHA256_MSG(m0, m1, m2, m3) do { \
    __asm__("sha256msg1 %1, %0" : "+x"(m0) : "x"(m1)); \
    tmp = m3; \
    __asm__("palignr $4, %1, %0" : "+x"(tmp) : "x"(m2)); \
    __asm__("paddd %1, %0" : "+x"(m0) : "x"(tmp)); \
    __asm__("sha256msg2 %1, %0" : "+x"(m0) : "x"(m3)); \
} while (0)

        // Rounds 0..3
        __asm__("movdqu %1, %0; pshufb %2, %0" : "=&x"(msg0) : "m"(*(const u8 (*)[16])(data + 0)), "x"(shuf));
        SHA256_RNDS4(msg0, 0);

        // Rounds 4..7
        __asm__("movdqu %1, %0; pshufb %2, %0" : "=&x"(msg1) : "m"(*(const u8 (*)[16])(data + 16)), "x"(shuf));
        SHA256_RNDS4(msg1, 4);

        // Rounds 8..11
        __asm__("movdqu %1, %0; pshufb %2, %0" : "=&x"(msg2) : "m"(*(const u8 (*)[16])(data + 32)), "x"(shuf));
        SHA256_RNDS4(msg2, 8);

        // Rounds 12..15
        __asm__("movdqu %1, %0; pshufb %2, %0" : "=&x"(msg3) : "m"(*(const u8 (*)[16])(data + 48)), "x"(shuf));
        SHA256_RNDS4(msg3, 12);

        // Rounds 16..63 (12 groups of 4)
        for (int k = 16; k < 64; k += 16) {
            SHA256_MSG(msg0, msg1, msg2, msg3); SHA256_RNDS4(msg0, k + 0);
            SHA256_MSG(msg1, msg2, msg3, msg0); SHA256_RNDS4(msg1, k + 4);
            SHA256_MSG(msg2, msg3, msg0, msg1); SHA256_RNDS4(msg2, k + 8);
            SHA256_MSG(msg3, msg0, msg1, msg2); SHA256_RNDS4(msg3, k + 12);
        }

        __asm__("paddd %1, %0" : "+x"(state0) : "x"(abef_save));
        __asm__("paddd %1, %0" : "+x"(state1) : "x"(cdgh_save));
    }
    state[0] = state0[3]; state[1] = state0[2];
    state[2] = state1[3]; state[3] = state1[2];
    state[4] = state0[1]; state[5] = state0[0];
    state[6] = state1[1]; state[7] = state1[0];
}

/* ---- Plain scalar x86-64 SHA-256 ---- */
static void sha256_blocks_scalar(u32 state[8], const u8 *data, u64 nblocks) {
    for (u64 b = 0; b < nblocks; b++, data += 64) {
        u32 w[64];
        for (int i = 0; i < 16; i++) {
            u32 v;
            memcpy(&v, data + i * 4, 4);
            w[i] = bswap32(v);
        }
        for (int i = 16; i < 64; i++) {
            u32 s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            u32 s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        u32 A = state[0], B = state[1], C = state[2], D = state[3];
        u32 E = state[4], F = state[5], G = state[6], H = state[7];
        for (int i = 0; i < 64; i++) {
            u32 S1 = ror32(E, 6) ^ ror32(E, 11) ^ ror32(E, 25);
            u32 ch = (E & F) ^ (~E & G);
            u32 t1 = H + S1 + ch + K256[i] + w[i];
            u32 S0 = ror32(A, 2) ^ ror32(A, 13) ^ ror32(A, 22);
            u32 maj = (A & B) ^ (A & C) ^ (B & C);
            u32 t2 = S0 + maj;
            H = G; G = F; F = E; E = D + t1;
            D = C; C = B; B = A; A = t1 + t2;
        }
        state[0] += A; state[1] += B; state[2] += C; state[3] += D;
        state[4] += E; state[5] += F; state[6] += G; state[7] += H;
    }
}

static void sha256_hash(const u8 *msg, u64 len, u32 out[8], int use_ni) {
    static const u32 iv[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    memcpy(out, iv, sizeof iv);
    u8 buf[128];
    memset(buf, 0, sizeof buf);
    memcpy(buf, msg, len);
    buf[len] = 0x80;
    u64 nblk = (len + 9 <= 64) ? 1 : 2;
    u64 bits = len * 8;
    for (int i = 0; i < 8; i++)
        buf[nblk * 64 - 1 - i] = (u8)(bits >> (i * 8));
    if (use_ni) sha256_blocks_ni(out, buf, nblk);
    else sha256_blocks_scalar(out, buf, nblk);
}

static int eq32(const u32 *a, const u32 *b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static u8 bench_buf[64 * 1024] __attribute__((aligned(64)));

void start(void) {
    // Enable SSE (CR0.EM=0, CR0.MP=1, CR4.OSFXSR=1)
    u64 cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 = (cr0 & ~4ull) | 2ull;
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0));
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= 0x200;
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4));

    // Check CPUID leaf 7 subleaf 0 EBX bit 29
    u32 a = 7, b = 0, c = 0, d = 0;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    int has_sha = (b >> 29) & 1;
    puts_("cpuid sha="); dec(has_sha); putch('\n');
    if (!has_sha) {
        puts_("SHA-NI hidden by CPUID\n");
        quit(0);
    }

    // FIPS 180-4 test vectors
    static const u8 msg1[] = "abc";
    static const u8 msg2[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    static const u32 sha1_abc[5] = {0xa9993e36u, 0x4706816au, 0xba3e2571u, 0x7850c26cu, 0x9cd0d89du};
    static const u32 sha1_2blk[5] = {0x84983e44u, 0x1c3bd26eu, 0xbaae4aa1u, 0xf95129e5u, 0xe54670f1u};
    static const u32 sha256_abc[8] = {
        0xba7816bfu, 0x8f01cfeau, 0x414140deu, 0x5dae2223u,
        0xb00361a3u, 0x96177a9cu, 0xb410ff61u, 0xf20015adu
    };
    static const u32 sha256_2blk[8] = {
        0x248d6a61u, 0xd20638b8u, 0xe5c02693u, 0x0c3e6039u,
        0xa33ce459u, 0x64ff2167u, 0xf6ecedd4u, 0x19db06c1u
    };

    u32 d1[5], d2[8], d2s[8];
    sha1_hash_ni(msg1, 3, d1);
    if (!eq32(d1, sha1_abc, 5)) {
        puts_("FAIL SHA-1 abc: ");
        for (int i = 0; i < 5; i++) puthex32(d1[i]);
        putch('\n');
        quit(1);
    }
    sha1_hash_ni(msg2, 56, d1);
    if (!eq32(d1, sha1_2blk, 5)) {
        puts_("FAIL SHA-1 2blk: ");
        for (int i = 0; i < 5; i++) puthex32(d1[i]);
        putch('\n');
        quit(1);
    }
    puts_("SHA-1 FIPS 180 OK\n");

    sha256_hash(msg1, 3, d2, 1);
    sha256_hash(msg1, 3, d2s, 0);
    if (!eq32(d2, sha256_abc, 8) || !eq32(d2s, sha256_abc, 8)) {
        puts_("FAIL SHA-256 abc\n");
        quit(1);
    }
    sha256_hash(msg2, 56, d2, 1);
    sha256_hash(msg2, 56, d2s, 0);
    if (!eq32(d2, sha256_2blk, 8) || !eq32(d2s, sha256_2blk, 8)) {
        puts_("FAIL SHA-256 2blk\n");
        quit(1);
    }
    puts_("SHA-256 FIPS 180 OK\n");

#ifdef BENCH
    for (u64 i = 0; i < sizeof bench_buf; i++)
        bench_buf[i] = (u8)(i * 31 + 17);
    const u64 iters = 256; // 256 * 64 KiB = 16 MiB
    const u64 blocks = sizeof bench_buf / 64;
    static const u32 iv[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    u32 st_ni[8], st_sc[8];
    memcpy(st_ni, iv, sizeof iv);
    memcpy(st_sc, iv, sizeof iv);

    // Warm up
    sha256_blocks_ni(st_ni, bench_buf, 16);
    sha256_blocks_scalar(st_sc, bench_buf, 16);
    memcpy(st_ni, iv, sizeof iv);
    memcpy(st_sc, iv, sizeof iv);

    u64 t0 = rdtsc();
    for (u64 i = 0; i < iters; i++)
        sha256_blocks_ni(st_ni, bench_buf, blocks);
    u64 t_ni = rdtsc() - t0;

    u64 t1 = rdtsc();
    for (u64 i = 0; i < iters; i++)
        sha256_blocks_scalar(st_sc, bench_buf, blocks);
    u64 t_sc = rdtsc() - t1;

    if (!eq32(st_ni, st_sc, 8)) {
        puts_("FAIL bench digest mismatch\n");
        quit(1);
    }
    u64 bytes = iters * sizeof bench_buf;
    // TSC is 1 GHz => ns == cycles; MB/s (10^6 B/s) = bytes * 1000 / ns
    puts_("SHA-256 16 MiB SHA-NI: "); dec(t_ni / 1000000); puts_(" ms (");
    dec(bytes * 1000 / t_ni); puts_(" MB/s)\n");
    puts_("SHA-256 16 MiB scalar: "); dec(t_sc / 1000000); puts_(" ms (");
    dec(bytes * 1000 / t_sc); puts_(" MB/s)\n");
    puts_("speedup: "); dec(t_sc * 100 / t_ni); puts_(" (x100)\n");
#endif
    quit(0);
}
