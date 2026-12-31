// SPDX-License-Identifier: GPL-3.0-only
#include "hda.h"
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { LAST = 12000 }; // 60 s of 5 ms blocks
_Atomic int audio_muted; // silence what reaches the Mac, without touching DMA or timing
__attribute__((constructor)) static void mute_from_env(void) {
    if (getenv("HDA_MUTE"))
        atomic_store_explicit(&audio_muted, 1, memory_order_relaxed);
}
static s16 last[(size_t)LAST * 2 * HDA_FRAMES];
static u64 nlast;
static pthread_mutex_t last_mu = PTHREAD_MUTEX_INITIALIZER;
static void block(s16 *x) { // one 5 ms block from the sound card, with the checks
    hda_render(x);
    { // holes in what Windows itself sent: exact silence of 2 to 200 ms after a sound one can hear (a fade's last steps are not)
        static u32 zrun, holes, blocks;
        static int level; // the peak, falling to a third in 5 ms
        for (int k = 0; k < 2 * HDA_FRAMES; k += 2)
            if (!x[k] && !x[k + 1])
                zrun++;
            else {
                if (zrun >= 96 && zrun < 9600 && level >= 64)
                    holes++;
                zrun = 0;
                int l = abs(x[k]), r = abs(x[k + 1]);
                level -= (level + 255) / 256;
                level = l > level ? l : level, level = r > level ? r : level;
            }
        if (++blocks % 200 == 0) {
            if (holes)
                fprintf(stderr, "sound: %u holes in what Windows sent, last second\n", holes);
            holes = 0;
        }
    }
    static FILE *tap;
    static int tried;
    if (!tried++ && getenv("HDA_TAP"))
        tap = fopen(getenv("HDA_TAP"), "wb");
    if (tap) // exactly what goes to the Mac's output
        fwrite(x, 4, HDA_FRAMES, tap);
    if (!pthread_mutex_trylock(&last_mu)) { // never block the real-time audio thread while audio_save writes
        memcpy(last + (size_t)(nlast++ % LAST) * 2 * HDA_FRAMES, x, HDA_FRAMES * 4);
        pthread_mutex_unlock(&last_mu);
    }
    { // the same nonzero 5 ms twice: Windows' sound engine played a buffer again
        static s16 prev[2 * HDA_FRAMES];
        static u32 repeats, n;
        int quiet = 1;
        for (int k = 0; k < 2 * HDA_FRAMES && quiet; k++)
            quiet = x[k] > -64 && x[k] < 64;
        if (!quiet && !memcmp(prev, x, sizeof prev))
            repeats++;
        memcpy(prev, x, sizeof prev);
        if (++n % 200 == 0) {
            if (repeats)
                fprintf(stderr, "sound: %u repeated 5 ms blocks, last second\n", repeats);
            repeats = 0;
        }
    }
}
void audio_save(const char *name) {
    FILE *f = fopen(name, "wb");
    if (!f)
        return;
    pthread_mutex_lock(&last_mu);
    u64 end = nlast, n = end < LAST ? end : LAST, from = end - n;
    u32 bytes = n * HDA_FRAMES * 4, h[11] = {0x46464952, 36 + bytes, 0x45564157, 0x20746d66, 16, 1 | 2 << 16, 48000, 48000 * 4, 4 | 16 << 16, 0x61746164, bytes};
    fwrite(h, 4, 11, f);
    for (u64 k = from; k < end; k++)
        fwrite(last + (size_t)(k % LAST) * 2 * HDA_FRAMES, 4, HDA_FRAMES, f);
    pthread_mutex_unlock(&last_mu);
    fclose(f);
    fprintf(stderr, "sound: saved the last %.0f s to %s\n", n * 0.005, name);
}
static void late(u64 limit) { // the Mac's own lateness
    static u64 last, worst, n;
    u64 t = host_ns();
    if (last && t - last > worst)
        worst = t - last;
    last = t;
    if (++n % 200 == 0) {
        if (worst > limit)
            fprintf(stderr, "sound: the Mac asked for more after %.0f ms\n", worst / 1e6);
        worst = 0;
    }
}
static void fill(void *arg, AudioQueueRef q, AudioQueueBufferRef b) { // AQ=1: the old way, 6 buffers of 5 ms
    late(25000000);
    block(b->mAudioData);
    if (atomic_load_explicit(&audio_muted, memory_order_relaxed))
        memset(b->mAudioData, 0, HDA_FRAMES * 4);
    b->mAudioDataByteSize = HDA_FRAMES * 4;
    AudioQueueEnqueueBuffer(q, b, 0, 0);
}
/* The Mac's output unit asks on its real-time thread for as many frames as its hardware buffer holds (about 10 ms);
 * whole 5 ms blocks are made as they are needed and what is left over waits for the next call. */
static s16 left[2 * HDA_FRAMES]; // the part of a block the Mac has not taken yet
static _Atomic u32 nleft;
void audio_reset(void) { // suspend load: the host unit is new, so its ring starts empty
    nleft = 0;
    pthread_mutex_lock(&last_mu);
    nlast = 0;
    pthread_mutex_unlock(&last_mu);
}
static OSStatus render(void *arg, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts, UInt32 bus, UInt32 n,
                       AudioBufferList *l) {
    s16 *o = l->mBuffers[0].mData;
    late(40000000);
    hda_pull_size(n);
    for (UInt32 k = 0; k < n;) {
        u32 nl = atomic_load(&nleft);
        if (!nl)
            block(left), nl = HDA_FRAMES, atomic_store(&nleft, nl);
        u32 m = n - k < nl ? n - k : nl;
        memcpy(o + 2 * k, left + 2 * (HDA_FRAMES - nl), m * 4);
        k += m, atomic_store(&nleft, nl - m);
    }
    if (atomic_load_explicit(&audio_muted, memory_order_relaxed))
        memset(o, 0, (size_t)n * 4);
    return 0;
}
static void *dump(void *a) { // HDA_DUMP=file: raw samples to a file instead of the speakers
    s16 b[2 * HDA_FRAMES];
    for (u64 t = host_ns();;) {
        hda_render(b);
        fwrite(b, 4, HDA_FRAMES, a), fflush(a);
        s64 d = (t += 5000000) - host_ns();
        if (d > 0)
            usleep(d / 1000);
    }
}
void audio_start(void) {
    hda_start_dma();
    FILE *f = getenv("HDA_DUMP") ? fopen(getenv("HDA_DUMP"), "wb") : 0;
    pthread_t t;
    if (f) {
        pthread_create(&t, 0, dump, f);
        return;
    }
    AudioStreamBasicDescription fmt = {48000, kAudioFormatLinearPCM, kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
                                       4, 1, 4, 2, 16, 0};
    if (!getenv("AQ")) { // the output unit: what low-latency Mac programs use
        AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
        AudioComponent comp = AudioComponentFindNext(0, &d);
        AudioUnit u = 0;
        OSStatus e = comp ? AudioComponentInstanceNew(comp, &u) : -1;
        AURenderCallbackStruct cb = {render, 0};
        if (!e)
            e = AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof fmt);
        UInt32 frames = HDA_FRAMES; // one block a call, every 5 ms: Windows sees its sound card's position move evenly
        if (!e && AudioUnitSetProperty(u, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0, &frames, sizeof frames))
            fprintf(stderr, "sound: the Mac would not take 5 ms buffers\n");
        UInt32 maxf = 4096, cur = 0, sz = sizeof cur; // AirPlay/Bluetooth buffers can exceed the default slice limit
        if (!e && !AudioUnitGetProperty(u, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0, &cur, &sz) && cur > maxf)
            maxf = cur;
        if (!e)
            (void)AudioUnitSetProperty(u, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxf, sizeof maxf);
        if (!e)
            e = AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
        if (!e)
            e = AudioUnitInitialize(u);
        if (!e)
            e = AudioOutputUnitStart(u);
        if (!e)
            return;
        fprintf(stderr, "sound: the output unit failed (%d), using AudioQueue\n", (int)e);
    }
    AudioQueueRef q = 0;
    OSStatus err = AudioQueueNewOutput(&fmt, fill, 0, 0, 0, 0, &q);
    for (int k = 0; !err && k < 6; k++) { // 30 ms queued: room for a late callback when the Mac is busy
        AudioQueueBufferRef b;
        err = AudioQueueAllocateBuffer(q, HDA_FRAMES * 4, &b);
        if (!err) {
            b->mAudioDataByteSize = HDA_FRAMES * 4;
            memset(b->mAudioData, 0, b->mAudioDataByteSize);
            err = AudioQueueEnqueueBuffer(q, b, 0, 0);
        }
    }
    if (!err)
        err = AudioQueueStart(q, 0);
    if (err) {
        fprintf(stderr, "sound: AudioQueue: %d\n", (int)err);
        if (q)
            AudioQueueDispose(q, 1);
    }
}

// Microphone capture: SPSC ring of 48 kHz mono s16 between the host input callback (or MIC_FILE thread)
// and HDA DMA under pc_lock. Capture starts and stops on a serial dispatch queue so pc_lock is never held
// across CoreAudio calls.
enum {
    MIC_RING = 8192,      // ~170 ms at 48 kHz (power of two)
    MIC_LOW = 960,        // 20 ms prime / post-skip target
    MIC_HIGH = 3840,      // 80 ms cap before skipping down to MIC_LOW
    MIC_BUF_FRAMES = 480, // 10 ms per AudioQueue input buffer
    MIC_NBUFS = 6,
};
static s16 mic_ring[MIC_RING];
static _Atomic u32 mic_r, mic_w;
static int mic_primed;

void mic_put(const s16 *mono, int n) {
    if (n <= 0)
        return;
    u32 w = atomic_load_explicit(&mic_w, memory_order_relaxed);
    u32 r = atomic_load_explicit(&mic_r, memory_order_acquire);
    u32 avail = MIC_RING - (w - r);
    if ((u32)n > avail)
        n = (int)avail;
    if (n <= 0)
        return;
    u32 at = w & (MIC_RING - 1);
    u32 first = MIC_RING - at;
    if ((u32)n < first)
        first = (u32)n;
    memcpy(mic_ring + at, mono, first * sizeof(s16));
    if ((u32)n > first)
        memcpy(mic_ring, mono + first, ((u32)n - first) * sizeof(s16));
    atomic_store_explicit(&mic_w, w + (u32)n, memory_order_release);
}

void mic_read(s16 *stereo, int n) {
    if (n <= 0)
        return;
    u32 r = atomic_load_explicit(&mic_r, memory_order_relaxed);
    u32 w = atomic_load_explicit(&mic_w, memory_order_acquire);
    u32 have = w - r;
    if (!mic_primed) {
        if (have < MIC_LOW) {
            memset(stereo, 0, (size_t)n * 4);
            return;
        }
        mic_primed = 1;
    }
    if (have > MIC_HIGH) {
        r = w - MIC_LOW;
        have = MIC_LOW;
    }
    u32 take = have < (u32)n ? have : (u32)n;
    for (u32 k = 0; k < take; k++) {
        s16 v = mic_ring[(r + k) & (MIC_RING - 1)];
        stereo[2 * k] = v;
        stereo[2 * k + 1] = v;
    }
    if (take < (u32)n) {
        memset(stereo + 2 * take, 0, ((size_t)n - take) * 4);
        mic_primed = 0;
    }
    atomic_store_explicit(&mic_r, r + take, memory_order_release);
}

static dispatch_queue_t mic_q;
static dispatch_once_t mic_q_once;
static _Atomic int mic_want, mic_file_stop;
static int mic_on, mic_listening, mic_file_running; // touched only on mic_q
static AudioQueueRef mic_aq;                         // touched only on mic_q
static pthread_t mic_file_tid;                       // touched only on mic_q

static const AudioObjectPropertyAddress mic_dev_addr = {
    kAudioHardwarePropertyDefaultInputDevice,
    kAudioObjectPropertyScopeGlobal,
    kAudioObjectPropertyElementMain,
};

static void mic_in_cb(void *arg, AudioQueueRef q, AudioQueueBufferRef b,
                      const AudioTimeStamp *ts, UInt32 npackets,
                      const AudioStreamPacketDescription *descs) {
    (void)arg; (void)ts; (void)npackets; (void)descs;
    if (!atomic_load_explicit(&mic_want, memory_order_acquire))
        return; // stopping: nothing more is taken
    if (b->mAudioDataByteSize >= 2)
        mic_put((const s16 *)b->mAudioData, (int)(b->mAudioDataByteSize / 2));
    AudioQueueEnqueueBuffer(q, b, 0, 0);
}

static void mic_stop_aq(void) {
    if (!mic_aq)
        return;
    AudioQueueStop(mic_aq, 1);
    AudioQueueDispose(mic_aq, 1);
    mic_aq = 0;
}

static void mic_start_aq(void) {
    AudioStreamBasicDescription fmt = {
        48000, kAudioFormatLinearPCM, kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
        2, 1, 2, 1, 16, 0,
    };
    AudioQueueRef q = 0;
    OSStatus err = AudioQueueNewInput(&fmt, mic_in_cb, 0, 0, 0, 0, &q);
    for (int k = 0; !err && k < MIC_NBUFS; k++) {
        AudioQueueBufferRef b = 0;
        err = AudioQueueAllocateBuffer(q, MIC_BUF_FRAMES * 2, &b);
        if (!err)
            err = AudioQueueEnqueueBuffer(q, b, 0, 0);
    }
    if (!err)
        err = AudioQueueStart(q, 0);
    if (err) {
        fprintf(stderr, "sound: mic: AudioQueue: %d\n", (int)err);
        if (q)
            AudioQueueDispose(q, 1);
        return;
    }
    mic_aq = q;
}

static void mic_restart_cb(void *ctx) {
    (void)ctx;
    if (!mic_on || !atomic_load_explicit(&mic_want, memory_order_acquire))
        return;
    mic_stop_aq();
    mic_start_aq();
}

static OSStatus mic_dev_cb(AudioObjectID obj, UInt32 n, const AudioObjectPropertyAddress *addrs, void *ctx) {
    (void)obj; (void)n; (void)addrs; (void)ctx;
    dispatch_async_f(mic_q, 0, mic_restart_cb);
    return noErr;
}

static void *mic_file_thread(void *arg) {
    FILE *f = arg;
    s16 buf[MIC_BUF_FRAMES];
    u64 t = host_ns();
    while (!atomic_load_explicit(&mic_file_stop, memory_order_acquire)) {
        size_t got = 0;
        while (got < MIC_BUF_FRAMES) {
            size_t r = fread(buf + got, sizeof(s16), MIC_BUF_FRAMES - got, f);
            if (!r) {
                if (ferror(f))
                    goto done;
                rewind(f);
                if (!got) {
                    r = fread(buf, sizeof(s16), MIC_BUF_FRAMES, f);
                    if (!r)
                        goto done; // empty file
                }
            }
            got += r;
        }
        mic_put(buf, (int)got);
        t += 10000000ull; // 10 ms for 480 frames at 48 kHz
        u64 now = host_ns();
        if (t > now)
            usleep((useconds_t)((t - now) / 1000));
    }
done:
    fclose(f);
    return 0;
}

static void mic_start_real(void) {
    mic_on = 1;
    const char *mf = getenv("MIC_FILE");
    if (mf) {
        if (!*mf)
            return;
        FILE *f = fopen(mf, "rb");
        if (!f) {
            fprintf(stderr, "sound: mic: %s: %s\n", mf, strerror(errno));
            return;
        }
        atomic_store_explicit(&mic_file_stop, 0, memory_order_release);
        if (pthread_create(&mic_file_tid, 0, mic_file_thread, f)) {
            fprintf(stderr, "sound: mic: could not start reader thread\n");
            fclose(f);
            return;
        }
        mic_file_running = 1;
        return;
    }
    if (!mic_listening) {
        if (AudioObjectAddPropertyListener(kAudioObjectSystemObject, &mic_dev_addr, mic_dev_cb, 0) == noErr)
            mic_listening = 1;
    }
    mic_start_aq();
}

static void mic_stop_real(void) {
    if (mic_file_running) {
        atomic_store_explicit(&mic_file_stop, 1, memory_order_release);
        pthread_join(mic_file_tid, 0);
        mic_file_running = 0;
    }
    if (mic_listening) {
        AudioObjectRemovePropertyListener(kAudioObjectSystemObject, &mic_dev_addr, mic_dev_cb, 0);
        mic_listening = 0;
    }
    mic_stop_aq();
    mic_on = 0;
}

static void mic_sync(void *ctx) {
    (void)ctx;
    int want = atomic_load_explicit(&mic_want, memory_order_acquire);
    if (want == mic_on)
        return;
    if (want)
        mic_start_real();
    else
        mic_stop_real();
}

static void mic_q_init(void *ctx) {
    (void)ctx;
    mic_q = dispatch_queue_create("superfast.mic", DISPATCH_QUEUE_SERIAL);
}

void mic_run(int on) {
    on = !!on;
    if (on) {
        u32 w = atomic_load_explicit(&mic_w, memory_order_acquire);
        atomic_store_explicit(&mic_r, w, memory_order_release);
        mic_primed = 0;
    }
    atomic_store_explicit(&mic_want, on, memory_order_release);
    dispatch_once_f(&mic_q_once, 0, mic_q_init);
    dispatch_async_f(mic_q, 0, mic_sync);
}
