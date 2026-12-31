// SPDX-License-Identifier: GPL-3.0-only
// Runs 256-bit AVX2 in more threads than there are cores and writes to COM1: "avxok", "avxbad N" (wrong results, N threads) or
// "avxud" (illegal instruction: AVX is off). Each thread also fills the upper halves of its YMM registers with XRSTOR and looks
// at them with XSAVE after the work, so Windows has to keep them apart when it switches threads. avx.sh runs it in a test copy
// of Windows.
#include <windows.h>
#include <string.h>
enum { THREADS = 12, ROUNDS = 60, STEPS = 2000 };
static void say(const char *s) {
    HANDLE h = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    DWORD n;
    WriteFile(h, s, lstrlenA(s), &n, 0), WriteFile(h, "\r\n", 2, &n, 0);
    CloseHandle(h);
}
static LONG WINAPI fault(EXCEPTION_POINTERS *e) {
    static LONG once;
    char b[64];
    if (InterlockedExchange(&once, 1)) Sleep(INFINITE); // every thread gets here; the first one reports
    wsprintfA(b, e->ExceptionRecord->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION ? "avxud" : "avxfault %08x", e->ExceptionRecord->ExceptionCode);
    say(b);
    ExitProcess(1);
}
static DWORD WINAPI work(void *arg) {
    unsigned s = (unsigned)(ULONG_PTR)arg * 0x01000193u + 12345, a[8], add[8], x[8], out[16];
    static unsigned char areas[THREADS][2][832] __attribute__((aligned(64)));
    unsigned char *in = areas[(ULONG_PTR)arg - 1][0], *res = in + 832;
    for (int r = 0; r < ROUNDS; r++) {
        for (int k = 576; k < 832; k++) in[k] = (s = s * 1664525u + 1013904223u) >> 24;
        in[512] = 4, *(unsigned *)(in + 24) = 0x1f80;
        for (int k = 0; k < 8; k++) a[k] = s = s * 1664525u + 1013904223u, add[k] = s = s * 1664525u + 1013904223u, x[k] = 0;
        long long n = STEPS;
        __asm__ volatile("xrstor (%4)\n vmovdqu (%1), %%ymm8\n vmovdqu (%2), %%ymm9\n vpxor %%xmm10, %%xmm10, %%xmm10\n"
                         "1: vpaddd %%ymm9, %%ymm8, %%ymm8\n vpxor %%ymm8, %%ymm10, %%ymm10\n vpshufd $0x39, %%ymm10, %%ymm10\n dec %0\n jnz 1b\n"
                         "vmovdqu %%ymm8, (%3)\n vmovdqu %%ymm10, 32(%3)\n xsave (%5)\n vzeroupper\n"
                         : "+r"(n) : "r"(a), "r"(add), "r"(out), "r"(in), "r"(res), "a"(4), "d"(0) : "xmm8", "xmm9", "xmm10", "memory", "cc");
        if (memcmp(in + 576, res + 576, 8 * 16) || memcmp(in + 576 + 11 * 16, res + 576 + 11 * 16, 5 * 16)) return 1;
        for (int j = 0; j < STEPS; j++) {
            for (int k = 0; k < 8; k++) a[k] += add[k], x[k] ^= a[k];
            for (int h = 0; h < 8; h += 4) {
                unsigned t = x[h];
                x[h] = x[h + 1], x[h + 1] = x[h + 2], x[h + 2] = x[h + 3], x[h + 3] = t;
            }
        }
        for (int k = 0; k < 8; k++)
            if (out[k] != a[k] || out[8 + k] != x[k]) return 1;
    }
    return 0;
}
int main(void) {
    HANDLE t[THREADS];
    char b[32];
    int bad = 0;
    SetUnhandledExceptionFilter(fault);
    unsigned eax = 1, ebx, ecx = 0, edx;
    __asm__("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    if (ecx >> 27 & 1) {
        __asm__("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
        wsprintfA(b, "xcr0 %d, AVX %d", eax, ecx >> 28 & 1);
        say(b);
    }
    for (int k = 0; k < THREADS; k++) t[k] = CreateThread(0, 0, work, (void *)(ULONG_PTR)(k + 1), 0, 0);
    for (int k = 0; k < THREADS; k++) {
        DWORD rc = 1;
        WaitForSingleObject(t[k], INFINITE), GetExitCodeThread(t[k], &rc), bad += rc != 0;
    }
    wsprintfA(b, bad ? "avxbad %d" : "avxok", bad);
    say(b);
    return bad;
}
