// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "q35.h"
#include <stdlib.h>
#include <string.h>

// Tracks the Bochs diff buffer (copy) and virtio-gpu sequence/boost state for window.m.
typedef struct {
    u8 *copy;
    size_t copy_cap;
    int copy_w, copy_h;
    int cw, ch;
    u64 last_seq;
    u64 vgpu_active_until;
} ScreenState;

static inline int screen_ensure_copy(ScreenState *st, int w, int h, int force_dirty) {
    size_t need = (size_t)w * (size_t)h * 4;
    if (!st->copy || st->copy_cap < need) {
        u8 *p = realloc(st->copy, need);
        if (!p)
            return 0;
        st->copy = p;
        st->copy_cap = need;
        st->copy_w = st->copy_h = 0;
    }
    if (force_dirty && (st->copy_w != w || st->copy_h != h)) {
        memset(st->copy, 1, need);
        st->copy_w = w;
        st->copy_h = h;
    }
    return 1;
}

static inline int screen_vgpu_boost(const ScreenState *st, int has_vgpu, u64 now) {
    return has_vgpu && now < st->vgpu_active_until;
}

// Updates state for a new Screen snapshot. Returns 1 if a new frame should be presented
// (setting *src_base and *src_pitch), or 0 if unchanged / allocation failed.
static inline int screen_prepare(ScreenState *st, const Screen *s, u64 now,
                                 const u8 **src_base, size_t *src_pitch, int *resized) {
    int r = (s->w != st->cw || s->h != st->ch);
    if (r) {
        st->cw = s->w;
        st->ch = s->h;
        st->last_seq = 0;
        st->copy_w = st->copy_h = 0;
    }
    if (resized)
        *resized = r;
    if (s->seq) {
        st->copy_w = st->copy_h = 0; // any later switch back to Bochs (s->seq == 0) must re-size and re-dirty copy
        if (s->seq == st->last_seq)
            return 0;
        st->last_seq = s->seq;
        st->vgpu_active_until = now + 250000000ull; // 250 ms burst window at up to 120 Hz
        *src_base = s->p;
        *src_pitch = (size_t)s->pitch;
        return 1;
    }
    st->last_seq = 0;
    st->vgpu_active_until = 0;
    if (!screen_ensure_copy(st, st->cw, st->ch, 1))
        return 0;
    int changed = 0;
    size_t row = (size_t)st->cw * 4;
    for (int y = 0; y < st->ch; y++)
        if (memcmp(st->copy + (size_t)y * row, s->p + (size_t)y * s->pitch, row)) {
            memcpy(st->copy + (size_t)y * row, s->p + (size_t)y * s->pitch, row);
            changed = 1;
        }
    if (!changed)
        return 0;
    *src_base = st->copy;
    *src_pitch = row;
    return 1;
}
