// SPDX-License-Identifier: GPL-3.0-only
// make build/check_audio && build/check_audio
// Drives the HDA output path from guest memory through audio.c's output callback.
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
static int kicks, failures;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void hda_irq(int on) { (void)on; }
void pc_kick(void) { kicks++; }
void pc_lock(void) {}
void pc_unlock(void) {}
u64 host_ns(void) { return ns; }

enum { OUT = 160, RING = 0x10000, BDL = 0x8000, TAG = 0x10 };

static void fail(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    fputs("check_audio: ", stderr);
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
static void stop_stream(void);
static void put_frame(u32 addr, u64 slot, u64 frames, s16 l, s16 r) {
    s16 *p = (s16 *)(void *)(ram + addr + (slot % frames) * 4);
    p[0] = l, p[1] = r;
}
static s16 sig(int ch, long n) { // smooth, stereo, and not periodic in the guest ring
    double t = (double)n;
    double a = 5000 * sin(2 * M_PI * t / 2000) + 4000 * sin(2 * M_PI * t / 347 + ch * 1.1) +
               2500 * sin(2 * M_PI * t / 1300 + 0.4);
    long v = lround(a);
    if (v > 30000) v = 30000;
    if (v < -30000) v = -30000;
    return (s16)v;
}
static void fill_ring(u32 addr, u64 frames, u64 first) {
    for (u64 k = 0; k < frames; k++)
        put_frame(addr, first + k, frames, sig(0, (long)(first + k)), sig(1, (long)(first + k)));
}

static void reset_controller(void) {
    hda_reset(&c);
    wr(8, 4, 1); // GCTL: leave reset
    imm(0x270610); // codec stream tag = 0x10
}

static void begin_stream(int fmt, int n_desc, const int *desc_frames, u64 ring_frames) {
    assert(n_desc >= 1 && n_desc <= 300);
    u64 off = 0;
    for (int i = 0; i < n_desc; i++) {
        bd(BDL, i, RING + (u32)(off * 4), (u32)desc_frames[i] * 4, i + 1 == n_desc);
        off += (u64)desc_frames[i];
    }
    assert(off == ring_frames);
    u32 cbl = (u32)ring_frames * 4;
    imm(0x220000 | (u32)fmt); // converter format
    wr(OUT, 1, 1); // SRST
    wr(OUT, 1, 0);
    wr(OUT + 24, 8, BDL);
    wr(OUT + 8, 4, cbl);
    wr(OUT + 12, 2, n_desc - 1); // LVI, 16-bit in the hardware
    wr(OUT + 18, 2, fmt);
    wr(OUT + 2, 1, TAG);
    wr(OUT, 1, 6); // RUN + IOCE
}
static void stop_stream(void) { wr(OUT, 1, 0); }
static u32 out_frame_buf[2 * 4096];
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

// Advance the guest producer after a poll: slots the DMA consumed are rewritten for the next lap.
// These writes happen while the just-made block is still queued (late writes must not disturb it).
static u32 produce(int d, u64 ring_frames, u32 *pos, u64 *consumed) {
    u32 cbl = (u32)ring_frames * 4, p = rd(d + 4, 4);
    u32 delta = p >= *pos ? p - *pos : p + cbl - *pos;
    assert(delta % 4 == 0 && delta < cbl);
    u64 n = delta / 4;
    for (u64 k = 0; k < n; k++) {
        u64 g = *consumed + k;
        put_frame(RING, g, ring_frames, sig(0, (long)(g + ring_frames)), sig(1, (long)(g + ring_frames)));
    }
    *consumed += n;
    *pos = p;
    return (u32)n;
}

static void check_signal_block(const u32 *buf, const char *what, long at, int frame_base, int max_step) {
    const s16 *s = (const s16 *)(const void *)buf;
    for (int ch = 0; ch < 2; ch++)
        for (int j = 0; j < HDA_FRAMES; j++) {
            s16 got = s[2 * j + ch], want = sig(ch, at + j);
            if (got != want) {
                fail("%s: frame %d ch %d: got %d, expected %d", what, frame_base + j, ch, got, want);
                return;
            }
        }
    if (max_step >= 0)
        for (int ch = 0; ch < 2; ch++)
            for (int j = 1; j < HDA_FRAMES; j++) {
                int d = s[2 * j + ch] - s[2 * (j - 1) + ch];
                if (d > max_step || d < -max_step) {
                    fail("%s: click at frame %d ch %d: step %d", what, frame_base + j, ch, d);
                    return;
                }
            }
}
static int is_silent(const u32 *buf, UInt32 frames) {
    const s16 *s = (const s16 *)(const void *)buf;
    for (UInt32 k = 0; k < 2 * frames; k++)
        if (s[k])
            return 0;
    return 1;
}

static void test_48k_ring_and_late_writes(void) {
    reset_controller();
    enum { RF = 4096 };
    int ds[] = {500, 900, 300, 1200, 1196};
    fill_ring(RING, RF, 0);
    begin_stream(0x11, 5, ds, RF);
    u32 pos = 0;
    u64 consumed = 0;
    int blocks = 80; // > 4 laps of the guest ring and many BDL wraps
    int prev_l = 0, prev_r = 0, have = 0;
    for (int k = 0; k < blocks; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        produce(OUT, RF, &pos, &consumed);
        if (k < 8) {
            if (!is_silent(out_frame_buf, HDA_FRAMES))
                FAIL("48k ring: stale audio during the 8-block lead (block %d)", k);
            continue;
        }
        long at = (long)(k - 8) * HDA_FRAMES;
        check_signal_block(out_frame_buf, "48k ring wrap/late writes", at, (int)at, -1);
        if (failures)
            return;
        const s16 *s = (const s16 *)(const void *)out_frame_buf;
        for (int j = 0; j < HDA_FRAMES; j++) {
            int l = s[2 * j], r = s[2 * j + 1];
            if (have && (abs(l - prev_l) > 1200 || abs(r - prev_r) > 1200))
                FAIL("48k ring: discontinuity at frame %ld: %d,%d after %d,%d", at + j, l, r, prev_l, prev_r);
            prev_l = l, prev_r = r, have = 1;
        }
    }
    if (consumed != (u64)blocks * HDA_FRAMES)
        fail("48k ring: DMA consumed %llu frames, expected %llu", (unsigned long long)consumed,
             (unsigned long long)blocks * HDA_FRAMES);
}

static void test_audio_callback_split(void) {
    reset_controller();
    enum { RF = 4096 };
    int ds[] = {1024, 512, 2560};
    fill_ring(RING, RF, 0);
    begin_stream(0x11, 3, ds, RF);
    static const UInt32 pat[] = {1000, 1, 239, 300, 240, 512, 77, 241, 100, 480};
    u32 pos = 0;
    u64 consumed = 0, total = 0;
    int prev_l = 0, prev_r = 0, have = 0;
    for (int c = 0; total < 15000; c++) {
        UInt32 n = pat[c % (int)(sizeof pat / sizeof pat[0])];
        memset(out_frame_buf, 0x7f, n * 4);
        callback(out_frame_buf, n);
        hda_poll();
        produce(OUT, RF, &pos, &consumed);
        const s16 *s = (const s16 *)(const void *)out_frame_buf;
        for (UInt32 k = 0; k < n; k++, total++) {
            s16 l = s[2 * k], r = s[2 * k + 1];
            if (total < 8u * HDA_FRAMES) {
                if (l || r)
                    FAIL("callback split: nonzero frame %llu in lead", (unsigned long long)total);
            } else {
                long at = (long)(total - 8u * HDA_FRAMES);
                if (l != sig(0, at) || r != sig(1, at))
                    FAIL("callback split: frame %llu got %d,%d expected %d,%d", (unsigned long long)total, l, r,
                         sig(0, at), sig(1, at));
                if (have && (abs(l - prev_l) > 1200 || abs(r - prev_r) > 1200))
                    FAIL("callback split: discontinuity at frame %llu", (unsigned long long)total);
                prev_l = l, prev_r = r, have = 1;
            }
        }
    }
    u64 want = (total + HDA_FRAMES - 1) / HDA_FRAMES * HDA_FRAMES;
    if (consumed != want)
        fail("callback split: consumed %llu frames for %llu output frames, expected %llu",
             (unsigned long long)consumed, (unsigned long long)total, (unsigned long long)want);
    if (total % HDA_FRAMES) { // drain audio.c's leftover of the last 5 ms block so the next test starts clean
        stop_stream();
        callback(out_frame_buf, HDA_FRAMES - (UInt32)(total % HDA_FRAMES));
    }
}

static void test_late_poll_gap(void) {
    reset_controller();
    enum { RF = 4096 };
    int ds[] = {500, 900, 300, 1200, 1196};
    fill_ring(RING, RF, 0);
    begin_stream(0x11, 5, ds, RF);
    u32 pos = 0;
    u64 consumed = 0;
    int gaps = 0;
    for (int k = 1; k <= 60; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        if (!(k >= 21 && k <= 32)) {
            hda_poll();
            produce(OUT, RF, &pos, &consumed);
        }
        int gap = k <= 8 || (k >= 29 && k <= 33);
        if (gap) {
            if (!is_silent(out_frame_buf, HDA_FRAMES))
                FAIL("late poll: nonzero audio in gap block %d", k);
            gaps++;
        } else {
            long at = (long)(k - 9) * HDA_FRAMES;
            check_signal_block(out_frame_buf, "late poll gap/resume", at, (int)at, 1200);
            if (failures)
                return;
        }
    }
    if (gaps != 5 + 8)
        fail("late poll: %d silent blocks, expected 13", gaps);
}

static void test_stop_restart_gap(void) {
    reset_controller();
    enum { RF = 4096 };
    int ds[] = {500, 900, 300, 1200, 1196};
    fill_ring(RING, RF, 0);
    begin_stream(0x11, 5, ds, RF);
    u32 pos = 0;
    u64 consumed = 0;
    for (int k = 0; k < 30; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        produce(OUT, RF, &pos, &consumed);
        if (k < 8) {
            if (!is_silent(out_frame_buf, HDA_FRAMES))
                FAIL("stop/restart: nonzero lead block %d", k);
        } else {
            long at = (long)(k - 8) * HDA_FRAMES;
            check_signal_block(out_frame_buf, "stop/restart before stop", at, (int)at, -1);
            if (failures)
                return;
        }
    }
    stop_stream();
    u32 lpib = rd(OUT + 4, 4);
    for (int k = 0; k < 5; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        if (!is_silent(out_frame_buf, HDA_FRAMES))
            FAIL("stop/restart: nonzero audio while stopped (block %d)", k);
        if (rd(OUT + 4, 4) != lpib)
            FAIL("stop/restart: LPIB moved while stopped");
    }
    fill_ring(RING, RF, 0); // guest refills its ring for the new stream
    begin_stream(0x11, 5, ds, RF); // reset and start a fresh stream
    pos = 0;
    consumed = 0;
    for (int k = 0; k < 40; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        produce(OUT, RF, &pos, &consumed);
        if (k < 8) {
            if (!is_silent(out_frame_buf, HDA_FRAMES))
                FAIL("stop/restart: old or startup audio after restart (block %d)", k);
        } else {
            long at = (long)(k - 8) * HDA_FRAMES;
            check_signal_block(out_frame_buf, "stop/restart after restart", at, (int)at, -1);
            if (failures)
                return;
        }
    }
}

static void test_rate(int fmt, int hz) {
    reset_controller();
    enum { RF = 4096 };
    int ds[] = {500, 900, 300, 1200, 1196};
    fill_ring(RING, RF, 0);
    begin_stream(fmt, 5, ds, RF);
    u32 pos = 0, prev_block[2 * HDA_FRAMES] = {0};
    u64 consumed = 0;
    long long acc = 0;
    const long long num = 240ll * hz * 4; // 5 ms of input frames, in quarter-frames
    const long long den = 48000ll * 4;
    int blocks = 60;
    int prev_l = 0, prev_r = 0, have = 0;
    for (int k = 0; k < blocks; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        u32 got = produce(OUT, RF, &pos, &consumed);
        acc += num;
        long long want = acc / den;
        acc %= den;
        if (got != (u32)want)
            FAIL("rate %d Hz: block %d DMA took %u input frames, expected %lld", hz, k, got, want);
        const s16 *s = (const s16 *)(const void *)out_frame_buf;
        if (k < 8) {
            if (!is_silent(out_frame_buf, HDA_FRAMES))
                FAIL("rate %d Hz: nonzero startup block %d", hz, k);
            continue;
        }
        if (is_silent(out_frame_buf, HDA_FRAMES))
            FAIL("rate %d Hz: silent block %d", hz, k);
        if (!memcmp(prev_block, out_frame_buf, sizeof prev_block))
            FAIL("rate %d Hz: repeated block %d", hz, k);
        memcpy(prev_block, out_frame_buf, sizeof prev_block);
        if (k == 8) { // a non-48 kHz stream starts with its interpolator ramping from zero
            prev_l = s[2 * (HDA_FRAMES - 1)], prev_r = s[2 * (HDA_FRAMES - 1) + 1], have = 1;
            continue;
        }
        for (int j = 0; j < HDA_FRAMES; j++) {
            int l = s[2 * j], r = s[2 * j + 1];
            if (have && (abs(l - prev_l) > 1200 || abs(r - prev_r) > 1200))
                FAIL("rate %d Hz: click in block %d frame %d: step %d,%d", hz, k, j, l - prev_l, r - prev_r);
            prev_l = l, prev_r = r, have = 1;
        }
    }
    if (consumed < 2 * RF)
        fail("rate %d Hz: only %llu input frames consumed; ring did not wrap twice", hz, (unsigned long long)consumed);
}

static void test_sample_rates(void) {
    test_rate(0x11, 48000);
    test_rate(0x4011, 44100);
    test_rate(0x0811, 96000);
    test_rate(0x4811, 88200);
}

static void test_rate_32k(void) {
    test_rate(0x0a11, 32000); // format the codec advertises: 48 kHz * 2 / 3
}

static void test_rate_change(void) {
    enum { RF = 4096 };
    int ds[] = {500, 900, 300, 1200, 1196};
    reset_controller();
    fill_ring(RING, RF, 0);
    begin_stream(0x11, 5, ds, RF);
    u32 pos = 0;
    u64 consumed = 0;
    for (int k = 0; k < 20; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        produce(OUT, RF, &pos, &consumed);
    }
    stop_stream();
    fill_ring(RING, RF, 0);
    begin_stream(0x4011, 5, ds, RF); // reconfigure the same output stream: 44.1 kHz
    pos = 0;
    consumed = 0;
    long long acc = 0;
    const long long num = 240ll * 44100 * 4, den = 48000ll * 4;
    int prev_l = 0, prev_r = 0, have = 0;
    u32 prev_block[2 * HDA_FRAMES] = {0};
    for (int k = 0; k < 30; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        u32 got = produce(OUT, RF, &pos, &consumed);
        acc += num;
        long long want = acc / den;
        acc %= den;
        if (got != (u32)want)
            FAIL("rate change to 44.1 kHz: block %d DMA took %u frames, expected %lld", k, got, want);
        const s16 *s = (const s16 *)(const void *)out_frame_buf;
        if (k < 8) {
            if (!is_silent(out_frame_buf, HDA_FRAMES))
                FAIL("rate change: old or startup block %d after restart", k);
            continue;
        }
        if (is_silent(out_frame_buf, HDA_FRAMES))
            FAIL("rate change: silent block %d", k);
        if (!memcmp(prev_block, out_frame_buf, sizeof prev_block))
            FAIL("rate change: repeated block %d", k);
        memcpy(prev_block, out_frame_buf, sizeof prev_block);
        if (k == 8) {
            prev_l = s[2 * (HDA_FRAMES - 1)], prev_r = s[2 * (HDA_FRAMES - 1) + 1], have = 1;
            continue;
        }
        for (int j = 0; j < HDA_FRAMES; j++) {
            int l = s[2 * j], r = s[2 * j + 1];
            if (have && (abs(l - prev_l) > 1200 || abs(r - prev_r) > 1200))
                FAIL("rate change: click in block %d frame %d: step %d,%d", k, j, l - prev_l, r - prev_r);
            prev_l = l, prev_r = r, have = 1;
        }
    }
}

static void test_bdl_wrap(int nd) {
    enum { PER = 8 };
    int ds[300], RF = nd * PER;
    assert(nd >= 1 && nd <= 300);
    for (int i = 0; i < nd; i++)
        ds[i] = PER;
    reset_controller();
    fill_ring(RING, RF, 0);
    begin_stream(0x11, nd, ds, RF);
    u32 pos = 0;
    u64 consumed = 0;
    for (int k = 0; k < 30; k++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        produce(OUT, (u64)RF, &pos, &consumed);
        if (k < 8) {
            if (!is_silent(out_frame_buf, HDA_FRAMES))
                FAIL("BDL wrap: nonzero startup block %d", k);
        } else {
            long at = (long)(k - 8) * HDA_FRAMES;
            check_signal_block(out_frame_buf, "BDL wrap", at, (int)at, -1);
            if (failures)
                return;
        }
    }
}

static void test_runtime_mute(void) {
    reset_controller();
    enum { RF = 4096 };
    int ds[] = {500, 900, 300, 1200, 1196};
    fill_ring(RING, RF, 0);
    begin_stream(0x11, 5, ds, RF);
    u32 pos = 0;
    u64 consumed = 0;
    atomic_store(&audio_muted, 0);
    int blk = 0;
    for (; blk < 8; blk++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        if (produce(OUT, RF, &pos, &consumed) != HDA_FRAMES) {
            atomic_store(&audio_muted, 0);
            FAIL("runtime mute: lead block %d DMA rate", blk);
        }
    }
    atomic_store(&audio_muted, 1);
    u64 muted_from = consumed;
    for (int k = 0; k < 12; k++, blk++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        u32 got = produce(OUT, RF, &pos, &consumed);
        if (got != HDA_FRAMES) {
            atomic_store(&audio_muted, 0);
            FAIL("runtime mute: muted block %d DMA took %u frames, expected %d", k, got, HDA_FRAMES);
        }
        if (!is_silent(out_frame_buf, HDA_FRAMES)) {
            atomic_store(&audio_muted, 0);
            FAIL("runtime mute: muted block %d is not silent", k);
        }
    }
    if (consumed - muted_from != (u64)12 * HDA_FRAMES) {
        atomic_store(&audio_muted, 0);
        FAIL("runtime mute: DMA consumed %llu frames while muted, expected %d", (unsigned long long)(consumed - muted_from),
             12 * HDA_FRAMES);
    }
    atomic_store(&audio_muted, 0);
    for (int k = 0; k < 12; k++, blk++) {
        callback(out_frame_buf, HDA_FRAMES);
        hda_poll();
        if (produce(OUT, RF, &pos, &consumed) != HDA_FRAMES)
            FAIL("runtime mute: unmuted block %d DMA rate", k);
        long at = (long)(blk - 8) * HDA_FRAMES;
        check_signal_block(out_frame_buf, "runtime unmute", at, (int)at, -1);
        if (failures)
            return;
    }
    if (consumed != (u64)blk * HDA_FRAMES)
        fail("runtime mute: DMA consumed %llu frames over %d blocks, expected %llu", (unsigned long long)consumed, blk,
             (unsigned long long)blk * HDA_FRAMES);
}

int main(void) {
    unsetenv("HDA_TAP");
    atomic_store(&audio_muted, 0);
    void (*tests[])(void) = {test_48k_ring_and_late_writes, test_audio_callback_split, test_late_poll_gap,
                             test_stop_restart_gap, test_rate_change,  test_sample_rates, test_runtime_mute};
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        tests[i]();
        drain_audio();
    }
    test_bdl_wrap(64); // wraps a 64-entry BDL
    drain_audio();
    test_bdl_wrap(300); // wraps a BDL past the 16-bit LVI's low byte
    drain_audio();
    test_rate_32k(); // 48 kHz * 2 / 3, which an integer rate truncates
    drain_audio();
    if (failures) {
        fprintf(stderr, "AUDIO FAILED: %d checks\n", failures);
        return 1;
    }
    puts("AUDIO OK");
    return 0;
}
