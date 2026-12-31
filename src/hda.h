// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdatomic.h>
#include "cpu.h"
#include "snap.h"
extern int hda_xp; // the codec looks like an AD1983, one of the few that Windows XP x64 has a driver for
extern int hda_vista; // the microphone's level has a range that suits Windows Vista
extern int hda_mic; // add an ADC (node 4) and mic jack (node 5) to the standard codec
void hda_reset(CPU *c);
void hda_save(Snap *s);
void hda_load(Snap *s);
void audio_reset(void); // the host audio ring starts empty (suspend load)
void hda_mmio(u32 off, void *b, int n, int wr);
void hda_poll(void);
void hda_irq(int on); // Q35 PCI interrupt
enum { HDA_FRAMES = 240 };
void hda_render(s16 *out);
void hda_pull_size(u32 frames); // how many frames the next calls of hda_render are for
u64 hda_gaps_total(void); // dropouts counted by hda_render since process start (the per-second log resets only its own count)
typedef struct {
    int paced;
    int in_fallback;
    int corr_ppm;          // current rate correction applied by the pacer, clamped to [-5000, +5000]
    int corr_min_ppm;      // most negative correction applied since reset/enable
    int corr_max_ppm;      // most positive correction applied since reset/enable
    u32 depth;             // current buffered blocks in the host ring
    u64 fallback_entries;  // number of times timer fallback was entered
    u64 fallback_blocks;   // blocks advanced and dropped while in timer fallback
    u64 overflow_drops;    // blocks dropped because the ring was full outside fallback
    u64 blocks_paced;      // total blocks advanced by the monotonic clock pacer
} HdaPaceStat;
void hda_pace_enable(int on);       // enable or disable monotonic clock pacing
void hda_pace_stat(HdaPaceStat *s); // snapshot pacer state and counters
void audio_start(void);
void hda_start_dma(void); // the DMA on a thread of its own, paced by the host monotonic clock
void audio_save(const char *name); // the last 60 s that went to the Mac, as a WAV file
extern _Atomic int audio_muted; // silence the Mac output; the guest keeps playing and timing
void mic_put(const s16 *mono, int n); // producer: 48 kHz mono s16 into the capture ring (lock-free, drops when full)
void mic_read(s16 *stereo, int n);    // consumer (under pc_lock): duplicates mono to stereo, 20 ms prime, 80 ms skip
void mic_run(int on);                 // start or stop host capture asynchronously (never blocks the caller)
