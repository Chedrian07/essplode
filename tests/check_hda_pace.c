// SPDX-License-Identifier: GPL-3.0-only
// make build/check_hda_pace && build/check_hda_pace
// Tests the monotonic-clock HDA pacer with a fake host_ns() clock:
//   1. Nominal 5 ms pacing independent of CoreAudio callback timing (incl. 10 ms burst pulls)
//   2. +/-0.5% (+/-5000 ppm) rate correction tracking (+/-0.2%) and clamping (+/-0.8%)
//   3. Timer fallback after 50 ms without CoreAudio pulls (LPIB/DP/BDL IRQs keep advancing, samples dropped)
//      and clean recovery / re-prime when pulls resume
//   4. Stream started with no pulls ever (lid already closed)
//   5. Stop freezes pacing, and suspend/resume time jump does not jump LPIB or falsely trigger fallback
//   6. Buffers of two short periods, as low-latency programs get: every frame plays once, also when interrupts are served late
#include "../src/hda.h"
#include "../src/pc.h"
#include "../src/snap.h"
#include "../src/suspend.h"
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static u8 ram[65536];
static CPU c = {.ram = ram, .ramsize = sizeof ram};
static _Atomic u64 ns;
static int line;
static pthread_mutex_t pc_mu = PTHREAD_MUTEX_INITIALIZER;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void hda_irq(int on) { line = on; }
void pc_kick(void) {}
void pc_lock(void) { pthread_mutex_lock(&pc_mu); }
void pc_unlock(void) { pthread_mutex_unlock(&pc_mu); }
u64 host_ns(void) { return atomic_load_explicit(&ns, memory_order_relaxed); }

enum { IN = 128, OUT = 160, SIZE = 4096, BDL_PA = 0x3000, DP_PA = 0x4000, BUF_PA = 0x5000 };
static s16 wave[SIZE / 2], sink[HDA_FRAMES * 2];

static u32 rd(int a, int n) {
    u32 v = 0;
    hda_mmio(a, &v, n, 0);
    return v;
}
static void wr(int a, int n, u64 v) { hda_mmio(a, &v, n, 1); }
static u32 iverb(u32 v) {
    wr(0x60, 4, v);
    wr(0x68, 1, 1);
    return rd(0x64, 4);
}
static void setup_paced_out(int ioc_len) {
    ns = 1000000000ull; // start at 1.0 s uptime (nonzero, realistic)
    hda_reset(&c);
    hda_pace_enable(1);
    wr(8, 4, 1);        // GCTL: leave reset
    wr(0x20, 4, 0xc0000003); // INTCTL: global + both streams
    wr(0x70, 8, DP_PA | 1);  // position buffer enabled
    iverb(0x270610);         // codec stream tag = 1
    iverb(0x220011);         // 48 kHz 16-bit stereo
    struct { u64 pa; u32 len, flags; } bd[] = {
        {BUF_PA, (u32)ioc_len, 1},
        {BUF_PA + (u32)ioc_len, (u32)(SIZE - ioc_len), 0},
    };
    memcpy(ram + BDL_PA, bd, sizeof bd);
    memcpy(ram + BUF_PA, wave, SIZE);
    memset(ram + DP_PA, 0xaa, 16);
    wr(OUT, 1, 1);
    wr(OUT, 1, 0);
    wr(OUT + 24, 8, BDL_PA);
    wr(OUT + 8, 4, SIZE);
    wr(OUT + 12, 2, 1);
    wr(OUT + 18, 2, 0x11);
    wr(OUT + 2, 1, 0x10);
    wr(OUT, 1, 6); // RUN + IOCE
}
static int is_silent(const s16 *buf) {
    for (int k = 0; k < 2 * HDA_FRAMES; k++)
        if (buf[k]) return 0;
    return 1;
}
static void check_dp(u32 pos) {
    u32 mem, lpib = rd(OUT + 4, 4);
    memcpy(&mem, ram + DP_PA + 8, 4);
    if (lpib != pos || mem != pos) {
        fprintf(stderr, "check_dp FAIL: ns=%llu lpib=%u mem=%u want=%u\n", (unsigned long long)ns, lpib, mem, pos);
        abort();
    }
}

static void test_nominal_pacing(void) {
    setup_paced_out(1920);
    // Stream just started: next_due is initialized at ns + 5 ms; LPIB stays 0 before 5 ms.
    assert(rd(OUT + 4, 4) == 0);
    for (int ms = 1; ms < 5; ms++) {
        ns += 1000000ull;
        hda_poll();
        assert(rd(OUT + 4, 4) == 0);
    }
    // Pulls at odd sub-5ms times must not move LPIB either.
    hda_render(sink);
    assert(is_silent(sink));
    assert(rd(OUT + 4, 4) == 0);

    // First 8 blocks fill the 40 ms lead; LPIB advances strictly 960 bytes every 5 ms.
    int irqs = 0;
    for (int k = 1; k <= 8; k++) {
        ns += 1000000ull; // lands on exact 5 ms multiple
        hda_poll();
        check_dp((u32)((k * 960) % SIZE));
        if (rd(OUT + 3, 1) & 4) {
            irqs++;
            assert(line);
            wr(OUT + 3, 1, 4);
            assert(!line);
        }
        if (k < 8) {
            hda_render(sink);
            assert(is_silent(sink));
            ns += 4000000ull;
        }
    }
    assert(irqs >= 1);

    // Prime complete (depth == 8): subsequent blocks are bit-exact, corr stays 0 ppm, no gaps.
    u64 g0 = hda_gaps_total();
    for (int k = 0; k < 100; k++) {
        hda_render(sink);
        for (int j = 0; j < 2 * HDA_FRAMES; j++)
            assert(sink[j] == wave[(k * 2 * HDA_FRAMES + j) % (SIZE / 2)]);
        ns += 5000000ull;
        hda_poll();
        check_dp((u32)(((8 + k + 1) * 960) % SIZE));
        if (rd(OUT + 3, 1) & 4)
            wr(OUT + 3, 1, 4);
    }
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(st.paced == 1 && st.in_fallback == 0);
    assert(st.corr_ppm == 0 && st.corr_min_ppm == 0 && st.corr_max_ppm == 0);
    assert(st.fallback_entries == 0 && st.fallback_blocks == 0 && st.overflow_drops == 0);
    assert(hda_gaps_total() == g0);

    // Extra pull jitter (+/-1 ms) still does not shift LPIB off the monotonic clock.
    u32 pos_before = rd(OUT + 4, 4);
    hda_render(sink);
    assert(rd(OUT + 4, 4) == pos_before);
    ns += 4000000ull;
    hda_poll();
    assert(rd(OUT + 4, 4) == pos_before);
    ns += 1000000ull;
    hda_poll();
    assert(rd(OUT + 4, 4) == (pos_before + 960) % SIZE);
}

static void test_burst_pulls_10ms(void) {
    setup_paced_out(1920);
    u64 g0 = hda_gaps_total();
    u64 end_ns = ns + 5000000000ull; // 5 seconds
    u64 next_pull = ns + 10000000ull;
    while (ns < end_ns) {
        ns += 1000000ull;
        hda_poll();
        if (ns >= next_pull) {
            hda_render(sink);
            hda_render(sink);
            next_pull += 10000000ull;
        }
        if (rd(OUT + 3, 1) & 4)
            wr(OUT + 3, 1, 4);
    }
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(hda_gaps_total() == g0);
    assert(st.fallback_entries == 0 && st.overflow_drops == 0);
    assert(st.corr_min_ppm >= -5000 && st.corr_max_ppm <= 5000);
    assert(st.corr_ppm > -1500 && st.corr_ppm < 1500);
}

static void run_drift(double pull_ratio, int *out_corr, HdaPaceStat *out_st, u64 *out_period_ns, u64 *out_gaps) {
    setup_paced_out(1920);
    u64 g0 = hda_gaps_total();
    // Run 12 seconds of simulated time, stepping by 50 us so rate correction resolution is sub-0.1%.
    double pull_period = 5000000.0 / pull_ratio;
    double next_pull = (double)ns + pull_period;
    u64 start = ns;
    // Measure producer interval over the last 4 seconds after the loop settles.
    u64 measure_from = start + 8000000000ull;
    u64 blocks_at_measure = 0, time_at_measure = 0;
    while (ns < start + 12000000000ull) {
        ns += 50000ull;
        hda_poll();
        while ((double)ns >= next_pull) {
            hda_render(sink);
            next_pull += pull_period;
        }
        if (rd(OUT + 3, 1) & 4)
            wr(OUT + 3, 1, 4);
        if (!time_at_measure && ns >= measure_from) {
            HdaPaceStat tmp;
            hda_pace_stat(&tmp);
            blocks_at_measure = tmp.blocks_paced;
            time_at_measure = ns;
        }
    }
    hda_pace_stat(out_st);
    *out_corr = out_st->corr_ppm;
    *out_gaps = hda_gaps_total() - g0;
    u64 db = out_st->blocks_paced - blocks_at_measure;
    assert(db > 0);
    *out_period_ns = (ns - time_at_measure) / db;
}

static void test_rate_correction_and_clamp(void) {
    int corr;
    HdaPaceStat st;
    u64 period, gaps;

    // Gentle +0.2% (+2000 ppm) fast consumer: tracks positive without hitting clamp, no dropouts/overflow.
    run_drift(1.002, &corr, &st, &period, &gaps);
    assert(st.corr_min_ppm >= -5000 && st.corr_max_ppm <= 5000);
    assert(corr > 1000 && corr < 3500);
    assert(gaps == 0 && st.overflow_drops == 0 && st.fallback_entries == 0);
    assert(period > 4980000 && period < 4998000);

    // Gentle -0.2% (-2000 ppm) slow consumer: tracks negative without hitting clamp, no dropouts/overflow.
    run_drift(0.998, &corr, &st, &period, &gaps);
    assert(st.corr_min_ppm >= -5000 && st.corr_max_ppm <= 5000);
    assert(corr < -1000 && corr > -3500);
    assert(gaps == 0 && st.overflow_drops == 0 && st.fallback_entries == 0);
    assert(period > 5002000 && period < 5020000);

    // Extreme +0.8% fast consumer: clamps strictly at +5000 ppm (+0.5%), period ~= 5 ms / 1.005 = 4,975,124 ns.
    run_drift(1.008, &corr, &st, &period, &gaps);
    assert(corr == 5000);
    assert(st.corr_max_ppm == 5000 && st.corr_min_ppm >= -5000);
    assert(period >= 4974000 && period <= 4976500);
    assert(st.fallback_entries == 0);

    // Extreme -0.8% slow consumer: clamps strictly at -5000 ppm (-0.5%), period ~= 5 ms / 0.995 = 5,025,125 ns.
    run_drift(0.992, &corr, &st, &period, &gaps);
    assert(corr == -5000);
    assert(st.corr_min_ppm == -5000 && st.corr_max_ppm <= 5000);
    assert(period >= 5023500 && period <= 5026500);
    assert(st.overflow_drops > 0 && st.fallback_entries == 0);
}

static void test_fallback_and_recovery(void) {
    setup_paced_out(1024);
    // Warm up for 200 ms with normal pulls.
    for (int k = 0; k < 40; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
        if (rd(OUT + 3, 1) & 4)
            wr(OUT + 3, 1, 4);
    }
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(st.in_fallback == 0 && st.fallback_entries == 0 && st.fallback_blocks == 0);

    // Stop calling hda_render() (simulate lid closed / audio device gone).
    // At 45 ms since last pull, fallback must not trigger yet.
    for (int k = 0; k < 9; k++) {
        ns += 5000000ull;
        hda_poll();
        if (rd(OUT + 3, 1) & 4)
            wr(OUT + 3, 1, 4);
    }
    hda_pace_stat(&st);
    assert(st.in_fallback == 0 && st.fallback_entries == 0);

    // Step into fallback (past 50 ms since last pull); the ring may have slowed slightly before fallback,
    // so step by 5 ms + 5 ms to ensure we are cleanly inside fallback at nominal rate (corr == 0).
    ns += 5000000ull;
    hda_poll();
    if (rd(OUT + 3, 1) & 4)
        wr(OUT + 3, 1, 4);
    hda_pace_stat(&st);
    assert(st.in_fallback == 1 && st.fallback_entries == 1 && st.corr_ppm == 0);
    // Align to the next block that actually advances during fallback (since pre-fallback corr < 0
    // may have nudged next_due a few microseconds past the 5.000 ms grid).
    u32 pos0 = rd(OUT + 4, 4);
    while (rd(OUT + 4, 4) == pos0) {
        ns += 10000ull;
        hda_poll();
    }
    if (rd(OUT + 3, 1) & 4)
        wr(OUT + 3, 1, 4);
    hda_pace_stat(&st);
    u64 fb0 = st.fallback_blocks;

    // Advance 2 more seconds (400 blocks) with zero pulls: LPIB, DP, and BDL IRQs must keep advancing
    // at exact 5.000 ms nominal cadence.
    u32 pos = rd(OUT + 4, 4);
    int irqs = 0;
    for (int k = 0; k < 400; k++) {
        ns += 5000000ull;
        hda_poll();
        pos = (pos + 960) % SIZE;
        check_dp(pos);
        if (rd(OUT + 3, 1) & 4) {
            irqs++;
            assert(line);
            wr(OUT + 3, 1, 4);
            assert(!line);
        }
    }
    assert(irqs >= 90); // ~400 * 960 / 4096 = ~93 descriptor completions
    hda_pace_stat(&st);
    assert(st.in_fallback == 1);
    assert(st.fallback_entries == 1);
    assert(st.fallback_blocks == fb0 + 400);
    assert(st.corr_ppm == 0); // nominal rate during fallback

    // Lid opens / CoreAudio resumes pulling: the very first pull must be silent (no stale pre-fallback audio)
    // and must drain the frozen ring so recovery starts with full headroom (zero overflow drops).
    hda_render(sink);
    assert(is_silent(sink));
    hda_pace_stat(&st);
    assert(st.depth == 0);
    ns += 5000000ull;
    hda_poll();
    hda_pace_stat(&st);
    assert(st.in_fallback == 0 && st.overflow_drops == 0);
    // Re-primes silently up to 8 blocks (1 just pushed + 7 more below), then the very next pull is live audio.
    u64 g0 = hda_gaps_total();
    for (int k = 0; k < 7; k++) {
        hda_render(sink);
        assert(is_silent(sink));
        ns += 5000000ull;
        hda_poll();
    }
    hda_render(sink);
    assert(!is_silent(sink));
    hda_pace_stat(&st);
    assert(st.overflow_drops == 0);
    for (int k = 0; k < 19; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
        assert(!is_silent(sink));
    }
    hda_pace_stat(&st);
    assert(st.overflow_drops == 0);
    assert(hda_gaps_total() == g0);

    // Second outage increments fallback_entries to 2; recover with 10 ms burst pulls and confirm zero overflow.
    for (int k = 0; k < 20; k++) {
        ns += 5000000ull;
        hda_poll();
    }
    hda_pace_stat(&st);
    assert(st.in_fallback == 1 && st.fallback_entries == 2 && st.fallback_blocks > fb0 + 400);
    hda_render(sink);
    hda_render(sink);
    assert(is_silent(sink));
    hda_pace_stat(&st);
    assert(st.depth == 0);
    int heard = 0;
    for (int k = 1; k <= 30; k++) {
        ns += 5000000ull;
        hda_poll();
        if (k % 2 == 0) {
            hda_render(sink);
            if (!is_silent(sink)) heard = 1;
            hda_render(sink);
            if (!is_silent(sink)) heard = 1;
        }
    }
    hda_pace_stat(&st);
    assert(st.in_fallback == 0 && st.overflow_drops == 0 && heard);
}

static void test_start_in_fallback(void) {
    setup_paced_out(1024);
    // No hda_render() calls ever made.
    int irqs = 0;
    for (int k = 1; k <= 100; k++) { // 500 ms
        ns += 5000000ull;
        hda_poll();
        check_dp((u32)((k * 960) % SIZE));
        if (rd(OUT + 3, 1) & 4) {
            irqs++;
            wr(OUT + 3, 1, 4);
        }
    }
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(st.in_fallback == 1 && st.fallback_entries == 1);
    assert(st.fallback_blocks == 91); // first 9 ticks (5..45 ms) buffered; ticks 10..100 (50..500 ms) dropped
    assert(irqs >= 20);
}

static void test_stop_and_suspend(void) {
    setup_paced_out(1920);
    for (int k = 0; k < 20; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
        if (rd(OUT + 3, 1) & 4)
            wr(OUT + 3, 1, 4);
    }
    // Stopping freezes LPIB and stops the pacer.
    wr(OUT, 1, 0);
    u32 stopped_pos = rd(OUT + 4, 4);
    HdaPaceStat before, after;
    hda_pace_stat(&before);
    ns += 1000000000ull;
    hda_poll();
    hda_pace_stat(&after);
    assert(rd(OUT + 4, 4) == stopped_pos && after.blocks_paced == before.blocks_paced);

    // Restart, save snapshot, jump clock by 10 s, restore: LPIB must not jump and fallback must not fire immediately.
    wr(OUT, 1, 6);
    for (int k = 0; k < 10; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
    }
    u32 saved_pos = rd(OUT + 4, 4);
    char p[] = "/tmp/check_hda_paceXXXXXX";
    int fd = mkstemp(p);
    assert(fd >= 0);
    close(fd);
    Snap *s = snap_create(p);
    assert(s);
    snap_clock = host_ns();
    hda_save(s);
    assert(!snap_close(s));

    ns += 10000000000ull; // 10 s pass while suspended
    s = snap_open(p);
    assert(s);
    snap_clock = host_ns();
    hda_load(s);
    assert(!snap_close(s));
    unlink(p);

    assert(rd(OUT + 4, 4) == saved_pos);
    ns += 5000000ull;
    hda_poll();
    hda_pace_stat(&after);
    assert(after.in_fallback == 0);
    assert(rd(OUT + 4, 4) == (saved_pos + 960) % SIZE);
}

static void setup_in_stream(void) {
    struct { u64 pa; u32 len, flags; } bd[] = {{0x7000, SIZE, 0}};
    memcpy(ram + 0x3100, bd, sizeof bd);
    wr(IN, 1, 1);
    wr(IN, 1, 0);
    wr(IN + 24, 8, 0x3100);
    wr(IN + 8, 4, SIZE);
    wr(IN + 12, 2, 0);
    wr(IN + 18, 2, 0x11);
    wr(IN + 2, 1, 0x20);
    wr(IN, 1, 2); // RUN
}

static void test_out_stop_resets_corr_for_in(void) {
    setup_paced_out(1920);
    setup_in_stream();
    // Run OUT faster than the consumer pulls so corr_ppm moves strongly negative.
    u64 start = host_ns();
    u64 next_pull = start + 6000000ull;
    while (host_ns() < start + 150000000ull) {
        ns += 1000000ull;
        hda_poll();
        if (host_ns() >= next_pull) {
            hda_render(sink);
            next_pull += 6000000ull;
        }
    }
    // Wait until a nonzero negative correction is established (before fallback).
    for (int k = 0; k < 8; k++) {
        hda_render(sink);
        ns += 5000000ull;
        hda_poll();
    }
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(st.corr_ppm < 0);

    // Stop OUT while IN stays active: corr_ppm must reset to 0 immediately.
    wr(OUT, 1, 0);
    hda_pace_stat(&st);
    assert(st.corr_ppm == 0);

    // Align to the next IN tick, then verify IN runs at exact 5.000 ms nominal cadence.
    u32 in0 = rd(IN + 4, 4);
    while (rd(IN + 4, 4) == in0) {
        ns += 10000ull;
        hda_poll();
    }
    u32 pos = rd(IN + 4, 4);
    for (int k = 0; k < 40; k++) {
        ns += 5000000ull;
        hda_poll();
        pos = (pos + 960) % SIZE;
        assert(rd(IN + 4, 4) == pos);
    }
    hda_pace_stat(&st);
    assert(st.corr_ppm == 0);
    wr(IN, 1, 0);
}

static void test_live_pause_no_fallback(void) {
    setup_paced_out(1920);
    for (int k = 0; k < 40; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
        if (rd(OUT + 3, 1) & 4)
            wr(OUT + 3, 1, 4);
    }
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(st.in_fallback == 0 && st.fallback_entries == 0 && st.overflow_drops == 0);

    // Simulate a live snapshot save pausing output_mu for 200 ms (> 50 ms fallback threshold).
    hda_pause_output(1);
    ns += 200000000ull;
    hda_pause_output(0);
    ns += 5000000ull;
    hda_poll();
    hda_pace_stat(&st);
    assert(st.in_fallback == 0 && st.fallback_entries == 0 && st.overflow_drops == 0);
    hda_render(sink);
    assert(!is_silent(sink)); // no spurious re-prime silence

    // Conversely, if already in fallback during a save, unpausing must stay in fallback.
    for (int k = 0; k < 12; k++) {
        ns += 5000000ull;
        hda_poll();
    }
    hda_pace_stat(&st);
    assert(st.in_fallback == 1 && st.fallback_entries == 1);
    hda_pause_output(1);
    ns += 100000000ull;
    hda_pause_output(0);
    ns += 5000000ull;
    hda_poll();
    hda_pace_stat(&st);
    assert(st.in_fallback == 1 && st.fallback_entries == 1);
}

static _Atomic int race_stop;
static _Atomic u64 race_seq;
static void *race_consumer(void *arg) {
    (void)arg;
    s16 buf[HDA_FRAMES * 2];
    u64 seen = 0;
    while (!atomic_load_explicit(&race_stop, memory_order_acquire)) {
        u64 cur = atomic_load_explicit(&race_seq, memory_order_acquire);
        if (cur == seen) {
            sched_yield();
            continue;
        }
        seen = cur;
        hda_render(buf);
    }
    return 0;
}

static void test_priming_race(void) {
    // Part 1 (deterministic): restarting OUT while IN stays active must always prime 8 silent blocks.
    setup_paced_out(1920);
    setup_in_stream();
    for (int k = 0; k < 20; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
    }
    wr(OUT, 1, 0);
    wr(OUT, 1, 6);
    for (int k = 0; k < 7; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
        assert(is_silent(sink));
    }
    ns += 5000000ull;
    hda_poll();
    hda_render(sink);
    assert(!is_silent(sink));
    wr(IN, 1, 0);

    // Part 2 (concurrent under TSan): consumer calls hda_render() right as producer hits
    // PACE_TARGET (8 blocks) and rapidly stops/restarts OUT without holding output_mu.
    setup_paced_out(1920);
    atomic_store_explicit(&race_stop, 0, memory_order_release);
    atomic_store_explicit(&race_seq, 0, memory_order_release);
    pthread_t th;
    assert(pthread_create(&th, 0, race_consumer, 0) == 0);
    for (int iter = 0; iter < 400; iter++) {
        pc_lock();
        wr(OUT, 1, 0);
        wr(OUT, 1, 6);
        atomic_fetch_add_explicit(&race_seq, 1, memory_order_release);
        for (int k = 0; k < 9; k++) {
            atomic_fetch_add_explicit(&ns, 5000000ull, memory_order_relaxed);
            hda_poll();
            atomic_fetch_add_explicit(&race_seq, 1, memory_order_release);
            if (rd(OUT + 3, 1) & 4)
                wr(OUT + 3, 1, 4);
        }
        pc_unlock();
    }
    atomic_store_explicit(&race_stop, 1, memory_order_release);
    pthread_join(th, 0);
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(st.corr_min_ppm >= -5000 && st.corr_max_ppm <= 5000);
}

// A guest with a buffer of two periods, as Windows has when a program asks for low latency: each interrupt makes it fill one
// period, `delay` later. What comes out must be what it wrote: nothing twice and nothing left out, in real time.
static void run_small(int period, u64 delay, int late_every, u64 late) {
    enum { STEP = 50000, SECONDS = 4 };
    ns = 1000000000ull;
    hda_reset(&c);
    hda_pace_enable(1);
    wr(8, 4, 1);
    wr(0x20, 4, 0xc0000003);
    wr(0x70, 8, DP_PA | 1);
    iverb(0x270610);
    iverb(0x220011);
    struct { u64 pa; u32 len, flags; } bd[2] = {{BUF_PA, (u32)period * 4, 1}, {BUF_PA + (u32)period * 4, (u32)period * 4, 1}};
    memcpy(ram + BDL_PA, bd, sizeof bd);
    int next = 1, half = 0; // frame number to write next (left channel; right is its upper bits), period to write next
    s16 *buf = (s16 *)(void *)(ram + BUF_PA);
#define FILL() do { for (int k = 0; k < period; k++, next++) \
        buf[2 * (half * period + k)] = (s16)(next & 0x7fff), buf[2 * (half * period + k) + 1] = (s16)(next >> 15); half ^= 1; } while (0)
    FILL();
    FILL();
    wr(OUT, 1, 1), wr(OUT, 1, 0);
    wr(OUT + 24, 8, BDL_PA), wr(OUT + 8, 4, (u32)period * 8), wr(OUT + 12, 2, 1), wr(OUT + 18, 2, 0x11), wr(OUT + 2, 1, 0x10);
    wr(OUT, 1, 6);
    u64 t0 = ns, pull = ns + 5000000, serve = 0, fill = 0;
    int irqs = 0, want = 0, twice = 0, lost = 0, gaps = 0, got = 0;
    for (; ns - t0 < SECONDS * 1000000000ull; ns += STEP) {
        hda_poll();
        if (line && !serve) serve = ns + (late_every && ++irqs % late_every == 0 ? late : 100000);
        if (serve && ns >= serve) { // the interrupt handler: acknowledge, then wake whoever fills the buffer
            assert(rd(OUT + 3, 1) & 4);
            wr(OUT + 3, 1, 4), serve = 0;
            if (fill) lost++; // woken twice before it ran: it runs once
            fill = ns + delay;
        }
        if (fill && ns >= fill) {
            FILL();
            fill = 0;
        }
        if (ns >= pull) {
            pull += 5000000;
            hda_render(sink);
            for (int k = 0; k < HDA_FRAMES; k++) {
                int v = (u16_)sink[2 * k] | (int)(u16_)sink[2 * k + 1] << 15;
                if (!v) { gaps += want > 0; continue; }
                if (want && v < want) twice++;
                if (want && v > want) lost += v - want;
                if (v >= want) want = v + 1;
                got++;
            }
        }
    }
#undef FILL
    int full = SECONDS * 48000 - 50 * 48; // all but the 40 ms lead and one block
    printf("period %3d, filled after %4.1f ms%s: %d of %d frames, %d twice, %d lost, %d silent\n", period, (double)delay / 1e6,
           late_every ? ", interrupts late at times" : "", got, full, twice, lost, gaps);
    fflush(stdout);
    assert(!twice && !lost && !gaps && got >= full - 480 && got <= full + 480);
}
static void small_out(int entries, u32 len, u32 flags, u32 intctl) { // starts the output with that many equal entries
    wr(0x20, 4, intctl);
    struct { u64 pa; u32 len, flags; } bd;
    for (int k = 0; k < entries; k++) {
        bd.pa = BUF_PA + (u64)k * len, bd.len = len, bd.flags = flags;
        memcpy(ram + BDL_PA + 16 * k, &bd, 16);
    }
    wr(OUT, 1, 0), wr(OUT, 1, 1), wr(OUT, 1, 0);
    wr(OUT + 24, 8, BDL_PA), wr(OUT + 8, 4, (u32)entries * len), wr(OUT + 12, 2, (u32)entries - 1), wr(OUT + 18, 2, 0x11), wr(OUT + 2, 1, 0x10);
    wr(OUT, 1, 6);
}
static void test_small_edges(void) {
    // A stream stopped in the middle of a block: the next one's first block holds only its own sound, from its first frame.
    setup_paced_out(1920);
    for (int k = 0; k < SIZE; k++) ram[BUF_PA + k] = 1;
    small_out(2, 512, 1, 0xc0000003);
    ns += 2700000;
    hda_poll();
    assert(rd(OUT + 4, 4) == 512); // one period, half a block
    small_out(2, 1920, 1, 0xc0000003);
    for (int k = 0; k < 9; k++) {
        ns += 5000000;
        hda_poll();
        wr(OUT + 3, 1, 4);
    }
    do hda_render(sink); while (is_silent(sink));
    for (int k = 0; k < 2 * HDA_FRAMES; k++) assert(sink[k] == 0x101);
    // Other rates, and entries that are odd, tiny or longer than the buffer: the clock keeps its pace and nothing is read past a block.
    static const struct { int entries; u32 len; u16_ fmt; } odd[] = {{2, 512, 0x4011}, {2, 512, 0x811}, {2, 1024, 0x811}, {8, 4, 0x11},
        {4, 16, 0x4011}, {3, 510, 0x11}, {40, 64, 0x4011}, {2, 130, 0x811}};
    for (unsigned k = 0; k < sizeof odd / sizeof *odd; k++)
        for (int cut = 0; cut < 2; cut++) {
            setup_paced_out(1920);
            small_out(odd[k].entries, odd[k].len, 1, 0xc0000003);
            wr(OUT, 1, 0);
            wr(OUT + 18, 2, odd[k].fmt), wr(OUT + 8, 4, (u32)odd[k].entries * odd[k].len - (cut ? 4 : 0));
            wr(OUT, 1, 6);
            for (int t = 0; t < 4000; t++) {
                ns += 250000, hda_poll();
                if (line) wr(OUT + 3, 1, 4);
            }
            if (odd[k].len >= 256) { // the smallest ones cannot be served in time by anyone
                HdaPaceStat st;
                hda_pace_stat(&st);
                assert(st.blocks_paced >= 190 && st.blocks_paced <= 201);
            }
        }
    // Input and output with different periods, and the output stopped while the input goes on.
    setup_paced_out(1920);
    small_out(2, 512, 1, 0xc0000003);
    struct { u64 pa; u32 len, flags; } in[2] = {{0x9000, 768, 1}, {0x9300, 768, 1}};
    memcpy(ram + 0x8000, in, sizeof in);
    wr(IN, 1, 1), wr(IN, 1, 0);
    wr(IN + 24, 8, 0x8000), wr(IN + 8, 4, 1536), wr(IN + 12, 2, 1), wr(IN + 18, 2, 0x11), wr(IN + 2, 1, 0x20);
    wr(IN, 1, 6);
    int ends[2] = {0};
    for (int t = 0; t < 4000; t++) {
        ns += 250000, hda_poll();
        for (int i = 0; i < 2; i++)
            if (rd(IN + 32 * i + 3, 1) & 4) ends[i]++, wr(IN + 32 * i + 3, 1, 4);
        if (t == 1999) wr(OUT, 1, 0);
    }
    assert(ends[0] >= 245 && ends[0] <= 251 && ends[1] >= 183 && ends[1] <= 188); // 1 s of 192 frames, half of one of 128
    // A guest that takes no interrupts and never acknowledges one is not waited for.
    for (int off = 0; off < 2; off++) {
        setup_paced_out(1920);
        small_out(2, 512, 1, off ? 0x80000001 : 3);
        for (int k = 0; k < 1000; k++) ns += 1000000, hda_poll();
        HdaPaceStat st;
        hda_pace_stat(&st);
        assert(st.blocks_paced >= 199 && st.blocks_paced <= 201);
    }
    // One that takes them and never acknowledges is waited for a little, and then the clock goes on.
    setup_paced_out(1920);
    small_out(2, 512, 1, 0xc0000003);
    for (int k = 0; k < 1000; k++) ns += 1000000, hda_poll();
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(st.blocks_paced >= 190 && st.blocks_paced <= 201);
}
static void test_small_buffers(void) {
    static const int period[] = {128, 144, 192, 240, 256, 384, 480};
    for (unsigned i = 0; i < sizeof period / sizeof *period; i++) {
        u64 len = (u64)period[i] * 1000000000 / 48000;
        run_small(period[i], 0, 0, 0);
        run_small(period[i], len / 2, 0, 0);
        if (period[i] < 480) // ordinary periods do not wait for the guest
            run_small(period[i], len / 4, 50, 8000000); // every 50th interrupt is served 8 ms late, longer than a small period
    }
}

static void run_large_buf(int frames) {
    setup_paced_out(1920);
    u64 period_ns = (u64)frames * 1000000000ull / 48000;
    u64 start = ns, next_cb = ns + period_ns;
    u32 rem = 0;
    int heard = 0, settled = 0;
    u64 gaps_after = 0, fb_after = 0;
    while (ns - start < 2000000000ull) {
        ns += 1000000ull;
        hda_poll();
        if (rd(OUT + 3, 1) & 4) wr(OUT + 3, 1, 4);
        if (ns >= next_cb) {
            next_cb += period_ns;
            int cb_audio = 0;
            hda_pull_size((u32)frames);
            for (int k = 0; k < frames;) {
                if (!rem) {
                    hda_render(sink);
                    if (!is_silent(sink)) cb_audio = 1;
                    rem = HDA_FRAMES;
                }
                int m = frames - k < (int)rem ? frames - k : (int)rem;
                k += m, rem -= (u32)m;
            }
            if (cb_audio) {
                heard++;
                if (!settled) {
                    settled = 1;
                    HdaPaceStat st;
                    hda_pace_stat(&st);
                    gaps_after = hda_gaps_total();
                    fb_after = st.fallback_entries;
                }
            }
        }
    }
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(heard >= 10);
    assert(hda_gaps_total() == gaps_after);
    assert(st.fallback_entries == fb_after);
    assert(st.in_fallback == 0);
}
static void test_large_device_buffer(void) {
    run_large_buf(2048); // > 1920 frames (9 blocks / 42.67 ms)
    run_large_buf(4096); // >= 50 ms fallback & > RING (18 blocks / 85.33 ms)
}
// A normal output that stalls for 45 ms and catches up with calls close together: no new priming, so sound goes on at once.
static void test_catch_up(void) {
    setup_paced_out(1920);
    for (int k = 0; k < 200; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_pull_size(HDA_FRAMES), hda_render(sink);
        if (rd(OUT + 3, 1) & 4) wr(OUT + 3, 1, 4);
    }
    for (int k = 0; k < 9; k++) {
        ns += 5000000ull;
        hda_poll();
        if (rd(OUT + 3, 1) & 4) wr(OUT + 3, 1, 4);
    }
    for (int k = 0; k < 10; k++) hda_pull_size(HDA_FRAMES), hda_render(sink);
    int silent = 0;
    for (int k = 0; k < 40; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_pull_size(HDA_FRAMES), hda_render(sink);
        if (rd(OUT + 3, 1) & 4) wr(OUT + 3, 1, 4);
        silent += is_silent(sink);
    }
    if (silent) printf("catch-up: %d silent blocks\n", silent);
    assert(!silent);
}
static void test_save_in_fallback(void) {
    setup_paced_out(1920);
    s16 *buf = (s16 *)(void *)(ram + BUF_PA);
    for (int k = 0; k < SIZE / 2; k++) buf[k] = 0x1111;
    for (int k = 0; k < 20; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
        if (rd(OUT + 3, 1) & 4) wr(OUT + 3, 1, 4);
    }
    for (int k = 0; k < 12; k++) {
        ns += 5000000ull;
        hda_poll();
        if (rd(OUT + 3, 1) & 4) wr(OUT + 3, 1, 4);
    }
    HdaPaceStat st;
    hda_pace_stat(&st);
    assert(st.in_fallback == 1);
    for (int k = 0; k < SIZE / 2; k++) buf[k] = 0x2222;
    for (int k = 0; k < 20; k++) {
        ns += 5000000ull;
        hda_poll();
        if (rd(OUT + 3, 1) & 4) wr(OUT + 3, 1, 4);
    }
    char p[] = "/tmp/check_hda_fbXXXXXX";
    int fd = mkstemp(p);
    assert(fd >= 0);
    close(fd);
    Snap *s = snap_create(p);
    assert(s);
    snap_clock = host_ns();
    hda_save(s);
    assert(!snap_close(s));
    s = snap_open(p);
    assert(s);
    snap_clock = host_ns();
    hda_load(s);
    assert(!snap_close(s));
    unlink(p);
    int saw_b = 0;
    for (int k = 0; k < 20; k++) {
        ns += 5000000ull;
        hda_poll();
        hda_render(sink);
        if (rd(OUT + 3, 1) & 4) wr(OUT + 3, 1, 4);
        if (!is_silent(sink)) {
            assert(sink[0] == 0x2222);
            saw_b = 1;
        }
    }
    assert(saw_b);
}

int main(void) {
    for (int k = 0; k < SIZE / 4; k++)
        wave[2 * k] = (s16)(16000 * sin(k * 2 * M_PI / 32)), wave[2 * k + 1] = -wave[2 * k];
    test_nominal_pacing();
    test_burst_pulls_10ms();
    test_rate_correction_and_clamp();
    test_fallback_and_recovery();
    test_start_in_fallback();
    test_stop_and_suspend();
    test_out_stop_resets_corr_for_in();
    test_live_pause_no_fallback();
    test_priming_race();
    test_small_buffers();
    test_small_edges();
    test_large_device_buffer();
    test_catch_up();
    test_save_in_fallback();
    puts("HDA PACE OK");
    return 0;
}
