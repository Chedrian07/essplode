// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cpu.h"
#include "snap.h"
/* The guest tools channel on COM2. Framing, both ways: a 4-byte little-endian payload
 * length, a 1-byte type, then the payload (no terminating NUL on the wire). Type 1 is
 * clipboard text in UTF-8. Type 2 (host to guest only) is the dropped-file list from
 * window.m: normalized x y (0..65535), batch ID, then basenames on separate lines.
 * Type 3 acknowledges a completed batch with its seven-byte ID. Type 4 is an empty
 * share query at sign-in, answered with "1" only for a configured share. Type 5 (host
 * to guest only) is the UTC clock as a little-endian u64 Unix millisecond count; the
 * host sends it every 10 minutes and on sftools' first hello after a restore. Type 8
 * places the pointer: host to guest "X Y" in guest pixels, which sftools puts there
 * with SetCursorPos; guest to host, empty every 3 s, meaning sftools can do that.
 * Type 9 is the Windows cursor: u16 width, height, hotspot x/y (little-endian), then width *
 * height premultiplied BGRA pixels; an empty payload hides it. Type 11 is a clipboard
 * image: a complete BMP file (BITMAPFILEHEADER + BITMAPINFOHEADER/V5 + pixels), either
 * way. Text payloads over 1 MiB are dropped; image payloads over 32 MiB are dropped.
 * Type 12 (host to guest only) is a file clipboard copy: a staged batch ID, then basenames on separate lines,
 * as in type 2 without the coordinates; sftools puts the staged files on the Windows clipboard (CF_HDROP) and
 * answers with type 3 only when that clipboard entry is replaced, so the staging lives as long as the clipboard
 * needs it. Its payloads over 1 MiB are dropped. */
#define GUEST_TYPE_CLIP 1
#define GUEST_TYPE_DROP 2
#define GUEST_TYPE_DONE 3
#define GUEST_TYPE_SHARE 4
#define GUEST_TYPE_TIME 5
#define GUEST_TYPE_POS 8
#define GUEST_TYPE_CURSOR 9
// Linux polls each second with "U" (uinput) or "R" (resize only).
// Reply is "width height" in pixels. After U + empty type 8, positions
// are normalized to 0..65535 on both axes. Offers expire after six seconds.
#define GUEST_TYPE_SIZE 10
#define GUEST_TYPE_CLIPIMG 11
#define GUEST_TYPE_CLIPFILES 12
// Host enables file copies with "1", arms an outside drag with eight hex digits (empty cancels).
// Guest replies with batch ID and UTF-8 basenames on separate lines (D/F prefix for drag).
// Drag completion or failure carries the ID alone.
#define GUEST_TYPE_FILES 13
#define GUEST_TYPE_DRAG 14
#define GUEST_TYPE_READY 15
#define GUEST_TYPE_FAILED 16
void guest_drag(const char *id);
void guest_set_files_cb(void (*cb)(int, const char *), int clipboard);
// Empty guest offer. Host sends "bXXXXXX\nimage.png" with image.bmp alongside, DONE after reading.
#define GUEST_TYPE_IMGSHARE 17 // 13-16 are the drag-out frames
#define GUEST_TYPE_ALIVE 20 // guest to host, empty: the tools run (for guests whose pointer is not placed by the tools)
#define GUEST_TYPE_OPEN 19 // host to guest: Z: folder name, empty for root; byte 1, or byte 1 and a path under Z: with slashes: that folder changed
void guest_open(const char *name);
void guest_shares_changed(int first);
int guest_tools_connected(void);
#define GUEST_TYPE_CLIPCHG 18 // guest to host, empty: the Windows clipboard changed (whether or not anything was sent)
int guest_imgshare_ok(void);
unsigned guest_clip_gen(void); // moves on every Windows clipboard change and guest reset: the Mac then forgets what it last sent
void guest_imgshare_set(const char *list);
void guest_native(int w, int h);
int guest_software_cursor(void);
int guest_follows(void);
#define GUEST_CLIP_MAX (1 << 20)
#define GUEST_CLIPIMG_MAX (32 << 20)
void guest_init(void);        // starts the sender thread; tx bytes go to the guest
void guest_reset(void);       // drop a partial frame and anything unsent
void guest_parser_reset(void); // drop a partial incoming frame only
void guest_purge_tx(void);    // abandon the outgoing frame in flight (COM2 input purged)
void guest_set_tx(int (*tx)(const u8 *b, int n)); // tx returns 0 when it was cut short
void guest_set_cut(void (*cut)(void)); // empties COM2's receiver, so that a blocked tx returns 0
void guest_set_clip_cb(void (*cb)(const char *utf8)); // text from the guest; valid during the call
void guest_set_clipimg_cb(void (*cb)(const u8 *bmp, int n)); // BMP from the guest; valid during the call
void guest_set_cursor_cb(void (*cb)(int w, int h, int hotx, int hoty, const u8 *bgra)); // 0,0 hidden; -1 cleared; valid during the call
void guest_clip_set(const char *utf8);                // Mac clipboard text, to the guest; never blocks the caller
void guest_clipimg_set(const u8 *bmp, int n);          // Mac clipboard BMP, to the guest; never blocks the caller
void guest_drop_set(const char *utf8);                // dropped-file list for the guest; never blocks the caller
void guest_clipfiles_set(const char *utf8);           // staged-file list for the Windows clipboard; never blocks the caller
void guest_rx(const u8 *b, int n);                    // bytes the guest wrote to COM2
void guest_pos(int x, int y);                         // put Windows' pointer here; only the latest waiting position is sent, ahead of other frames
int guest_pos_ok(void);                               // sftools said it places the pointer (cleared by guest_pos_off and resets)
int guest_pos_busy(void);
int guest_cursor_hot(int *x, int *y);
void guest_pos_off(int misses);                        // it did not follow: steer instead until sftools says hello again
void guest_time_send(void);                           // send the host's current UTC clock to the guest now
void guest_time_restore(void);                        // send it when the guest tools next say hello (after a restore)
void guest_flush(void);                               // wait until everything queued has gone out (tests)
void guest_save(Snap *s);
void guest_load(Snap *s);                             // drops partial frames and unsent output, pointer placing off
