// SPDX-License-Identifier: GPL-3.0-only
// Intel High Definition Audio 1.0a. One audio function group, a DAC and a rear line out.
#include "hda.h"
#include "pc.h"
#include "snap.h"
#include <dispatch/dispatch.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static _Atomic int log_; // HDA_LOG=1: what the driver asks for
#define LOG(...) (log_ ? (void)fprintf(stderr, "hda: " __VA_ARGS__) : (void)0)

typedef struct {
    u8 amp[2], pin, tag, power, unsol, unsol_pin;
    u16 fmt;
    int gain[2];
} Codec;
typedef struct {
    u16 fmt;
    u8 amp[2], pin, tag, unsol;
    int gain[2];
} Adc;
int hda_xp, hda_mic, hda_vista;
static Codec codec;
static Adc adc;
static void amp(int ch, u8 v) { // 0..64, 1 dB steps, or for XP an AD1983's 0..31, 1.5 dB steps
    codec.amp[ch] = v;
    int top = hda_xp ? 31 : 64;
    codec.gain[ch] = v & 128 ? 0 : v >= top ? 32768 : 32768 * pow(10, (v - top) * (hda_xp ? 1.5 : 1) / 20.);
}
/* 1 dB steps up to +6 dB: 0..70, 64 is 0 dB, where Windows 7 and later start. Vista starts at half of the range,
 * so it gets a short one, 0..12, with 0 dB in the middle. */
static u8 adc_unity(void) { return hda_vista ? 6 : 64; }
static void adc_amp(int ch, u8 v) {
    adc.amp[ch] = v;
    int up = (v > adc_unity() + 6 ? adc_unity() + 6 : v) - adc_unity();
    adc.gain[ch] = v & 128 ? 0 : !up ? 32768 : 32768 * pow(10, up / 20.);
}
static void codec_reset(void) {
    codec = (Codec){.pin = 0x40, .fmt = 0x11};
    adc = (Adc){.pin = 0x20, .fmt = 0x11};
    amp(0, hda_xp ? 31 : 64), amp(1, hda_xp ? 31 : 64);
    adc_amp(0, adc_unity()), adc_amp(1, adc_unity());
}
static u32 param(int nid, u8 p) {
    switch (nid) {
    case 0:
        if (!p) return 0x1af40001;
        if (p == 2) return 0x00100100;
        if (p == 4) return 0x10001;
        break;
    case 1:
        switch (p) {
        case 4: return hda_mic ? 0x20004 : 0x20002;
        case 5: return 1;
        case 8: return 0x00000001;
        case 10: return 0x20040; // 16-bit, 48 kHz only: Windows mixes and resamples to it (well), the Mac gets it as is; a forced rate goes through the windowed-sinc resampler in tick()
        case 11: return 1;
        case 15: return 9;
        case 18: return 0x80034040;
        }
        break;
    case 2:
        if (p == 9) return 0x0000001d; // stereo, output amplifier; formats and amplifier of its own
        if (p == 10 || p == 11 || p == 18) return param(1, p);
        break;
    case 3:
        if (p == 9) return 0x00400101;
        if (p == 12) return 0x10;
        if (p == 14) return 1;
        break;
    case 4:
        if (!hda_mic) break;
        if (p == 9) return 0x10011b; // audio input, connection list, own formats and input amplifier, stereo
        if (p == 10 || p == 11) return param(1, p);
        if (p == 13) return hda_vista ? 0x80030c06 : 0x80034640;
        if (p == 14) return 1;
        break;
    case 5:
        if (!hda_mic) break;
        if (p == 9) return 0x400001;
        if (p == 12) return 0x20; // input
        break;
    }
    return 0;
}
static u32 verb_std(u32 v) {
    int nid = v >> 20 & 255, op = v >> 8 & 4095;
    u8 data = v;
    if (v >> 28) return ~0u;
    if (op == 0xf00) return param(nid, data);
    if (nid == 1)
        switch (op) {
        case 0xf20: return 0x1af41100;
        case 0x705: codec.power = data & 3; break;
        case 0xf05: return codec.power * 17;
        case 0x708: codec.unsol = data; break; // unsolicited responses: enable bit 7, tag in bits 6..0
        case 0xf08: return codec.unsol;
        case 0x7ff: codec_reset(); break;
        }
    if (nid == 2) {
        switch (op >> 8) {
        case 2: codec.fmt = v; break;
        case 10: return codec.fmt;
        case 3:
            if (v & 0x8000) {
                if (v & 0x2000) amp(0, data);
                if (v & 0x1000) amp(1, data);
            }
            break;
        case 11: return codec.amp[!(v & 0x2000)];
        }
        if (op == 0x706) codec.tag = data;
        if (op == 0xf06) return codec.tag;
    }
    if (nid == 3)
        switch (op) {
        case 0xf02: return data ? 0 : 2;
        case 0xf1c: return 0x01014110; // green 1/8" jack, no presence detect
        case 0x707: codec.pin = data; break;
        case 0xf07: return codec.pin;
        case 0x708: codec.unsol_pin = data; break;
        case 0xf08: return codec.unsol_pin;
        }
    if (hda_mic && nid == 4) {
        switch (op >> 8) {
        case 2: adc.fmt = v; break;
        case 10: return adc.fmt;
        case 3:
            if ((v & 0x4f00) == 0x4000) {
                if (v & 0x2000) adc_amp(0, data);
                if (v & 0x1000) adc_amp(1, data);
            }
            break;
        case 11: return v & 0x800f ? 0 : adc.amp[!(v & 0x2000)];
        }
        if (op == 0x706) adc.tag = data;
        if (op == 0xf06) return adc.tag;
        if (op == 0xf02) return data ? 0 : 5;
    }
    if (hda_mic && nid == 5)
        switch (op) {
        case 0xf1c: return 0x01a19120; // pink 1/8" rear jack, mic, no presence detect, its own association
        case 0x707: adc.pin = data; break;
        case 0xf07: return adc.pin;
        case 0x708: adc.unsol = data; break;
        case 0xf08: return adc.unsol;
        }
    return 0;
}

/* The same codec laid out as an AD1983. XP's driver (hdaudio.sys) knows a few codecs by ID and takes their nodes as given:
   here a DAC at 3, the line out at 5, which has the volume, and the headphones at 6, which are not connected but must have
   a volume of their own, or the driver starts without offering any device. */
static u32 verb_xp(u32 v) {
    int nid = v >> 20 & 255, op = v >> 8 & 4095;
    u8 data = v;
    u32 on2 = (v & 0xfffff) | 2 << 20, on3 = (v & 0xfffff) | 3 << 20; // the nodes above that do the work
    if (op == 0xf00) {
        if (!nid && !data) return 0x11d41983;
        if (nid == 1 && data == 4) return 0x30004;
        if (data == 9) return nid == 3 ? 0x11 : nid == 4 ? 0xf00000 : nid == 5 || nid == 6 ? 0x40010d : 0;
        if ((nid == 5 || nid == 6) && data == 18) return 0x80051f1f;
        return nid < 2 ? param(nid, data) : nid == 3 ? (data == 18 ? 0 : param(2, data)) : nid == 5 || nid == 6 ? param(3, data) : 0;
    }
    switch (nid) {
    case 1: return verb_std(v);
    case 3: return op >> 8 == 3 || op >> 8 == 11 ? 0 : verb_std(on2);
    case 5:
        if (op >> 8 == 3 || op >> 8 == 11) return verb_std(on2);
        return op == 0xf02 ? (data ? 0 : 3) : verb_std(on3);
    case 6: return op == 0xf02 ? (data ? 0 : 3) : op == 0xf1c ? 0x411111f0 : 0;
    }
    return 0;
}

static u32 verb(u32 v) {
    u32 x = hda_xp && !(v >> 28) ? verb_xp(v) : verb_std(v);
    LOG("verb %08x: %x\n", v, x);
    return x;
}

enum { GCTL = 8, WAKE = 12, STATE = 14, INTCTL = 32, INTSTS = 36, WALCLK = 48,
       CORB = 64, CWP = 72, CRP = 74, CCTL = 76, CSTS, CSIZE,
       RIRB = 80, RWP = 88, RINT = 90, RCTL = 92, RSTS, RSIZE,
       ICOI = 96, ICII = 100, ICIS = 104, DP = 112, IN = 128, OUT = 160 };
enum { RS_HALF = 24, RS_HIST = 128 }; // windowed-sinc resampler: sinc lobes per side, past input frames kept
typedef struct {
    u32 index, off, phase;
    s16 prev[2], cur[2];
    s16 hist[RS_HIST][2]; // input frames, hist[hhead] is cur
    u32 hhead;
} Stream;
static CPU *cpu;
static u8 r[192];
static Stream stream[2];
static u64 start;
static int responses;
#define R16(i) (*(u16_ *)(r + (i)))
#define R32(i) (*(u32_ *)(r + (i)))
#define R64(i) (*(u64_ *)(r + (i)))

static int dma(u64 a, void *b, int n, int wr) {
    if (!is_mem(cpu, a) || a + n - 1 < a || !is_mem(cpu, a + n - 1))
        return 0;
    if (wr) ram_write(cpu, a, b, n);
    else memcpy(b, cpu->ram + a, n);
    return 1;
}
static void irq(void) {
    u32 s = 0;
    if ((r[RSTS] & r[RCTL] & 5) || (r[CSTS] & r[CCTL] & 1) || (r[STATE] & r[WAKE]))
        s |= 1 << 30;
    for (int i = 0; i < 2; i++) {
        int d = IN + 32 * i;
        if (r[d + 3] & r[d] & 28)
            s |= 1 << i;
    }
    R32(INTSTS) = s | (s ? 1u << 31 : 0);
    hda_irq(!!((s & R32(INTCTL)) && (r[INTCTL + 3] & 128)));
}
static void commands(void) {
    if (!(r[CCTL] & 2) || !(r[RCTL] & 2) || r[CRP + 1])
        return;
    while (r[CRP] != r[CWP]) {
        u32 cmd;
        if (!dma(R64(CORB) + 4 * ++r[CRP], &cmd, 4, 0)) {
            r[CSTS] |= 1;
            break;
        }
        u64 reply = verb(cmd) | (u64)(cmd >> 28) << 32;
        u8 next = r[RWP] + 1;
        if (!dma(R64(RIRB) + 8 * next, &reply, 8, 1)) {
            r[RSTS] |= 4;
            break;
        }
        r[RWP] = next;
        if (++responses >= (r[RINT] ? r[RINT] : 256))
            r[RSTS] |= 1, responses = 0;
    }
    if (responses) // the next link frame has no responses
        r[RSTS] |= 1, responses = 0;
}

static void position(int i) {
    if (r[DP] & 1)
        dma((R64(DP) & ~127ull) + 8 * i, r + IN + 32 * i + 4, 4, 1);
}
static int transfer(int i, s16 *buf, int bytes) {
    int d = IN + i * 32;
    Stream *s = &stream[i];
    u32 cbl = R32(d + 8), pos = R32(d + 4);
    u8 *p = (u8 *)buf;
    while (bytes) {
        struct { u64 addr; u32 len, flags; } bd;
        if (!dma(R64(d + 24) + 16 * s->index, &bd, 16, 0) || bd.len <= s->off || cbl <= pos)
            goto error;
        u32 n = bd.len - s->off;
        if (n > cbl - pos) n = cbl - pos;
        if (n > bytes) n = bytes;
        if (bd.addr + s->off < bd.addr || !dma(bd.addr + s->off, p, n, !i))
            goto error;
        p += n, bytes -= n, pos += n, s->off += n;
        if (s->off == bd.len) {
            if (bd.flags & 1) r[d + 3] |= 4;
            s->index = s->index >= R16(d + 12) ? 0 : s->index + 1;
            s->off = 0;
        }
        if (pos == cbl)
            pos = s->off = s->index = 0;
        R32(d + 4) = pos;
    }
    position(i);
    return 1;
error:
    LOG("stream %d: descriptor error, entry %u offset %u, position %u of %u\n", i, s->index, s->off, pos, cbl);
    r[d + 3] |= 16;
    position(i);
    return 0;
}
static const double RS_PI = 3.14159265358979323846;
// Frames after the DMA position, without moving it: the centred kernel's future taps at a block's end.
// Walks the BDL exactly as transfer() does, but only reads.
static int peek(Stream *s, int i, s16 *look, int maxframes) {
    int d = IN + 32 * i;
    u32 cbl = R32(d + 8), pos = R32(d + 4), idx = s->index, off = s->off;
    int got = 0;
    while (got < maxframes) {
        struct { u64 addr; u32 len, flags; } bd;
        if (!dma(R64(d + 24) + 16 * idx, &bd, 16, 0) || bd.len <= off || cbl <= pos)
            break;
        u32 n = bd.len - off;
        if (n > cbl - pos) n = cbl - pos;
        if (n > (u32)(maxframes - got) * 4) n = (u32)(maxframes - got) * 4;
        n &= ~3u;
        if (!n || !dma(bd.addr + off, look + 2 * got, n, 0))
            break;
        got += n / 4, pos += n, off += n;
        if (off == bd.len)
            idx = idx >= R16(d + 12) ? 0 : idx + 1, off = 0;
        if (pos == cbl)
            pos = idx = off = 0;
    }
    return got;
}
// One output frame (before codec gain) at the stream's phase, by a Blackman-windowed sinc centred on
// that phase (between prev at rel -1 and cur at rel 0), so no alignment or latency is added. Past taps
// come from hist, future taps from buf[j...] then look[] (peeked frames past this block). w widens when
// downsampling (a = out/in below 1) so the cutoff stays at the output Nyquist; weights normalised to unit DC.
static void sinc_out(Stream *s, int rate, int scale, s16 *buf, int frames, int j, s16 *look, int nlook, double v[2]) {
    double a = rate > scale ? (double)scale / rate : 1, w = RS_HALF / a;
    double f = (double)s->phase / scale;
    int rel = (int)ceil(w + f - 1) - 1; // newest tap: the largest rel with distance f-1-rel still above -w
    double d = f - 1 - rel;
    double th = RS_PI * a * d, sn = sin(th), cs = cos(th);
    double ph = RS_PI * d / w, sw = sin(ph), cw = cos(ph), sw2 = sin(2 * ph), cw2 = cos(2 * ph);
    double tc = cos(RS_PI * a), ts = sin(RS_PI * a);
    double wc = cos(RS_PI / w), ws = sin(RS_PI / w), w2c = cos(2 * RS_PI / w), w2s = sin(2 * RS_PI / w);
    double sum = 0;
    v[0] = v[1] = 0;
    for (; d < w; rel--, d++) { // each step d += 1, rel -= 1 is the next older input frame; angles rotate by their steps
        double wt = (fabs(d) < 1e-9 ? 1 : sn / (RS_PI * a * d)) * (0.42 + 0.5 * cw + 0.08 * cw2);
        const s16 *h = 0;
        if (rel > 0) { // ahead of cur: buf index j+rel-1, then peeked frames
            int at = j + rel - 1;
            if (at < frames)
                h = buf + 2 * at;
            else if (at - frames < nlook)
                h = look + 2 * (at - frames);
        } else
            h = s->hist[(s->hhead - (u32)-rel) & (RS_HIST - 1)];
        sum += wt;
        if (h)
            v[0] += wt * h[0], v[1] += wt * h[1];
        double t = sn;
        sn = sn * tc + cs * ts, cs = cs * tc - t * ts;
        t = sw;
        sw = sw * wc + cw * ws, cw = cw * wc - t * ws;
        t = sw2;
        sw2 = sw2 * w2c + cw2 * w2s, cw2 = cw2 * w2c - t * w2s;
    }
    if (sum)
        v[0] /= sum, v[1] /= sum;
}
static void tick(int i, s16 *out, int n) { // n: output frames, at most HDA_FRAMES
    int d = IN + 32 * i;
    if (!(r[d] & 2)) return;
    Stream *s = &stream[i];
    u16 fmt = R16(d + 18);
    int div = (fmt >> 8 & 7) + 1;
    int rate = (fmt & 0x4000 ? 147 : 160) * ((fmt >> 11 & 7) + 1) * (840 / div), scale = 160 * 840; // 840: lcm(1..8), so no divisor truncates (32 kHz is 48k*2/3)
    if ((fmt & 0x80ff) != 0x11 || rate > 2 * scale) {
        r[d + 3] |= 16;
        return;
    }
    s16 buf[4 * HDA_FRAMES + 4] = {0};
    int frames = (s->phase + n * rate) / scale;
    if (!i && hda_mic && rate == scale && !codec.power && (adc.pin & 0x20) &&
        adc.fmt == fmt && adc.tag && adc.tag == (r[d + 2] & 0xf0)) {
        mic_read(buf, frames);
        if (adc.gain[0] != 32768 || adc.gain[1] != 32768)
            for (int k = 0; k < frames; k++)
                for (int ch = 0; ch < 2; ch++) {
                    int x = buf[2 * k + ch] * adc.gain[ch] / 32768; // at most twice as loud, which still fits
                    buf[2 * k + ch] = x > 32767 ? 32767 : x < -32768 ? -32768 : x;
                }
    }
    if (!transfer(i, buf, frames * 4)) return;
    if (!i) {
        s->phase = (s->phase + n * rate) % scale;
        return;
    }
    int play = !codec.power && codec.pin & 64 && codec.fmt == fmt && codec.tag && codec.tag == (r[d + 2] & 0xf0);
    s16 look[128];
    int nlook = rate != scale && play ? peek(s, i, look, 64) : 0;
    int j = 0;
    for (int k = 0; k < n; k++) {
        s->phase += rate;
        while (s->phase >= (u32)scale) {
            s->phase -= scale;
            memcpy(s->prev, s->cur, 4);
            memcpy(s->cur, buf + j, 4);
            j += 2;
            s->hhead = (s->hhead + 1) & (RS_HIST - 1);
            memcpy(s->hist[s->hhead], s->cur, 4);
        }
        if (!play)
            continue;
        if (rate == scale) { // the Mac's rate: bit-exact, no resampling
            for (int ch = 0; ch < 2; ch++)
                out[2 * k + ch] = s->cur[ch] * codec.gain[ch] / 32768;
        } else {
            double v[2];
            sinc_out(s, rate, scale, buf, frames, j / 2, look, nlook, v);
            for (int ch = 0; ch < 2; ch++) {
                long o = lrint(v[ch] * codec.gain[ch] / 32768.);
                out[2 * k + ch] = o > 32767 ? 32767 : o < -32768 ? -32768 : (s16)o;
            }
        }
    }
}

// The host-side ring between DMA (producer) and CoreAudio (consumer).
// In paced mode (enabled by hda_start_dma or hda_pace_enable), the producer advances on the host
// monotonic clock (host_ns()) with a smoothed proportional rate correction clamped to +/-0.5% to
// hold the ring near PACE_TARGET blocks, and falls back to advancing guest position/IRQs while
// dropping samples if CoreAudio has not pulled for PACE_FALLBACK_NS (e.g. lid closed or device gone).
// When paced mode is off (legacy callback-driven unit tests), hda_render() ticks the ring directly.
typedef struct { u64 due, generation; s16 data[2 * HDA_FRAMES]; } Block;
static _Atomic(dispatch_semaphore_t) dma_go;
enum {
    LEAD = 8, RING = 16, RING_MAX = 64,  // 40 ms lead / 80 ms ring for normal devices; RING_MAX for large output buffers
    PACE_BLOCK_NS = 5000000,             // nominal 5 ms per 240-frame block at 48 kHz
    PACE_TARGET = LEAD,                  // target buffer depth in blocks (40 ms)
    PACE_PPM_MAX = 5000,                 // +/-0.5% rate correction clamp (parts per million)
    PACE_PPM_DEN = 1000000,
    PACE_KP_PPM = 1000,                  // 1000 ppm (0.1%) per block of smoothed depth error
    PACE_FALLBACK_NS = 50000000,         // 50 ms without a CoreAudio pull -> timer fallback
    PACE_MAX_LAG_NS = 250000000,         // >250 ms behind (e.g. host slept) -> rebase clock
    PACE_MAX_BURST = 8,                  // cap steps made per single hda_poll() call
    SMALL_FRAMES = 480,                  // interrupts closer together than this (10 ms) are kept apart, see small_step()
    SMALL_MIN_STEP = 16,                 // but no step is shorter than this, whatever the guest asks for
    SMALL_HOLD_NS = 20000000,            // longest wait for the guest to acknowledge the last one; the ring holds 40 ms
    SMALL_RETRY_NS = 250000,             // how often to look whether it has
};
static Block ring[RING_MAX];
static _Atomic u32 head, tail, active, playing, pace_target, pace_grew;
static _Atomic u64 ticks, generation, done;
static _Atomic u64 gaps_total;
_Atomic u64 hda_st[4]; // played, dropped late, empty after, worst wait (blocks)
static _Atomic int stat_; // HDA_STAT=1: periodic counters on stderr
static _Atomic int paced, in_fallback;
static _Atomic u64 prime_gen; // 0: not priming; nonzero: priming for this stream generation
static _Atomic int pace_corr_ppm, pace_corr_min_ppm, pace_corr_max_ppm;
static _Atomic u64 wake_ns; // when the next step is due, 0: not worked out yet
static _Atomic u64 next_due_ns, pace_start_ns, last_pull_ns, last_pace_ns, pace_stat_last_ns;
static _Atomic u64 st_fallback_entries, st_fallback_blocks, st_overflow_drops, st_blocks_paced;
static _Atomic int pace_burst_capped;
static Block part; // the block being filled, and how far (under pc_lock)
static int part_fill;
static int small_late; // too far behind to wait for the guest
static u64 last_ioc_ns[2]; // when each stream last finished a small period, or the guest acknowledged that
static u64 small_st[8], small_ended[2]; // HDA_STAT: periods ended; acknowledged within 0.5, 1, 2, 5 ms, later; given up; longest wait in us
static s64 pace_err_q16; // smoothed depth error in Q16 blocks (touched under pc_lock / single-threaded test)
static pthread_mutex_t output_mu = PTHREAD_MUTEX_INITIALIZER;

static u64 pace_period_ns(int ppm) {
    if (ppm > PACE_PPM_MAX) ppm = PACE_PPM_MAX;
    if (ppm < -PACE_PPM_MAX) ppm = -PACE_PPM_MAX;
    return (u64)PACE_BLOCK_NS * PACE_PPM_DEN / (u64)(PACE_PPM_DEN + ppm);
}
static void pace_reset_ctrl(void) {
    pace_err_q16 = 0;
    atomic_store_explicit(&pace_corr_ppm, 0, memory_order_release);
}
static u32 pace_target_blocks(void) {
    u32 t = atomic_load_explicit(&pace_target, memory_order_acquire);
    return t > PACE_TARGET ? t : PACE_TARGET;
}
static u32 pace_ring_cap(void) {
    u32 t = pace_target_blocks();
    if (t <= PACE_TARGET) return RING;
    return t * 2 < RING_MAX ? t * 2 : RING_MAX;
}
static u64 pace_fallback_ns(void) {
    u32 t = pace_target_blocks();
    if (t <= PACE_TARGET) return PACE_FALLBACK_NS;
    return (u64)t * PACE_BLOCK_NS + 20000000ull; // one large-buffer interval + 20 ms margin
}
/* What the Mac asks for in one go, before the blocks for it are taken. Told and not guessed from the time between blocks: after a
 * short stall a normal output catches up with several calls in a row, and needs no deeper ring for that. */
void hda_pull_size(u32 frames) {
    static u32 small;
    u32 blocks = (frames + HDA_FRAMES - 1) / HDA_FRAMES, cur = atomic_load_explicit(&pace_target, memory_order_relaxed);
    if (blocks <= PACE_TARGET) {
        if (cur > PACE_TARGET && ++small >= 100) // another output by now
            atomic_store_explicit(&pace_target, PACE_TARGET, memory_order_release), small = 0;
        return;
    }
    small = 0;
    u32 want = blocks + 2 < RING_MAX / 2 ? blocks + 2 : RING_MAX / 2;
    if (want > cur) {
        atomic_store_explicit(&pace_target, want, memory_order_release);
        atomic_store_explicit(&pace_grew, 1, memory_order_release);
    }
}
static void pace_update_corr(u32 depth) {
    // Positive error means buffer is below target -> speed up (positive ppm).
    s64 err_q16 = ((s64)pace_target_blocks() - (s64)depth) << 16;
    // EMA with alpha = 1/64 (tau ~= 320 ms at 5 ms/block) to filter 10 ms CoreAudio callback bursts.
    s64 diff = err_q16 - pace_err_q16;
    pace_err_q16 += (diff + (diff >= 0 ? 32 : -32)) / 64;
    s64 corr = (pace_err_q16 * PACE_KP_PPM) / 65536;
    if (corr > PACE_PPM_MAX) corr = PACE_PPM_MAX;
    if (corr < -PACE_PPM_MAX) corr = -PACE_PPM_MAX;
    int c = (int)corr;
    atomic_store_explicit(&pace_corr_ppm, c, memory_order_release);
    int mn = atomic_load_explicit(&pace_corr_min_ppm, memory_order_relaxed);
    if (c < mn) atomic_store_explicit(&pace_corr_min_ppm, c, memory_order_relaxed);
    int mx = atomic_load_explicit(&pace_corr_max_ppm, memory_order_relaxed);
    if (c > mx) atomic_store_explicit(&pace_corr_max_ppm, c, memory_order_relaxed);
}
static void pace_reset_counters(void) {
    atomic_store_explicit(&st_fallback_entries, 0, memory_order_relaxed);
    atomic_store_explicit(&st_fallback_blocks, 0, memory_order_relaxed);
    atomic_store_explicit(&st_overflow_drops, 0, memory_order_relaxed);
    atomic_store_explicit(&st_blocks_paced, 0, memory_order_relaxed);
    atomic_store_explicit(&pace_corr_min_ppm, 0, memory_order_relaxed);
    atomic_store_explicit(&pace_corr_max_ppm, 0, memory_order_relaxed);
    atomic_store_explicit(&pace_stat_last_ns, 0, memory_order_relaxed);
    atomic_store_explicit(&pace_burst_capped, 0, memory_order_relaxed);
}
static int is_priming(void) {
    u64 gen = atomic_load_explicit(&generation, memory_order_relaxed);
    u64 pg = atomic_load_explicit(&prime_gen, memory_order_relaxed);
    return pg != 0 && pg == gen;
}
void hda_pace_enable(int on) {
    atomic_store_explicit(&stat_, getenv("HDA_STAT") != 0, memory_order_relaxed);
    atomic_store_explicit(&paced, !!on, memory_order_release);
    atomic_store_explicit(&in_fallback, 0, memory_order_release);
    u64 gen = atomic_load_explicit(&generation, memory_order_relaxed);
    if (on && (r[OUT] & 2) && !gen) {
        gen = 1;
        atomic_store_explicit(&generation, gen, memory_order_release);
    }
    atomic_store_explicit(&prime_gen, on && (r[OUT] & 2) ? gen : 0, memory_order_release);
    atomic_store_explicit(&next_due_ns, 0, memory_order_release);
    atomic_store_explicit(&wake_ns, 0, memory_order_release);
    atomic_store_explicit(&pace_start_ns, 0, memory_order_release);
    atomic_store_explicit(&last_pull_ns, 0, memory_order_release);
    atomic_store_explicit(&last_pace_ns, 0, memory_order_release);
    atomic_store_explicit(&pace_target, 0, memory_order_release);
    pace_reset_ctrl();
    pace_reset_counters();
    part_fill = small_late = 0;
    last_ioc_ns[0] = last_ioc_ns[1] = 0;
    if (on) {
        atomic_store_explicit(&head, 0, memory_order_release);
        atomic_store_explicit(&tail, 0, memory_order_release);
    }
}
void hda_pace_stat(HdaPaceStat *s) {
    u32 h = atomic_load_explicit(&head, memory_order_acquire);
    u32 t = atomic_load_explicit(&tail, memory_order_acquire);
    *s = (HdaPaceStat){
        .paced = atomic_load_explicit(&paced, memory_order_acquire),
        .in_fallback = atomic_load_explicit(&in_fallback, memory_order_acquire),
        .corr_ppm = atomic_load_explicit(&pace_corr_ppm, memory_order_acquire),
        .corr_min_ppm = atomic_load_explicit(&pace_corr_min_ppm, memory_order_relaxed),
        .corr_max_ppm = atomic_load_explicit(&pace_corr_max_ppm, memory_order_relaxed),
        .depth = t - h,
        .fallback_entries = atomic_load_explicit(&st_fallback_entries, memory_order_relaxed),
        .fallback_blocks = atomic_load_explicit(&st_fallback_blocks, memory_order_relaxed),
        .overflow_drops = atomic_load_explicit(&st_overflow_drops, memory_order_relaxed),
        .blocks_paced = atomic_load_explicit(&st_blocks_paced, memory_order_relaxed),
    };
}
static void hda_stat_print(u64 dn) {
    u32 h = atomic_load_explicit(&head, memory_order_acquire);
    u32 t = atomic_load_explicit(&tail, memory_order_acquire);
    fprintf(stderr,
            "hda: sound at %.1f s: played %llu, late %llu, empty %llu, worst wait %llu, "
            "depth %u, corr %+d ppm (min %+d max %+d), fallback %llu (%llu dropped), overflow %llu\n",
            dn * 0.005, (unsigned long long)atomic_load(&hda_st[0]),
            (unsigned long long)atomic_load(&hda_st[1]),
            (unsigned long long)atomic_load(&hda_st[2]),
            (unsigned long long)atomic_load(&hda_st[3]),
            t - h,
            atomic_load_explicit(&pace_corr_ppm, memory_order_relaxed),
            atomic_load_explicit(&pace_corr_min_ppm, memory_order_relaxed),
            atomic_load_explicit(&pace_corr_max_ppm, memory_order_relaxed),
            (unsigned long long)atomic_load_explicit(&st_fallback_entries, memory_order_relaxed),
            (unsigned long long)atomic_load_explicit(&st_fallback_blocks, memory_order_relaxed),
            (unsigned long long)atomic_load_explicit(&st_overflow_drops, memory_order_relaxed));
    if (small_st[0])
        fprintf(stderr, "hda: short periods: %llu, acknowledged within 0.5 ms %llu, 1 ms %llu, 2 ms %llu, 5 ms %llu, later %llu; not waited for %llu; longest wait %.1f ms\n",
                (unsigned long long)small_st[0], (unsigned long long)small_st[1], (unsigned long long)small_st[2], (unsigned long long)small_st[3],
                (unsigned long long)small_st[4], (unsigned long long)small_st[5], (unsigned long long)small_st[6], (double)small_st[7] / 1000);
    memset(small_st, 0, sizeof small_st);
}
static void hda_log_stall(u64 now_blk) {
    CPU *c = __atomic_load_n(&cpu, __ATOMIC_RELAXED);
    u64 rip = 0, ex = 0, ni = 0;
    u32 cpl = 0, irq = 0;
    int halted = 0;
    if (c)
        rip = __atomic_load_n(&c->rip, __ATOMIC_RELAXED), ex = __atomic_load_n(&c->exit, __ATOMIC_RELAXED),
        ni = __atomic_load_n(&c->ninterp, __ATOMIC_RELAXED), cpl = __atomic_load_n(&c->cpl, __ATOMIC_RELAXED),
        halted = __atomic_load_n(&c->halted, __ATOMIC_RELAXED), irq = __atomic_load_n(&c->irq, __ATOMIC_RELAXED);
    fprintf(stderr, "hda: stall at %.2f s: rip %llx cpl %d halted %d exit %llx irq %d interp %llu flushes?\n",
            now_blk * 0.005, (unsigned long long)rip, cpl, halted, (unsigned long long)ex, irq, (unsigned long long)ni);
}
static int mic_was, mic_paused;
static void mic_update(void) {
    int on = hda_mic && !mic_paused && (r[IN] & 2);
    if (on != mic_was) {
        mic_was = on;
        mic_run(on);
    }
}
void hda_pause_output(int pause) {
    if (pause) {
        pthread_mutex_lock(&output_mu);
        mic_paused = 1;
        mic_update();
    } else {
        if (atomic_load_explicit(&paced, memory_order_relaxed) &&
            !atomic_load_explicit(&in_fallback, memory_order_acquire)) {
            u64 now = host_ns();
            atomic_store_explicit(&last_pull_ns, now, memory_order_release);
            atomic_store_explicit(&next_due_ns, 0, memory_order_release);
            atomic_store_explicit(&wake_ns, 0, memory_order_release);
        }
        mic_paused = 0;
        mic_update();
        pthread_mutex_unlock(&output_mu);
    }
}
void hda_render(s16 *out) {
    memset(out, 0, sizeof ring[0].data);
    if (pthread_mutex_trylock(&output_mu)) return; // silence while suspended
    if (atomic_load_explicit(&paced, memory_order_relaxed)) {
        u64 now_ns = host_ns();
        int grew = atomic_exchange_explicit(&pace_grew, 0, memory_order_acq_rel);
        if (atomic_load_explicit(&in_fallback, memory_order_acquire)) {
            // Drain frozen ring before releasing last_pull_ns so recovery starts with full ring headroom.
            u32 t = atomic_load_explicit(&tail, memory_order_acquire);
            atomic_store_explicit(&head, t, memory_order_release);
            atomic_store_explicit(&last_pull_ns, now_ns, memory_order_release);
            pthread_mutex_unlock(&output_mu);
            return; // stay silent until the pacer exits fallback, bumps generation, and re-primes
        }
        atomic_store_explicit(&last_pull_ns, now_ns, memory_order_release);
        if (!atomic_load_explicit(&active, memory_order_acquire)) {
            pthread_mutex_unlock(&output_mu);
            return;
        }
        u32 h = atomic_load_explicit(&head, memory_order_relaxed);
        u32 t = atomic_load_explicit(&tail, memory_order_acquire);
        u64 gen = atomic_load_explicit(&generation, memory_order_acquire);
        u64 pg = atomic_load_explicit(&prime_gen, memory_order_acquire);
        if (grew && !pg && gen) {
            u64 z = 0;
            if (atomic_compare_exchange_strong_explicit(&prime_gen, &z, gen, memory_order_release, memory_order_relaxed))
                pg = gen;
        }
        while (h != t && ring[h & (RING_MAX - 1)].generation != gen)
            h++;
        u32 depth = t - h, target = pace_target_blocks();
        if (pg != 0 && pg == gen) {
            if (depth >= target) {
                if (!atomic_compare_exchange_strong_explicit(&prime_gen, &pg, 0,
                                                             memory_order_release, memory_order_relaxed)) {
                    atomic_store_explicit(&head, h, memory_order_release);
                    pthread_mutex_unlock(&output_mu);
                    return; // a newer stream started priming; do not play this stale block
                }
            } else {
                atomic_store_explicit(&head, h, memory_order_release);
                pthread_mutex_unlock(&output_mu);
                return;
            }
        }
        int got = 0;
        if (h != t) {
            Block *b = &ring[h & (RING_MAX - 1)];
            if (b->generation == gen) {
                memcpy(out, b->data, sizeof b->data);
                hda_st[0]++;
                got = 1;
            }
            h++;
        }
        if (h == t)
            hda_st[2]++; // nothing waiting for the next pull
        static u64 ran, gen0, gaps, last_s, told;
        if (gen != gen0)
            ran = 0, gen0 = gen;
        u64 now_blk = atomic_fetch_add(&ticks, 1) + 1;
        if (atomic_load(&playing) & 2) {
            int gap = ++ran > LEAD && !got;
            gaps += gap, atomic_fetch_add(&gaps_total, gap);
            if (now_blk / 200 != last_s) {
                last_s = now_blk / 200;
                if (gaps)
                    fprintf(stderr, "sound: %llu dropouts of 5 ms in the last second; core 0 was at most %llu ms late\n",
                            (unsigned long long)gaps, (unsigned long long)hda_st[3] * 5);
                gaps = 0, hda_st[3] = 0;
            }
        }
        atomic_store_explicit(&head, h, memory_order_release);
        u64 lp = atomic_load_explicit(&last_pace_ns, memory_order_relaxed);
        if (lp && now_ns > lp && now_ns - lp >= 60000000ull && told != lp) {
            told = lp;
            hda_log_stall(now_blk);
        }
        pthread_mutex_unlock(&output_mu);
        return;
    }
    if (!atomic_load(&active)) {
        pthread_mutex_unlock(&output_mu);
        return;
    }
    u64 now = atomic_fetch_add(&ticks, 1) + 1;
    u32 h = atomic_load(&head), t = atomic_load(&tail);
    u64 gen = atomic_load(&generation);
    while (h != t) {
        Block *b = &ring[h & (RING_MAX - 1)];
        if (b->due > now) break;
        if (b->due == now && b->generation == gen)
            memcpy(out, b->data, sizeof b->data), hda_st[0]++;
        else if (b->due < now)
            hda_st[1]++; // made too late: dropped
        h++;
    }
    if (h == t || ring[h & (RING_MAX - 1)].due != now + 1)
        hda_st[2] += (h == t); // nothing waiting for the next one
    static u64 played0, gaps, last_s, ran, gen0;
    if (gen != gen0) // a stream started, stopped or reset: render returns early while none runs, so reset here
        ran = 0, gen0 = gen;
    if (atomic_load(&playing) & 2) { // playing: a block that was not there is heard
        int gap = ++ran > LEAD && hda_st[0] == played0; // the first LEAD after a start are the lead, not dropouts
        gaps += gap, atomic_fetch_add(&gaps_total, gap);
        played0 = hda_st[0];
        if (now / 200 != last_s) { // each second with dropouts goes to the log
            last_s = now / 200;
            if (gaps)
                fprintf(stderr, "sound: %llu dropouts of 5 ms in the last second; core 0 was at most %llu ms late\n", (unsigned long long)gaps, (unsigned long long)hda_st[3] * 5);
            gaps = 0, hda_st[3] = 0;
        }
    } else
        played0 = hda_st[0];
    atomic_store(&head, h);
    static u64 told;
    u64 dn = atomic_load(&done);
    if (now - dn == 12 && told != dn) { // core 0 has not come back for 60 ms: what is it doing?
        told = dn;
        hda_log_stall(now);
    }
    dispatch_semaphore_t go = atomic_load(&dma_go);
    if (go)
        dispatch_semaphore_signal(go);
    else
        pc_kick();
    pthread_mutex_unlock(&output_mu);
}
u64 hda_gaps_total(void) { return atomic_load(&gaps_total); }
static u64 pace_next_wait_ns(void) {
    if (!atomic_load_explicit(&active, memory_order_acquire))
        return ~0ull;
    if (atomic_exchange_explicit(&pace_burst_capped, 0, memory_order_relaxed))
        return 500000ull; // yield briefly after a max catch-up burst so vCPUs can take pc_lock
    u64 nd = atomic_load_explicit(&wake_ns, memory_order_acquire);
    if (!nd)
        return 0;
    u64 now = host_ns();
    if (now >= nd)
        return 0;
    u64 d = nd - now;
    return d > PACE_BLOCK_NS * 2 ? PACE_BLOCK_NS * 2 : d;
}
static void *dma_thread(void *a) { // paces HDA DMA on the host monotonic clock, independent of CoreAudio callbacks
    dispatch_semaphore_t go = atomic_load(&dma_go);
    for (;;) {
        u64 wait_ns = pace_next_wait_ns();
        if (wait_ns > 0) {
            dispatch_time_t to = wait_ns == ~0ull ? DISPATCH_TIME_FOREVER
                                                  : dispatch_time(DISPATCH_TIME_NOW, (int64_t)wait_ns);
            dispatch_semaphore_wait(go, to);
        }
        pc_lock();
        hda_poll();
        pc_unlock();
    }
    return a;
}
void hda_start_dma(void) {
    hda_pace_enable(1);
    atomic_store(&dma_go, dispatch_semaphore_create(0));
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_set_qos_class_np(&at, QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_create(&t, &at, dma_thread, 0);
}
// Low-latency programs make Windows use a buffer of two halves shorter than a block (128 frames each, say), with an interrupt
// after each, and Windows fills one half per interrupt. A whole block at once would finish two halves with one interrupt, and
// the half it was not told of would play again. So a step ends where such a half ends (the guest has until then to fill it),
// and the next half does not end before the guest has acknowledged the interrupt and had half that time to act on it.
// The ring hides the wait from the Mac. Longer periods, which is all ordinary sound, take whole blocks as before.
static int ioc_frames(int i, int *period) { // output frames until stream i's next interrupt if its periods are small, or 0
    int d = IN + 32 * i, div = (r[d + 19] & 7) + 1;
    u16 fmt = R16(d + 18);
    int rate = (fmt & 0x4000 ? 147 : 160) * ((fmt >> 11 & 7) + 1) * (840 / div), scale = 160 * 840;
    if ((r[d] & 6) != 6 || !(r[INTCTL] >> i & 1) || !(r[INTCTL + 3] & 128)) return 0; // not running, or no interrupt gets through
    u32 cbl = R32(d + 8), pos = R32(d + 4), idx = stream[i].index, off = stream[i].off;
    u64 n = 0, first = 0;
    for (int k = 0; k < 32 && n - first < SMALL_FRAMES * 4 * 2; k++) { // to the next interrupt, then to the one after it
        if (cbl <= pos) return 0;
        struct { u64 addr; u32 len, flags; } bd;
        if (!dma(R64(d + 24) + 16 * idx, &bd, 16, 0) || bd.len <= off) return 0;
        u32 left = bd.len - off;
        if (left > cbl - pos) return 0; // the buffer ends inside this entry: no interrupt from it
        n += left, pos += left;
        if (bd.flags & 1 && !first) first = n;
        else if (bd.flags & 1) {
            u64 len = (n - first) / 4 * scale / rate, need = first / 4 * scale;
            u64 to = need > stream[i].phase ? (need - stream[i].phase + rate - 1) / rate : 1;
            if (len >= SMALL_FRAMES || to > SMALL_FRAMES) return 0;
            *period = (int)len;
            return (int)to;
        }
        if (pos == cbl) pos = idx = 0;
        else idx = idx >= R16(d + 12) ? 0 : idx + 1;
        off = 0;
    }
    return 0;
}
static int small_step(u64 now, u64 base, u64 *due, int *ends) { // frames to make next, when, and which streams' halves end with it
    int n = HDA_FRAMES - part_fill, to[2], period[2] = {0};
    for (int i = 0; i < 2; i++) {
        to[i] = ioc_frames(i, &period[i]);
        if (to[i] && to[i] < n) n = to[i] < SMALL_MIN_STEP ? SMALL_MIN_STEP : to[i];
    }
    if (n > HDA_FRAMES - part_fill) n = HDA_FRAMES - part_fill;
    *due = base + (u64)PACE_BLOCK_NS * n / HDA_FRAMES;
    *ends = 0;
    u64 at = *due;
    for (int i = 0; i < 2; i++) {
        if (!to[i] || to[i] > n) continue;
        *ends |= 1 << i;
        u64 apart = last_ioc_ns[i] + (u64)PACE_BLOCK_NS * period[i] / HDA_FRAMES / 2;
        if (at < apart) at = apart;
        if ((r[IN + 32 * i + 3] & 4) && now >= at) at = now + SMALL_RETRY_NS;
    }
    if (small_late ? now < *due + PACE_BLOCK_NS : now > *due + SMALL_HOLD_NS) small_late ^= 1; // too far behind: stop waiting until the clock is caught up with
    if (small_late && at > now) at = *due, small_st[6] += now >= at;
    atomic_store_explicit(&wake_ns, at, memory_order_release);
    return now >= at ? n : 0;
}
static void hda_poll_paced(void) {
    if (!atomic_load_explicit(&active, memory_order_relaxed))
        return;
    u64 now = host_ns();
    u64 nd = atomic_load_explicit(&next_due_ns, memory_order_relaxed);
    if (!nd) {
        nd = now + PACE_BLOCK_NS;
        atomic_store_explicit(&next_due_ns, nd, memory_order_release);
        atomic_store_explicit(&pace_start_ns, now, memory_order_release);
        atomic_store_explicit(&last_pace_ns, now, memory_order_release);
        last_ioc_ns[0] = last_ioc_ns[1] = 0;
        small_late = 0;
    }
    u64 nd0 = nd;
    // next_due_ns is a whole block after the last step; wake_ns is when the next step, which may be shorter, is due.
    if (now < atomic_load_explicit(&wake_ns, memory_order_relaxed))
        return;
    if (now > nd && now - nd > PACE_MAX_LAG_NS)
        nd = now; // host slept or stalled deeply: rebase rather than replaying a long gap
    int burst = 0;
    u64 dn = atomic_load_explicit(&done, memory_order_relaxed);
    while (burst < PACE_MAX_BURST) {
        if (part.generation != atomic_load_explicit(&generation, memory_order_relaxed))
            part_fill = 0; // a new stream's sound does not share a block with the old one's
        u64 due;
        int ends, n = small_step(now, nd - PACE_BLOCK_NS, &due, &ends);
        if (!n) break;
        u64 lp = atomic_load_explicit(&last_pull_ns, memory_order_acquire);
        u64 ps = atomic_load_explicit(&pace_start_ns, memory_order_relaxed);
        u64 ref = lp ? lp : ps;
        int fb = now >= ref && now - ref >= pace_fallback_ns();
        int was_fb = atomic_load_explicit(&in_fallback, memory_order_relaxed);
        if (fb && !was_fb) {
            atomic_store_explicit(&in_fallback, 1, memory_order_release);
            atomic_fetch_add_explicit(&st_fallback_entries, 1, memory_order_relaxed);
            atomic_store_explicit(&prime_gen, 0, memory_order_release);
            pace_reset_ctrl();
        } else if (!fb && was_fb) {
            u64 new_gen = atomic_load_explicit(&generation, memory_order_relaxed) + 1;
            if (!new_gen) new_gen = 1;
            atomic_store_explicit(&prime_gen, (r[OUT] & 2) ? new_gen : 0, memory_order_release);
            atomic_store_explicit(&generation, new_gen, memory_order_release);
            pace_reset_ctrl();
            // Clear in_fallback last (release) so hda_render() (acquire) sees new generation and prime_gen.
            atomic_store_explicit(&in_fallback, 0, memory_order_release);
        }
        u64 gen = atomic_load_explicit(&generation, memory_order_relaxed);
        if (part.generation != gen) part_fill = 0; // the fallback just ended
        if (!part_fill) part = (Block){.generation = gen};
        tick(0, part.data + 2 * part_fill, n);
        tick(1, part.data + 2 * part_fill, n);
        part_fill += n;
        for (int i = 0; i < 2; i++)
            if (ends >> i & 1) last_ioc_ns[i] = small_ended[i] = now, small_st[0]++;
        int whole = part_fill == HDA_FRAMES;
        if (whole) part_fill = 0;
        if (whole && (r[OUT] & 2)) {
            if (fb) {
                atomic_fetch_add_explicit(&st_fallback_blocks, 1, memory_order_relaxed);
            } else {
                u32 t = atomic_load_explicit(&tail, memory_order_relaxed);
                u32 h = atomic_load_explicit(&head, memory_order_acquire);
                u32 depth;
                if (t - h < pace_ring_cap()) {
                    ring[t & (RING_MAX - 1)] = part;
                    atomic_store_explicit(&tail, t + 1, memory_order_release);
                    depth = t + 1 - h;
                } else {
                    atomic_fetch_add_explicit(&st_overflow_drops, 1, memory_order_relaxed);
                    depth = t - h;
                }
                if (!is_priming())
                    pace_update_corr(depth);
            }
        } else if (whole && fb) {
            atomic_fetch_add_explicit(&st_fallback_blocks, 1, memory_order_relaxed);
        }
        dn += whole;
        atomic_fetch_add_explicit(&st_blocks_paced, whole, memory_order_relaxed);
        u64 late = (now - due) / PACE_BLOCK_NS;
        if (late > atomic_load_explicit(&hda_st[3], memory_order_relaxed))
            atomic_store_explicit(&hda_st[3], late, memory_order_relaxed);
        nd += pace_period_ns(atomic_load_explicit(&pace_corr_ppm, memory_order_relaxed)) * n / HDA_FRAMES;
        burst++;
    }
    atomic_store_explicit(&done, dn, memory_order_release);
    atomic_store_explicit(&last_pace_ns, now, memory_order_release);
    u64 due;
    int ends;
    atomic_store_explicit(&pace_burst_capped, burst == PACE_MAX_BURST && small_step(now, nd - PACE_BLOCK_NS, &due, &ends), memory_order_relaxed);
    if (!atomic_compare_exchange_strong(&next_due_ns, &nd0, nd)) // hda_pause_output() meanwhile: its restart counts
        atomic_store_explicit(&wake_ns, 0, memory_order_release);
    if (burst)
        irq();
    if (atomic_load_explicit(&stat_, memory_order_relaxed)) {
        u64 last = atomic_load_explicit(&pace_stat_last_ns, memory_order_relaxed);
        if (!last)
            atomic_store_explicit(&pace_stat_last_ns, now, memory_order_relaxed);
        else if (now >= last && now - last >= 2000000000ull) {
            atomic_store_explicit(&pace_stat_last_ns, now, memory_order_relaxed);
            hda_stat_print(dn);
        }
    }
}
void hda_poll(void) {
    if (atomic_load_explicit(&paced, memory_order_relaxed)) {
        hda_poll_paced();
        return;
    }
    u64 now = atomic_load(&ticks), dn = atomic_load(&done);
    if (dn == now) return;
    static u64 shown;
    if (atomic_load_explicit(&stat_, memory_order_relaxed) && now / 400 != shown && (shown = now / 400, 1)) // every 2 s
        hda_stat_print(now);
    if (now - dn > hda_st[3])
        hda_st[3] = now - dn; // the longest a core took to come back, in blocks
    while (dn < now) {
        Block b = {.due = ++dn + LEAD, .generation = atomic_load(&generation)};
        tick(0, b.data, HDA_FRAMES);
        tick(1, b.data, HDA_FRAMES);
        if (b.due > now && (r[OUT] & 2)) {
            u32 t = atomic_load(&tail);
            if (t - atomic_load(&head) < RING) {
                ring[t & (RING_MAX - 1)] = b;
                atomic_store(&tail, t + 1);
            }
        }
    }
    atomic_store(&done, dn);
    irq();
}

static void stream_reset(int i) {
    int d = IN + i * 32;
    memset(r + d, 0, 32);
    r[d + 14] = 2, r[d + 16] = 191;
    stream[i] = (Stream){0};
    last_ioc_ns[i] = small_ended[i] = 0;
}
void hda_reset(CPU *c) {
    __atomic_store_n(&cpu, c, __ATOMIC_RELAXED);
    log_ = getenv("HDA_LOG") != 0;
    atomic_store_explicit(&stat_, getenv("HDA_STAT") != 0, memory_order_relaxed);
    atomic_store(&active, 0), atomic_store(&playing, 0);
    atomic_store_explicit(&in_fallback, 0, memory_order_release);
    atomic_store_explicit(&prime_gen, 0, memory_order_release);
    atomic_store_explicit(&next_due_ns, 0, memory_order_release);
    atomic_store_explicit(&wake_ns, 0, memory_order_release);
    atomic_store_explicit(&pace_start_ns, 0, memory_order_release);
    atomic_store_explicit(&last_pull_ns, 0, memory_order_release);
    atomic_store_explicit(&last_pace_ns, 0, memory_order_release);
    atomic_store_explicit(&pace_target, 0, memory_order_release);
    pace_reset_ctrl();
    pace_reset_counters();
    {
        u64 next_gen = atomic_load_explicit(&generation, memory_order_relaxed) + 1;
        if (!next_gen) next_gen = 1;
        atomic_store_explicit(&generation, next_gen, memory_order_release);
    }
    atomic_store(&done, atomic_load(&ticks));
    memset(r, 0, sizeof r);
    R16(0) = 0x1101, r[3] = 1;
    r[4] = 0x3c, r[6] = 0x1d; // words a frame that the link carries out and in
    r[CSIZE] = r[RSIZE] = 0x42; // fixed 256-entry rings
    stream_reset(0), stream_reset(1);
    codec_reset();
    mic_update();
    irq();
}
static void stream_write(int a, u8 v) {
    int d = a & ~31, i = d == OUT;
    u8 prev_ctrl = r[d];
    LOG("stream %d [%02x] = %02x\n", i, a - d, v);
    switch (a - d) {
    case 0: {
        int is_paced = atomic_load_explicit(&paced, memory_order_relaxed);
        last_ioc_ns[i] = small_ended[i] = 0;
        if (i && ((v ^ r[d]) & 3)) {
            u64 new_gen = atomic_load_explicit(&generation, memory_order_relaxed) + 1;
            if (!new_gen) new_gen = 1;
            if (is_paced) {
                if ((v & 2) && !(v & 1) && !(prev_ctrl & 2)) {
                    pace_reset_ctrl();
                    atomic_store_explicit(&prime_gen, new_gen, memory_order_release);
                } else if (!(v & 2) || (v & 1)) {
                    atomic_store_explicit(&prime_gen, 0, memory_order_release);
                    pace_reset_ctrl();
                }
            }
            atomic_store_explicit(&generation, new_gen, memory_order_release);
        }
        if (v & 1) {
            stream_reset(i);
            r[d] = 1;
            position(i);
        } else {
            r[d] = v & 30;
            r[d + 3] = (r[d + 3] & 28) | (v & 2 ? 32 : 0);
        }
        int was_active = atomic_load_explicit(&active, memory_order_relaxed);
        int now_active = (r[IN] | r[OUT]) & 2;
        if (is_paced) {
            if (!was_active && now_active) {
                small_late = 0;
                u64 now = host_ns();
                atomic_store_explicit(&next_due_ns, now + PACE_BLOCK_NS, memory_order_release);
                atomic_store_explicit(&wake_ns, 0, memory_order_release);
                atomic_store_explicit(&pace_start_ns, now, memory_order_release);
                atomic_store_explicit(&last_pace_ns, now, memory_order_release);
            } else if (was_active && !now_active) {
                atomic_store_explicit(&next_due_ns, 0, memory_order_release);
                atomic_store_explicit(&wake_ns, 0, memory_order_release);
                atomic_store_explicit(&in_fallback, 0, memory_order_release);
                pace_reset_ctrl();
            }
        }
        atomic_store_explicit(&wake_ns, 0, memory_order_release); // the other stream may already run, with other periods
        // Publish playing/active last (release) so hda_render() sees prime_gen and timer state first.
        atomic_store_explicit(&playing, r[OUT] & 2, memory_order_release);
        atomic_store_explicit(&active, now_active, memory_order_release);
        mic_update();
        if (is_paced && (v & 2) && !(prev_ctrl & 2)) { // the thread may sleep for the other stream's next step
            dispatch_semaphore_t go = atomic_load(&dma_go);
            if (go)
                dispatch_semaphore_signal(go);
        }
        break;
    }
    case 2: r[a] = v & 0xfc; break;
    case 3:
        if (r[a] & v & 4) {
            u64 t = last_ioc_ns[i] = host_ns(); // the guest starts on the next period now
            if (small_ended[i]) {
                u64 us = (t - small_ended[i]) / 1000;
                small_st[us < 500 ? 1 : us < 1000 ? 2 : us < 2000 ? 3 : us < 5000 ? 4 : 5]++;
                if (us > small_st[7]) small_st[7] = us;
                small_ended[i] = 0;
            }
        }
        r[a] &= ~(v & 28);
        break;
    case 8 ... 13: case 18: case 19: case 25 ... 31: r[a] = v; break;
    case 24: r[a] = v & 0x80; break;
    }
}
static void write_byte(int a, u8 v) {
    if (a == GCTL) {
        if (!(v & 1)) hda_reset(cpu);
        else if (!(r[GCTL] & 1))
            r[GCTL] = r[STATE] = 1, start = host_ns();
        return;
    }
    if (!r[GCTL]) return;
    if (a >= IN) {
        stream_write(a, v);
        return;
    }
    switch (a) {
    case GCTL + 1: case WAKE: r[a] = v & 1; break;
    case STATE: case CSTS: case RSTS: r[a] &= ~v; break;
    case INTCTL: case 0x34: case 0x38: case CCTL: r[a] = v & 3; break;
    case INTCTL + 3: r[a] = v & 0xc0; break;
    case CORB: case RIRB: r[a] = v & 128; break;
    case DP: r[a] = v & 129; break;
    case CORB + 1 ... CWP: case RIRB + 1 ... RIRB + 7: case RINT:
    case ICOI ... ICOI + 3: case DP + 1 ... DP + 7: r[a] = v; break;
    case CRP + 1: // HDA 1.0a 3.3.21: CORBRPRST holds 1 once reset completes until software writes 0
        if (v & 128) r[CRP] = 0, r[CRP + 1] = 128;
        else r[CRP + 1] = 0;
        break;
    case RWP + 1:
        if (v & 128) r[RWP] = responses = 0;
        break;
    case RCTL: r[a] = v & 7; break;
    case ICIS:
        r[a] &= ~(v & 2);
        if (v & 1)
            R32(ICII) = verb(R32(ICOI)), r[a] = 2;
        break;
    }
}
void hda_mmio(u32 off, void *b, int n, int wr) {
    hda_poll();
    if (!wr && (off & 0x1fff) <= WALCLK + 3 && (off & 0x1fff) + n > WALCLK)
        R32(WALCLK) = r[GCTL] ? (host_ns() - start) * 3 / 125 : 0;
    for (int k = 0; k < n; k++) {
        u32 a = off + k;
        if (a - 0x2030 < 4 || a - 0x2084 < 4 || a - 0x20a4 < 4) a -= 0x2000;
        if (wr) {
            if (a < sizeof r && off < sizeof r) write_byte(a, ((u8 *)b)[k]);
        } else
            ((u8 *)b)[k] = a < sizeof r ? r[a] : 0;
    }
    if (wr) {
        commands();
        irq();
    }
}

// Suspend: r[] (GCTL, INTCTL/INTSTS, CORB/RIRB, stream descriptors, DP), the codec, each stream's
// DMA/resampler state, and the ring of blocks already made, with its tick counters. WALCLK is saved
// as elapsed time since GCTL left reset, so the guest clock continues without jumping by the gap.
// The audio unit and DMA thread are host things: audio_start re-creates them, audio_reset empties
// audio.c's ring.
typedef struct { u16 fmt; u8 amp[2], pin, tag, power, pad; } CodecSnap; // gain is made again from amp; the size older files have
typedef struct { u16 fmt; u8 pin, tag, unsol, pad, amp[2]; } AdcSnap; // old files wrote the first 6 bytes (no amp)
typedef struct { u8 unsol, unsol_pin; } UnsolSnap; // its own record, so older files still load hda.codec
typedef struct { u64 wal, ticks, done, generation, st[4]; u32 head, tail, responses, pad; } HdaSnap;
void hda_save(Snap *s) {
    CodecSnap c = {.fmt = codec.fmt, .amp = {codec.amp[0], codec.amp[1]}, .pin = codec.pin, .tag = codec.tag, .power = codec.power};
    UnsolSnap u = {codec.unsol, codec.unsol_pin};
    SNAP_PUT(s, "hda.unsol", u);
    if (hda_mic) {
        AdcSnap a = {.fmt = adc.fmt, .pin = adc.pin, .tag = adc.tag, .unsol = adc.unsol, .amp = {adc.amp[0], adc.amp[1]}};
        u32 range = hda_vista;
        SNAP_PUT(s, "hda.adc", a);
        SNAP_PUT(s, "hda.range", range);
    }
    SNAP_PUT(s, "hda.regs", r);
    SNAP_PUT(s, "hda.codec", c);
    SNAP_PUT(s, "hda.stream", stream);
    SNAP_PUT(s, "hda.ring", ring);
    u32 t = atomic_load(&tail);
    u32 h = atomic_load_explicit(&in_fallback, memory_order_acquire) ? t : atomic_load(&head); // drop stale pre-fallback blocks
    HdaSnap v = {.wal = r[GCTL] ? snap_clock - start : 0, .ticks = atomic_load(&ticks), .done = atomic_load(&done),
                 .generation = atomic_load(&generation), .head = h, .tail = t,
                 .responses = (u32)responses};
    for (int i = 0; i < 4; i++)
        v.st[i] = atomic_load(&hda_st[i]);
    SNAP_PUT(s, "hda.state", v);
}
void hda_load(Snap *s) {
    CodecSnap c;
    Stream saved_stream[2];
    Block saved_ring[RING_MAX];
    HdaSnap v;
    int have_regs = SNAP_GET(s, "hda.regs", r), have_codec = SNAP_GET(s, "hda.codec", c);
    int have_stream = SNAP_GET(s, "hda.stream", saved_stream), have_ring = SNAP_GET(s, "hda.ring", saved_ring);
    int have_state = SNAP_GET(s, "hda.state", v);
    if (have_codec) {
        codec.fmt = c.fmt, codec.pin = c.pin, codec.tag = c.tag, codec.power = c.power;
        UnsolSnap u = {0, 0};
        SNAP_GET(s, "hda.unsol", u);
        codec.unsol = u.unsol, codec.unsol_pin = u.unsol_pin;
        amp(0, c.amp[0]), amp(1, c.amp[1]);
    }
    u32 range = 0; // files from before the short range: the guest knows the long one until it restarts
    SNAP_GET(s, "hda.range", range);
    hda_vista = range != 0;
    adc = (Adc){.pin = 0x20, .fmt = 0x11};
    adc_amp(0, adc_unity()), adc_amp(1, adc_unity());
    AdcSnap a = {.fmt = 0x11, .pin = 0x20, .amp = {adc_unity(), adc_unity()}};
    if (SNAP_GET(s, "hda.adc", a) || snap_get(s, "hda.adc", &a, offsetof(AdcSnap, amp))) {
        adc.fmt = a.fmt, adc.pin = a.pin, adc.tag = a.tag, adc.unsol = a.unsol;
        adc_amp(0, a.amp[0]), adc_amp(1, a.amp[1]);
    }
    if (have_stream) {
        for (int i = 0; i < 2; i++) {
            int d = IN + i * 32;
            if (saved_stream[i].phase >= 160 * 840)
                saved_stream[i].phase %= 160 * 840;
            if (saved_stream[i].index > R16(d + 12))
                saved_stream[i].index = 0;
        }
        memcpy(stream, saved_stream, sizeof stream);
    }
    if (have_state) {
        responses = v.responses <= 255 ? (int)v.responses : 0;
        atomic_store(&done, v.done > v.ticks || v.ticks - v.done > 4096 ? v.ticks : v.done);
        atomic_store(&ticks, v.ticks), atomic_store(&generation, v.generation);
        u32 h = v.head, t = v.tail;
        if (t - h > RING_MAX)
            h = t - RING_MAX;
        atomic_store(&head, h), atomic_store(&tail, t);
        for (int i = 0; i < 4; i++)
            atomic_store(&hda_st[i], v.st[i]);
        if (r[GCTL]) {
            start = snap_clock - (v.wal >> 62 ? 0 : v.wal); // wraps when the Mac has run for less than that; only the difference counts
        }
        if (have_ring)
            memcpy(ring, saved_ring, sizeof ring);
        else
            atomic_store(&head, atomic_load(&tail));
    } else { // an old file with no runtime state: the ring starts empty, as after a reset
        responses = 0, atomic_store(&done, atomic_load(&ticks));
        atomic_store(&head, atomic_load(&tail));
        atomic_fetch_add(&generation, 1);
        if (have_regs && r[GCTL])
            start = snap_clock;
    }
    atomic_store(&active, (r[IN] | r[OUT]) & 2), atomic_store(&playing, r[OUT] & 2);
    part_fill = small_late = 0; // a block begun before is dropped (under 5 ms); its frames are not in the file
    small_ended[0] = small_ended[1] = last_ioc_ns[0] = last_ioc_ns[1] = 0;
    atomic_store_explicit(&next_due_ns, 0, memory_order_release);
    atomic_store_explicit(&wake_ns, 0, memory_order_release);
    atomic_store_explicit(&pace_start_ns, 0, memory_order_release);
    atomic_store_explicit(&last_pull_ns, 0, memory_order_release);
    atomic_store_explicit(&last_pace_ns, 0, memory_order_release);
    atomic_store_explicit(&pace_stat_last_ns, 0, memory_order_release);
    atomic_store_explicit(&pace_burst_capped, 0, memory_order_relaxed);
    atomic_store_explicit(&in_fallback, 0, memory_order_release);
    pace_reset_ctrl();
    if (atomic_load_explicit(&paced, memory_order_relaxed)) {
        u32 depth = atomic_load(&tail) - atomic_load(&head);
        u64 gen = atomic_load_explicit(&generation, memory_order_relaxed);
        if ((r[OUT] & 2) && depth < pace_target_blocks()) {
            if (!gen) {
                gen = 1;
                atomic_store_explicit(&generation, gen, memory_order_release);
            }
            atomic_store_explicit(&prime_gen, gen, memory_order_release);
        } else {
            atomic_store_explicit(&prime_gen, 0, memory_order_release);
        }
        if (atomic_load(&active)) {
            dispatch_semaphore_t go = atomic_load(&dma_go);
            if (go)
                dispatch_semaphore_signal(go);
        }
    } else {
        atomic_store_explicit(&prime_gen, 0, memory_order_release);
    }
    audio_reset();
    mic_update();
    if (cpu && (r[DP] & 1))
        position(0), position(1);
    irq(); // raise the interrupt line again if the loaded state has one pending
}
