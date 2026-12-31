// SPDX-License-Identifier: GPL-3.0-only
// make build/check_tone && build/check_tone
// Guest tones at the stream's own rate, out at 48 kHz: THD+N of the resampled tone, and
// sample-exact pass-through at 48 kHz. One second is collected, so a whole-kHz tone is coherent.
#include "../src/hda.h"
#include "../src/pc.h"
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// audio.c's render callback is static; include it so the test calls exactly what the Mac calls.
#include "../src/audio.c"

#define RAMSZ (1u << 20)
_Alignas(16) static u8 ram[RAMSZ];
static CPU c = {.ram = ram, .ramsize = sizeof ram};
static u64 ns;
static int failures;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void hda_irq(int on) { (void)on; }
void pc_kick(void) {}
void pc_lock(void) {}
void pc_unlock(void) {}
u64 host_ns(void) { return ns; }

enum { OUT = 160, RING = 0x10000, BDL = 0x8000, TAG = 0x10, RFRAMES = 4096, AMP = 12000 };
static int tone_hz, tone_in;
static s16 collected[48000];

static void fail(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    fputs("check_tone: ", stderr);
    vfprintf(stderr, fmt, a);
    fputc('\n', stderr);
    va_end(a);
    failures++;
}
#define FAIL(...) do { fail(__VA_ARGS__); return; } while (0)

static u32 rd(int a, int n) {
    u32 v = 0;
    hda_mmio(a, &v, n, 0);
    return v;
}
static void wr(int a, int n, u64 v) { hda_mmio(a, &v, n, 1); }
static void imm(u32 v) { // immediate codec command, without CORB/RIRB
    wr(0x60, 4, v);
    wr(0x68, 1, 1);
}
static void bd(u32 list, int i, u32 addr, u32 len, u32 flags) {
    struct { u64 a; u32 l, f; } b = {addr, len, flags};
    _Static_assert(sizeof b == 16, "buffer descriptor layout");
    memcpy(ram + list + 16 * i, &b, sizeof b);
}
static s16 tone_at(long n) { // the guest's tone, both channels
    return (s16)lround(AMP * sin(2 * M_PI * tone_hz * (double)n / tone_in));
}
static void fill_ring(u32 addr, u64 frames, u64 first) {
    for (u64 k = 0; k < frames; k++) {
        s16 *p = (s16 *)(void *)(ram + addr + (first + k) * 4);
        p[0] = p[1] = tone_at((long)(first + k));
    }
}
static void stop_stream(void) { wr(OUT, 1, 0); }
static u32 out_frame_buf[2 * HDA_FRAMES];
static u64 callback_frames;
static void callback(u32 *buf, UInt32 frames) {
    AudioBufferList l = {.mNumberBuffers = 1, .mBuffers = {{2, frames * 4, buf}}};
    assert(render(0, 0, 0, 0, frames, &l) == 0);
    callback_frames += frames;
}
static void drain_audio(void) { // clear audio.c's leftover part of a 5 ms block between tests
    u32 left = (u32)((HDA_FRAMES - callback_frames % HDA_FRAMES) % HDA_FRAMES);
    stop_stream();
    if (left)
        callback(out_frame_buf, left);
}
static void begin_stream(int fmt) {
    int ds[] = {2048, 2048};
    u64 off = 0;
    for (int i = 0; i < 2; i++) {
        bd(BDL, i, RING + (u32)(off * 4), (u32)ds[i] * 4, i == 1);
        off += (u64)ds[i];
    }
    assert(off == RFRAMES);
    imm(0x220000 | (u32)fmt); // converter format
    wr(OUT, 1, 1); // SRST
    wr(OUT, 1, 0);
    wr(OUT + 24, 8, BDL);
    wr(OUT + 8, 4, (u32)RFRAMES * 4);
    wr(OUT + 12, 2, 1); // LVI
    wr(OUT + 18, 2, fmt);
    wr(OUT + 2, 1, TAG);
    wr(OUT, 1, 6); // RUN + IOCE
}
// Advance the guest producer after a poll: slots the DMA consumed are rewritten for the next lap.
static void produce(u32 *pos, u64 *consumed) {
    u32 cbl = RFRAMES * 4, p = rd(OUT + 4, 4);
    u32 delta = p >= *pos ? p - *pos : p + cbl - *pos;
    assert(delta % 4 == 0 && delta < cbl);
    u64 n = delta / 4;
    for (u64 k = 0; k < n; k++) {
        u64 g = *consumed + k;
        s16 *q = (s16 *)(void *)(ram + RING + (g % RFRAMES) * 4);
        q[0] = q[1] = tone_at((long)(g + RFRAMES));
    }
    *consumed += n;
    *pos = p;
}
static double thdn(int hz, double *amp) { // THD+N % and fundamental amplitude, over the collected second
    double mean = 0;
    for (int k = 0; k < 48000; k++)
        mean += collected[k];
    mean /= 48000;
    double tot = 0, re = 0, im = 0;
    for (int k = 0; k < 48000; k++) {
        double x = collected[k] - mean, a = 2 * M_PI * hz * (double)k / 48000;
        tot += x * x, re += x * cos(a), im += x * sin(a);
    }
    *amp = 2 * hypot(re, im) / 48000;
    double fund = *amp * *amp / 2;
    return fund > 0 ? 100 * sqrt((tot / 48000 - fund > 0 ? tot / 48000 - fund : 0) / fund) : 100;
}
static void test_tone(int fmt, int in_hz, int hz) {
    tone_hz = hz, tone_in = in_hz;
    hda_reset(&c);
    wr(8, 4, 1); // GCTL: leave reset
    imm(0x270610); // codec stream tag = 0x10
    fill_ring(RING, RFRAMES, 0);
    begin_stream(fmt);
    u32 pos = 0;
    u64 consumed = 0;
    int n = 0;
    for (int blk = 0; n < 48000 && blk < 400; blk++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        produce(&pos, &consumed);
        const s16 *s = (const s16 *)(const void *)out_frame_buf;
        if (blk < 9)
            continue; // the 8-block (40 ms) lead-in is silent, and the first audible block holds the resampler's ramp-in from zero
        for (int j = 0; j < HDA_FRAMES; j++, n++) {
            long at = (long)(blk - 8) * HDA_FRAMES + j; // input frame this output frame carries at 48 kHz
            if (in_hz == 48000 && (s[2 * j] != tone_at(at) || s[2 * j + 1] != tone_at(at)))
                FAIL("%d Hz at 48 kHz: frame %ld got %d,%d expected %d (48 kHz must be bit-exact)",
                     hz, at, s[2 * j], s[2 * j + 1], tone_at(at));
            collected[n] = s[2 * j];
        }
    }
    if (n != 48000)
        FAIL("%d Hz at %d Hz: collected %d output frames", hz, in_hz, n);
    double amp;
    double t = thdn(hz, &amp);
    printf("check_tone: %d Hz tone at %d Hz in: amplitude %.1f, THD+N %.4f%%\n", hz, in_hz, amp, t);
    if (t >= 1)
        fail("%d Hz at %d Hz: THD+N %.4f%% is not under 1%%", hz, in_hz, t);
    if (fabs(amp - AMP) > AMP / 100)
        fail("%d Hz at %d Hz: amplitude %.1f, expected %d within 1%%", hz, in_hz, amp, AMP);
    if (in_hz == 48000)
        printf("check_tone: %d Hz at 48 kHz is bit-exact\n", hz);
}

int main(void) {
    unsetenv("HDA_TAP");
    test_tone(0x4011, 44100, 5000);
    drain_audio();
    test_tone(0x4011, 44100, 10000);
    drain_audio();
    test_tone(0x4011, 44100, 15000);
    drain_audio();
    test_tone(0x4011, 44100, 20000);
    drain_audio();
    test_tone(0x0a11, 32000, 10000); // upsampling by 3/2
    drain_audio();
    test_tone(0x4811, 88200, 10000); // downsampling, non-integer kernel width
    drain_audio();
    test_tone(0x0811, 96000, 10000); // downsampling by 2
    drain_audio();
    test_tone(0x11, 48000, 10000);
    drain_audio();
    if (failures) {
        fprintf(stderr, "TONE FAILED: %d checks\n", failures);
        return 1;
    }
    puts("TONE OK");
    return 0;
}
