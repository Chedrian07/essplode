// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
/* Suspend files: the whole machine (RAM, CPUs, every device) frozen to a file and brought back
 * exactly, the way Parallels does it. A file is a header ("SFSNAP1\n") and then records:
 * a NUL-terminated tag (at most 63 bytes, e.g. "pc.pit"), a u64 little-endian length, the bytes.
 * Every device saves plain state with fixed-size structs under its own tags, and on load takes back
 * only what is there with the right size: a missing or resized record leaves the device as reset
 * left it (snap_get returns 0) so old files still load. Host things (file descriptors, threads,
 * Metal objects, sockets, audio units) are never saved: load re-creates them from the saved state.
 * Save and load run with every virtual CPU stopped and no device thread touching device state. */
typedef struct Snap Snap;
Snap *snap_create(const char *path);              // for saving; NULL on error
Snap *snap_open(const char *path);                // for loading: reads the whole index; NULL on error
void snap_put(Snap *s, const char *tag, const void *p, size_t n);
size_t snap_size(Snap *s, const char *tag);       // 0 when absent
void snap_list(Snap *s, void (*cb)(const char *tag, size_t len, void *ctx), void *ctx); // every record, in file order
int snap_get(Snap *s, const char *tag, void *p, size_t n); // 1 when present with exactly n bytes, else 0 and p untouched
int snap_read(Snap *s, const char *tag, size_t off, void *p, size_t n); // part of a large record (RAM); 1 on success
int snap_close(Snap *s);                          // 0 on success (save: flushed with F_FULLFSYNC and renamed into place)
// The machine's clock instant for device save/load (host_ns() units): the freeze instant while saving, the
// restore instant while loading. Devices rebase deadlines by (load snap_clock - saved snap_clock), the same
// shift suspend.c gives the TSC and PM timer, so every clock the guest sees agrees.
extern unsigned long long snap_clock;
#define SNAP_PUT(s, tag, v) snap_put(s, tag, &(v), sizeof(v))
#define SNAP_GET(s, tag, v) snap_get(s, tag, &(v), sizeof(v))
void snap_fail(Snap *s); // abort publication on close
