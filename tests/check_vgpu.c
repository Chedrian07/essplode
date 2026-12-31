// SPDX-License-Identifier: GPL-3.0-only
#include <pthread.h>
// make build/check_vgpu && build/check_vgpu
#include "../src/vgpu.h"
#include "../src/snap.h"
#include <unistd.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static u8 ram[4 << 20];
static CPU cpu = {.ram = ram, .ramsize = sizeof ram};
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);

static int irq_line, msix_state, msi_count;
static u64 last_msi_addr;
static u32 last_msi_data;
static int disp_w = 1280, disp_h = 800;

void vgpu_irq(int on) { irq_line = on; }
void vgpu_msi(u64 addr, u32 data) { msi_count++; last_msi_addr = addr; last_msi_data = data; }
int vgpu_msix_state(void) { return msix_state; }
void vgpu_display_size(int *w, int *h) { *w = disp_w; *h = disp_h; }
int vgpu_edid(u8 e[128]) {
    memset(e, 0, 128);
    static const u8 hdr[] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(e, hdr, sizeof hdr);
    e[18] = 1;
    e[19] = 4;
    u8 sum = 0;
    for (int i = 0; i < 127; i++) sum += e[i];
    e[127] = (u8)-sum;
    return 1;
}

/* ---- MMIO helpers ---- */
static u8  rd8(u32 off)  { u8 v = 0;  vgpu_mmio(off, &v, 1, 0); return v; }
static u16 rd16(u32 off) { u16 v = 0; vgpu_mmio(off, &v, 2, 0); return v; }
static u32 rd32(u32 off) { u32 v = 0; vgpu_mmio(off, &v, 4, 0); return v; }
static u64 rd64(u32 off) { u64 v = 0; vgpu_mmio(off, &v, 8, 0); return v; }
static void wr8(u32 off, u8 v)   { vgpu_mmio(off, &v, 1, 1); }
static void wr16(u32 off, u16 v) { vgpu_mmio(off, &v, 2, 1); }
static void wr32(u32 off, u32 v) { vgpu_mmio(off, &v, 4, 1); }
static void wr64(u32 off, u64 v) { vgpu_mmio(off, &v, 8, 1); }

static u32 g32(u64 a) { u32 v; memcpy(&v, ram + a, 4); return v; }
static void p16(u64 a, u16 v) { memcpy(ram + a, &v, 2); }
static void p32(u64 a, u32 v) { memcpy(ram + a, &v, 4); }
static void p64(u64 a, u64 v) { memcpy(ram + a, &v, 8); }

enum {
    COMMON = 0x0000,
    ISR    = 0x0100,
    DEVICE = 0x0200,
    NOTIFY = 0x1000,
    MSIX_T = 0x2000,
    MSIX_P = 0x3000,

    // Guest memory layout
    CTRL_DESC  = 0x10000, CTRL_AVAIL = 0x11000, CTRL_USED = 0x12000,
    CUR_DESC   = 0x14000, CUR_AVAIL  = 0x15000, CUR_USED  = 0x16000,
    REQ_BUF    = 0x20000, RESP_BUF   = 0x28000, INDIRECT_DESC = 0x2c000,
    FB_PAGE0   = 0x40000, FB_PAGE1   = 0x41000, FB_PAGE2  = 0x42000,
    CUR_PIXELS = 0x50000,
};

enum {
    CMD_GET_DISPLAY_INFO        = 0x0100,
    CMD_RESOURCE_CREATE_2D      = 0x0101,
    CMD_RESOURCE_UNREF          = 0x0102,
    CMD_SET_SCANOUT             = 0x0103,
    CMD_RESOURCE_FLUSH          = 0x0104,
    CMD_TRANSFER_TO_HOST_2D     = 0x0105,
    CMD_RESOURCE_ATTACH_BACKING = 0x0106,
    CMD_RESOURCE_DETACH_BACKING = 0x0107,
    CMD_GET_EDID                = 0x010a,
    CMD_UPDATE_CURSOR           = 0x0300,
    CMD_MOVE_CURSOR             = 0x0301,

    RESP_OK_NODATA               = 0x1100,
    RESP_OK_DISPLAY_INFO         = 0x1101,
    RESP_OK_EDID                 = 0x1104,
    RESP_ERR_UNSPEC              = 0x1200,
    RESP_ERR_OUT_OF_MEMORY       = 0x1201,
    RESP_ERR_INVALID_SCANOUT_ID  = 0x1202,
    RESP_ERR_INVALID_RESOURCE_ID = 0x1203,
    RESP_ERR_INVALID_PARAMETER   = 0x1205,
};

static u16 ctrl_avail_idx, ctrl_used_idx, cur_avail_idx, cur_used_idx;

static void set_desc(u64 tbl, u16 idx, u64 addr, u32 len, u16 flags, u16 next) {
    u64 a = tbl + (u64)idx * 16;
    p64(a + 0, addr);
    p32(a + 8, len);
    p16(a + 12, flags);
    p16(a + 14, next);
}

static void setup_queue(u16 qi, u16 size, u64 desc, u64 avail, u64 used) {
    wr16(COMMON + 0x16, qi);
    wr16(COMMON + 0x18, size);
    assert(rd16(COMMON + 0x18) == size);
    assert(rd16(COMMON + 0x1e) == qi);
    wr64(COMMON + 0x20, desc);
    wr64(COMMON + 0x28, avail);
    wr64(COMMON + 0x30, used);
    wr16(COMMON + 0x1c, 1);
    assert(rd16(COMMON + 0x1c) == 1);
}

static void setup_queue_split32(u16 qi, u16 size, u64 desc, u64 avail, u64 used) {
    wr16(COMMON + 0x16, qi);
    wr16(COMMON + 0x18, size);
    assert(rd16(COMMON + 0x18) == size);
    assert(rd16(COMMON + 0x1e) == qi);
    wr32(COMMON + 0x20, (u32)desc);
    wr32(COMMON + 0x24, (u32)(desc >> 32));
    wr32(COMMON + 0x28, (u32)avail);
    wr32(COMMON + 0x2c, (u32)(avail >> 32));
    wr32(COMMON + 0x30, (u32)used);
    wr32(COMMON + 0x34, (u32)(used >> 32));
    assert(rd32(COMMON + 0x20) == (u32)desc && rd32(COMMON + 0x24) == (u32)(desc >> 32));
    assert(rd32(COMMON + 0x28) == (u32)avail && rd32(COMMON + 0x2c) == (u32)(avail >> 32));
    assert(rd32(COMMON + 0x30) == (u32)used && rd32(COMMON + 0x34) == (u32)(used >> 32));
    wr16(COMMON + 0x1c, 1);
    assert(rd16(COMMON + 0x1c) == 1);
}

static void ctrl_hdr(u64 a, u32 type, u32 flags, u64 fence) {
    memset(ram + a, 0, 24);
    p32(a + 0, type);
    p32(a + 4, flags);
    p64(a + 8, fence);
}

static u32 ctrl_submit(u32 req_len, u32 resp_len) {
    memset(ram + RESP_BUF, 0xaa, resp_len);
    set_desc(CTRL_DESC, 0, REQ_BUF, req_len, 1, 1);     // F_NEXT
    set_desc(CTRL_DESC, 1, RESP_BUF, resp_len, 2, 0);   // F_WRITE
    p16(CTRL_AVAIL + 4 + (ctrl_avail_idx % 64) * 2, 0);
    ctrl_avail_idx++;
    p16(CTRL_AVAIL + 2, ctrl_avail_idx);
    wr16(NOTIFY + 0, 0);
    u16 new_used = 0;
    memcpy(&new_used, ram + CTRL_USED + 2, 2);
    assert(new_used == (u16)(ctrl_used_idx + 1));
    ctrl_used_idx = new_used;
    if (!(msix_state & 1)) {
        assert(irq_line == 1);
        assert((rd8(ISR) & 1) == 1);
        assert(irq_line == 0);
    }
    return g32(RESP_BUF);
}

static void cur_submit(void) {
    set_desc(CUR_DESC, 0, REQ_BUF, 56, 0, 0);
    p16(CUR_AVAIL + 4 + (cur_avail_idx % 64) * 2, 0);
    cur_avail_idx++;
    p16(CUR_AVAIL + 2, cur_avail_idx);
    wr16(NOTIFY + 4, 1);
    u16 new_used = 0;
    memcpy(&new_used, ram + CUR_USED + 2, 2);
    assert(new_used == (u16)(cur_used_idx + 1));
    cur_used_idx = new_used;
    if (!(msix_state & 1))
        rd8(ISR);
}

static void negotiate_and_init(void) {
    msix_state = 0;
    msi_count = 0;
    irq_line = 0;
    ctrl_avail_idx = ctrl_used_idx = cur_avail_idx = cur_used_idx = 0;
    memset(ram, 0, sizeof ram);
    vgpu_reset(&cpu);

    assert(rd16(COMMON + 0x12) == 2); // num_queues
    assert(rd32(DEVICE + 0x08) == 1); // num_scanouts
    assert(rd32(DEVICE + 0x0c) == 0); // num_capsets
    assert(!vgpu_follows());

    // Read offered features
    wr32(COMMON + 0x00, 0);
    u32 f0 = rd32(COMMON + 0x04);
    wr32(COMMON + 0x00, 1);
    u32 f1 = rd32(COMMON + 0x04);
    assert(f0 == (1u << 1)); // VIRTIO_GPU_F_EDID only (no virgl, no blob, no context init)
    assert(f1 == 1u);        // VIRTIO_F_VERSION_1

    // Reject FEATURES_OK without VIRTIO_F_VERSION_1
    wr8(COMMON + 0x14, 1 | 2); // ACK | DRIVER
    wr32(COMMON + 0x08, 0);
    wr32(COMMON + 0x0c, 1u << 1);
    wr32(COMMON + 0x08, 1);
    wr32(COMMON + 0x0c, 0);
    wr8(COMMON + 0x14, 1 | 2 | 8);
    assert((rd8(COMMON + 0x14) & 8) == 0);

    // Reject unoffered feature bit (VIRGL = bit 0)
    wr32(COMMON + 0x08, 0);
    wr32(COMMON + 0x0c, 1u | (1u << 1));
    wr32(COMMON + 0x08, 1);
    wr32(COMMON + 0x0c, 1u);
    wr8(COMMON + 0x14, 1 | 2 | 8);
    assert((rd8(COMMON + 0x14) & 8) == 0);

    // Accept VERSION_1 | EDID
    wr32(COMMON + 0x08, 0);
    wr32(COMMON + 0x0c, 1u << 1);
    wr32(COMMON + 0x08, 1);
    wr32(COMMON + 0x0c, 1u);
    wr8(COMMON + 0x14, 1 | 2 | 8);
    assert((rd8(COMMON + 0x14) & 8) == 8);

    // 32-bit split writes of queue addresses (vp_iowrite64_twopart) + high dword readback
    wr16(COMMON + 0x16, 0);
    wr32(COMMON + 0x20, 0x12345678u);
    wr32(COMMON + 0x24, 0x9abcdef0u);
    assert(rd64(COMMON + 0x20) == 0x9abcdef012345678ull);
    setup_queue_split32(0, 64, CTRL_DESC, CTRL_AVAIL, CTRL_USED);
    setup_queue_split32(1, 64, CUR_DESC, CUR_AVAIL, CUR_USED);
    wr8(COMMON + 0x14, 1 | 2 | 8 | 4); // + DRIVER_OK
    assert(vgpu_follows());
}

static void test_display_and_edid(void) {
    ctrl_hdr(REQ_BUF, CMD_GET_DISPLAY_INFO, 1, 0x123456789abcdef0ull);
    assert(ctrl_submit(24, 408) == RESP_OK_DISPLAY_INFO);
    assert(g32(RESP_BUF + 4) == 1); // fence echoed
    u64 fence = 0;
    memcpy(&fence, ram + RESP_BUF + 8, 8);
    assert(fence == 0x123456789abcdef0ull);
    assert(g32(RESP_BUF + 24 + 8) == 1280);
    assert(g32(RESP_BUF + 24 + 12) == 800);
    assert(g32(RESP_BUF + 24 + 16) == 1);
    assert(g32(RESP_BUF + 24 + 24 + 16) == 0); // scanout 1 disabled

    ctrl_hdr(REQ_BUF, CMD_GET_EDID, 0, 0);
    p32(REQ_BUF + 24, 0);
    p32(REQ_BUF + 28, 0);
    assert(ctrl_submit(32, 1056) == RESP_OK_EDID);
    assert(g32(RESP_BUF + 24) == 128);
    u8 sum = 0;
    for (int i = 0; i < 128; i++) sum += ram[RESP_BUF + 32 + i];
    assert(sum == 0);

    ctrl_hdr(REQ_BUF, CMD_GET_EDID, 0, 0);
    p32(REQ_BUF + 24, 1);
    assert(ctrl_submit(32, 24) == RESP_ERR_INVALID_SCANOUT_ID);
}

static void test_scanout_and_formats(void) {
    Screen s;
    assert(!vgpu_screen(&s));

    // Create 64x64 B8G8R8X8 resource spanning two non-contiguous backing pages
    // (64*64*4 = 16384 = 4 pages, use 2x 8192-byte entries).
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 1); // id
    p32(REQ_BUF + 28, 2); // B8G8R8X8_UNORM
    p32(REQ_BUF + 32, 64);
    p32(REQ_BUF + 36, 64);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);

    // Fill guest backing memory with recognizable pixels.
    for (u32 y = 0; y < 64; y++) {
        for (u32 x = 0; x < 64; x++) {
            u32 off = (y * 64 + x) * 4;
            u64 base = off < 8192 ? FB_PAGE0 + off : FB_PAGE2 + (off - 8192);
            ram[base + 0] = (u8)x;       // B
            ram[base + 1] = (u8)y;       // G
            ram[base + 2] = (u8)(x + y); // R
            ram[base + 3] = 0xff;
        }
    }

    // Attach backing (2 entries)
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 1);
    p32(REQ_BUF + 28, 2);
    p64(REQ_BUF + 32, FB_PAGE0); p32(REQ_BUF + 40, 8192); p32(REQ_BUF + 44, 0);
    p64(REQ_BUF + 48, FB_PAGE2); p32(REQ_BUF + 56, 8192); p32(REQ_BUF + 60, 0);
    assert(ctrl_submit(64, 24) == RESP_OK_NODATA);

    // SET_SCANOUT before flush must not expose scanout yet
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 1);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    assert(!vgpu_screen(&s));

    // TRANSFER_TO_HOST_2D (full) + FLUSH
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 1); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    assert(!vgpu_screen(&s));

    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p32(REQ_BUF + 40, 1); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);

    assert(vgpu_screen(&s));
    assert(s.w == 64 && s.h == 64 && s.pitch == 256);
    assert(s.p[0] == 0 && s.p[1] == 0 && s.p[2] == 0);
    assert(s.p[33 * s.pitch + 17 * 4 + 0] == 17);
    assert(s.p[33 * s.pitch + 17 * 4 + 1] == 33);
    assert(s.p[33 * s.pitch + 17 * 4 + 2] == 50);

    // Partial transfer at (4, 5) size (2, 1) with matching offset
    u32 poff = (5 * 64 + 4) * 4;
    ram[FB_PAGE0 + poff + 0] = 0x11;
    ram[FB_PAGE0 + poff + 1] = 0x22;
    ram[FB_PAGE0 + poff + 2] = 0x33;
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 4); p32(REQ_BUF + 28, 5); p32(REQ_BUF + 32, 2); p32(REQ_BUF + 36, 1);
    p64(REQ_BUF + 40, poff); p32(REQ_BUF + 48, 1); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 4); p32(REQ_BUF + 28, 5); p32(REQ_BUF + 32, 2); p32(REQ_BUF + 36, 1);
    p32(REQ_BUF + 40, 1); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    assert(vgpu_screen(&s));
    assert(s.p[5 * s.pitch + 4 * 4 + 0] == 0x11);
    assert(s.p[5 * s.pitch + 4 * 4 + 1] == 0x22);
    assert(s.p[5 * s.pitch + 4 * 4 + 2] == 0x33);

    // Test R8G8B8A8_UNORM (67) conversion to BGRX
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 2); p32(REQ_BUF + 28, 67); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);
    ram[FB_PAGE1 + 0] = 0xde; ram[FB_PAGE1 + 1] = 0xad; ram[FB_PAGE1 + 2] = 0xbe; ram[FB_PAGE1 + 3] = 0xff;
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 2); p32(REQ_BUF + 28, 1);
    p64(REQ_BUF + 32, FB_PAGE1); p32(REQ_BUF + 40, 64); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 2);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 2); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    p32(REQ_BUF + 40, 2); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    assert(vgpu_screen(&s));
    assert(s.w == 4 && s.h == 4);
    assert(s.p[0] == 0xbe && s.p[1] == 0xad && s.p[2] == 0xde && s.p[3] == 0xff);

    // Disable scanout
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 0); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    assert(!vgpu_screen(&s));

    // Detach and unref
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_DETACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 2);
    assert(ctrl_submit(32, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_UNREF, 0, 0);
    p32(REQ_BUF + 24, 2);
    assert(ctrl_submit(32, 24) == RESP_OK_NODATA);
}

static void test_cursor(void) {
    Pointer p;
    int hx = -1, hy = -1;
    assert(!vgpu_pointer(&p, &hx, &hy));

    // Create 64x64 B8G8R8A8 cursor resource (id 10)
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 10); p32(REQ_BUF + 28, 1); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);

    // Pixel 0: straight alpha (B=0, G=0, R=255, A=128) -> premultiplied (0, 0, 128, 128)
    memset(ram + CUR_PIXELS, 0, 64 * 64 * 4);
    ram[CUR_PIXELS + 0] = 0; ram[CUR_PIXELS + 1] = 0; ram[CUR_PIXELS + 2] = 255; ram[CUR_PIXELS + 3] = 128;
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 10); p32(REQ_BUF + 28, 1);
    p64(REQ_BUF + 32, CUR_PIXELS); p32(REQ_BUF + 40, 64 * 64 * 4); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 10); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);

    // UPDATE_CURSOR
    ctrl_hdr(REQ_BUF, CMD_UPDATE_CURSOR, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 100); p32(REQ_BUF + 32, 200); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 10); p32(REQ_BUF + 44, 5); p32(REQ_BUF + 48, 7); p32(REQ_BUF + 52, 0);
    cur_submit();
    assert(vgpu_pointer(&p, &hx, &hy));
    assert(p.x == 100 && p.y == 200 && p.w == 64 && p.h == 64 && hx == 5 && hy == 7);
    assert(p.p[0] == 0 && p.p[1] == 0 && p.p[2] == 128 && p.p[3] == 128);
    u32 s1 = p.serial;
    assert(s1 != 0);

    // MOVE_CURSOR updates position (including negative) without changing serial
    ctrl_hdr(REQ_BUF, CMD_MOVE_CURSOR, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, (u32)-5); p32(REQ_BUF + 32, (u32)-7); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 0); p32(REQ_BUF + 48, 0); p32(REQ_BUF + 52, 0);
    cur_submit();
    assert(vgpu_pointer(&p, &hx, &hy));
    assert(p.x == -5 && p.y == -7 && p.serial == s1);

    // Update pixel to premultiplied (B=50, G=40, R=30, A=100) and verify not double-premultiplied
    ram[CUR_PIXELS + 0] = 50; ram[CUR_PIXELS + 1] = 40; ram[CUR_PIXELS + 2] = 30; ram[CUR_PIXELS + 3] = 100;
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 1); p32(REQ_BUF + 36, 1);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 10); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_UPDATE_CURSOR, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 10); p32(REQ_BUF + 32, 20); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 10); p32(REQ_BUF + 44, 5); p32(REQ_BUF + 48, 7); p32(REQ_BUF + 52, 0);
    cur_submit();
    assert(vgpu_pointer(&p, &hx, &hy));
    assert(p.serial != s1);
    assert(p.p[0] == 50 && p.p[1] == 40 && p.p[2] == 30 && p.p[3] == 100);

    // Resource id 0 hides cursor
    ctrl_hdr(REQ_BUF, CMD_UPDATE_CURSOR, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 0); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 0); p32(REQ_BUF + 48, 0); p32(REQ_BUF + 52, 0);
    cur_submit();
    assert(!vgpu_pointer(&p, &hx, &hy));

    // Re-show cursor, then unref hides it
    ctrl_hdr(REQ_BUF, CMD_UPDATE_CURSOR, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 1); p32(REQ_BUF + 32, 2); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 10); p32(REQ_BUF + 44, 0); p32(REQ_BUF + 48, 0); p32(REQ_BUF + 52, 0);
    cur_submit();
    assert(vgpu_pointer(&p, &hx, &hy));
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_UNREF, 0, 0);
    p32(REQ_BUF + 24, 10);
    assert(ctrl_submit(32, 24) == RESP_OK_NODATA);
    assert(!vgpu_pointer(&p, &hx, &hy));
}

static void test_errors_and_bounds(void) {
    // Unknown command
    ctrl_hdr(REQ_BUF, 0x0999, 0, 0);
    assert(ctrl_submit(24, 24) == RESP_ERR_UNSPEC);

    // Bad resource ids
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 1); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    assert(ctrl_submit(40, 24) == RESP_ERR_INVALID_RESOURCE_ID);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_UNREF, 0, 0);
    p32(REQ_BUF + 24, 999);
    assert(ctrl_submit(32, 24) == RESP_ERR_INVALID_RESOURCE_ID);

    // Duplicate resource id (1 still exists)
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 1); p32(REQ_BUF + 28, 1); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    assert(ctrl_submit(40, 24) == RESP_ERR_INVALID_RESOURCE_ID);

    // Bad dimensions and bad format
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 50); p32(REQ_BUF + 28, 1); p32(REQ_BUF + 32, 5000); p32(REQ_BUF + 36, 16);
    assert(ctrl_submit(40, 24) == RESP_ERR_INVALID_PARAMETER);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 50); p32(REQ_BUF + 28, 9999); p32(REQ_BUF + 32, 16); p32(REQ_BUF + 36, 16);
    assert(ctrl_submit(40, 24) == RESP_ERR_INVALID_PARAMETER);

    // Short request length
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    assert(ctrl_submit(24, 24) == RESP_ERR_INVALID_PARAMETER);

    // Bad backing count & OOB GPA
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 1); p32(REQ_BUF + 28, 0);
    assert(ctrl_submit(32, 24) == RESP_ERR_INVALID_PARAMETER);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 1); p32(REQ_BUF + 28, 100000);
    assert(ctrl_submit(32, 24) == RESP_ERR_INVALID_PARAMETER);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 1); p32(REQ_BUF + 28, 1);
    p64(REQ_BUF + 32, sizeof ram); p32(REQ_BUF + 40, 4096); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_ERR_INVALID_PARAMETER);

    // Bad transfer rect / offset
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 60); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 10); p32(REQ_BUF + 36, 1);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 1); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_ERR_INVALID_PARAMETER);
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    p64(REQ_BUF + 40, 1000000); p32(REQ_BUF + 48, 1); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_ERR_INVALID_PARAMETER);

    // Bad scanout id
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    p32(REQ_BUF + 40, 1); p32(REQ_BUF + 44, 1);
    assert(ctrl_submit(48, 24) == RESP_ERR_INVALID_SCANOUT_ID);

    // Malformed looping descriptor chain completes safely
    set_desc(CTRL_DESC, 0, REQ_BUF, 24, 1, 1);
    set_desc(CTRL_DESC, 1, REQ_BUF, 24, 1, 0);
    p16(CTRL_AVAIL + 4 + (ctrl_avail_idx % 64) * 2, 0);
    ctrl_avail_idx++;
    p16(CTRL_AVAIL + 2, ctrl_avail_idx);
    wr16(NOTIFY + 0, 0);
    ctrl_used_idx++;
    u16 new_used = 0;
    memcpy(&new_used, ram + CTRL_USED + 2, 2);
    assert(new_used == ctrl_used_idx);
    rd8(ISR);

    // Indirect descriptor table works
    ctrl_hdr(REQ_BUF, CMD_GET_DISPLAY_INFO, 0, 0);
    set_desc(INDIRECT_DESC, 0, REQ_BUF, 24, 1, 1);
    set_desc(INDIRECT_DESC, 1, RESP_BUF, 408, 2, 0);
    set_desc(CTRL_DESC, 0, INDIRECT_DESC, 32, 4, 0); // VRING_DESC_F_INDIRECT
    memset(ram + RESP_BUF, 0, 408);
    p16(CTRL_AVAIL + 4 + (ctrl_avail_idx % 64) * 2, 0);
    ctrl_avail_idx++;
    p16(CTRL_AVAIL + 2, ctrl_avail_idx);
    wr16(NOTIFY + 0, 0);
    ctrl_used_idx++;
    memcpy(&new_used, ram + CTRL_USED + 2, 2);
    assert(new_used == ctrl_used_idx);
    assert(g32(RESP_BUF) == RESP_OK_DISPLAY_INFO);
    rd8(ISR);
}

static void test_resize_and_msix(void) {
    // INTx config event
    u8 gen0 = rd8(COMMON + 0x15);
    disp_w = 1920; disp_h = 1080;
    vgpu_notify_display();
    vgpu_poll();
    assert(rd32(DEVICE + 0x00) == 1);
    assert(rd8(COMMON + 0x15) != gen0);
    assert(irq_line == 1);
    assert((rd8(ISR) & 2) == 2);
    assert(irq_line == 0);
    wr32(DEVICE + 0x04, 1);
    assert(rd32(DEVICE + 0x00) == 0);

    // Verify GET_DISPLAY_INFO reflects new size
    ctrl_hdr(REQ_BUF, CMD_GET_DISPLAY_INFO, 0, 0);
    assert(ctrl_submit(24, 408) == RESP_OK_DISPLAY_INFO);
    assert(g32(RESP_BUF + 24 + 8) == 1920);
    assert(g32(RESP_BUF + 24 + 12) == 1080);

    // MSI-X mode with mask/PBA flush
    msix_state = 1; // enabled, unmasked
    wr32(MSIX_T + 0, 0xfee00000u);
    wr32(MSIX_T + 4, 0);
    wr32(MSIX_T + 8, 0x45);
    wr32(MSIX_T + 12, 1); // masked
    wr16(COMMON + 0x10, 0); // config_msix_vector = 0
    msi_count = 0;
    vgpu_notify_display();
    vgpu_poll();
    assert(msi_count == 0);
    assert((rd32(MSIX_P) & 1) == 1);
    wr32(MSIX_T + 12, 0); // unmask -> fires pending PBA bit
    assert(msi_count == 1 && last_msi_addr == 0xfee00000u && last_msi_data == 0x45);
    assert((rd32(MSIX_P) & 1) == 0);
    wr32(DEVICE + 0x04, 1);
    msix_state = 0;
}

static void test_ring_wrap(void) {
    // Wrap well past queue size (64)
    for (int i = 0; i < 200; i++) {
        ctrl_hdr(REQ_BUF, CMD_GET_DISPLAY_INFO, 0, (u64)i);
        assert(ctrl_submit(24, 408) == RESP_OK_DISPLAY_INFO);
        assert(g32(RESP_BUF + 24 + 8) == 1920);
    }
}

static void submit_raw_desc_expect_empty(void) {
    p16(CTRL_AVAIL + 4 + (ctrl_avail_idx % 64) * 2, 0);
    ctrl_avail_idx++;
    p16(CTRL_AVAIL + 2, ctrl_avail_idx);
    wr16(NOTIFY + 0, 0);
    ctrl_used_idx++;
    u16 new_used = 0;
    memcpy(&new_used, ram + CTRL_USED + 2, 2);
    assert(new_used == ctrl_used_idx);
    u32 written = g32(CTRL_USED + 4 + ((ctrl_used_idx - 1) % 64) * 8 + 4);
    assert(written == 0);
    if (!(msix_state & 1))
        rd8(ISR);
}

static void test_scanout_crop_and_fragmented_backing(void) {
    Screen s;
    // Create 64x64 B8G8R8X8 resource (id 20) backed by 16x 1024-byte entries
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 20); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);

    u64 base = 0x80000;
    for (u32 y = 0; y < 64; y++) {
        for (u32 x = 0; x < 64; x++) {
            u32 off = (y * 64 + x) * 4;
            u32 chunk = off / 1024, rem = off % 1024;
            u64 pa = base + (u64)(15 - chunk) * 2048 + rem; // reversed non-contiguous order
            ram[pa + 0] = (u8)(x * 3);
            ram[pa + 1] = (u8)(y * 5);
            ram[pa + 2] = (u8)(x ^ y);
            ram[pa + 3] = 0xff;
        }
    }
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 20); p32(REQ_BUF + 28, 16);
    for (u32 i = 0; i < 16; i++) {
        p64(REQ_BUF + 32 + i * 16, base + (u64)(15 - i) * 2048);
        p32(REQ_BUF + 40 + i * 16, 1024);
        p32(REQ_BUF + 44 + i * 16, 0);
    }
    assert(ctrl_submit(32 + 16 * 16, 24) == RESP_OK_NODATA);

    // Transfer full resource using fragmented cursor walk, then SET_SCANOUT with non-zero (x, y)
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 20); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);

    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 10); p32(REQ_BUF + 28, 12); p32(REQ_BUF + 32, 20); p32(REQ_BUF + 36, 15);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 20);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);

    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p32(REQ_BUF + 40, 20); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);

    assert(vgpu_screen(&s));
    assert(s.w == 20 && s.h == 15 && s.pitch == 80);
    assert(s.p[0] == 30 && s.p[1] == 60 && s.p[2] == (10 ^ 12));
    assert(s.p[14 * s.pitch + 19 * 4 + 0] == (29 * 3));
    assert(s.p[14 * s.pitch + 19 * 4 + 1] == (26 * 5));
    assert(s.p[14 * s.pitch + 19 * 4 + 2] == (29 ^ 26));

    // TRANSFER_TO_HOST_2D u64 offset overflow (UINT64_MAX - 8)
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 4); p32(REQ_BUF + 36, 4);
    p64(REQ_BUF + 40, ~0ull - 8); p32(REQ_BUF + 48, 20); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_ERR_INVALID_PARAMETER);

    // Disable scanout and unref
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 0); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_UNREF, 0, 0);
    p32(REQ_BUF + 24, 20);
    assert(ctrl_submit(32, 24) == RESP_OK_NODATA);
}

static void test_hostile_indirect_chains(void) {
    // Nested indirect descriptor must be rejected
    set_desc(INDIRECT_DESC + 0x100, 0, REQ_BUF, 24, 1, 1);
    set_desc(INDIRECT_DESC + 0x100, 1, RESP_BUF, 24, 2, 0);
    set_desc(INDIRECT_DESC, 0, INDIRECT_DESC + 0x100, 32, 4, 0); // F_INDIRECT inside indirect
    set_desc(CTRL_DESC, 0, INDIRECT_DESC, 16, 4, 0);
    submit_raw_desc_expect_empty();

    // F_INDIRECT | F_NEXT must be rejected
    set_desc(INDIRECT_DESC, 0, REQ_BUF, 24, 1, 1);
    set_desc(INDIRECT_DESC, 1, RESP_BUF, 24, 2, 0);
    set_desc(CTRL_DESC, 0, INDIRECT_DESC, 32, 4 | 1, 1); // F_INDIRECT | F_NEXT
    set_desc(CTRL_DESC, 1, RESP_BUF, 24, 2, 0);
    submit_raw_desc_expect_empty();

    // Misaligned / non-multiple-of-16 indirect table length must be rejected
    set_desc(CTRL_DESC, 0, INDIRECT_DESC, 24, 4, 0);
    submit_raw_desc_expect_empty();

    // addr + len wraparound must be rejected (both indirect and normal)
    set_desc(CTRL_DESC, 0, ~0ull - 8, 32, 4, 0);
    submit_raw_desc_expect_empty();
    set_desc(CTRL_DESC, 0, ~0ull - 8, 32, 0, 0);
    submit_raw_desc_expect_empty();
}

static void test_resource_and_byte_limits(void) {
    // MAX_TOTAL_BYTES = 256 MiB: 4 x 4096x4096x4 = 256 MiB succeeds, 5th fails with OOM
    negotiate_and_init();
    for (u32 id = 1; id <= 4; id++) {
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
        p32(REQ_BUF + 24, id); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 4096); p32(REQ_BUF + 36, 4096);
        assert(ctrl_submit(40, 24) == RESP_OK_NODATA);
    }
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 5); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 1); p32(REQ_BUF + 36, 1);
    assert(ctrl_submit(40, 24) == RESP_ERR_OUT_OF_MEMORY);
    for (u32 id = 1; id <= 4; id++) {
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_UNREF, 0, 0);
        p32(REQ_BUF + 24, id);
        assert(ctrl_submit(32, 24) == RESP_OK_NODATA);
    }

    // MAX_RESOURCES = 256: 256 x 1x1 succeeds, 257th fails with OOM
    for (u32 id = 1; id <= 256; id++) {
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
        p32(REQ_BUF + 24, id); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 1); p32(REQ_BUF + 36, 1);
        assert(ctrl_submit(40, 24) == RESP_OK_NODATA);
    }
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 257); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 1); p32(REQ_BUF + 36, 1);
    assert(ctrl_submit(40, 24) == RESP_ERR_OUT_OF_MEMORY);
}

static void test_msix_queue_mask_noirq_and_reset(void) {
    negotiate_and_init();

    // Vector clamping: invalid vector (>= 4) reads back as NO_VECTOR (0xffff)
    wr16(COMMON + 0x10, 4);
    assert(rd16(COMMON + 0x10) == 0xffff);
    wr16(COMMON + 0x16, 0);
    wr16(COMMON + 0x1a, 123);
    assert(rd16(COMMON + 0x1a) == 0xffff);

    // 64-bit aligned MSI-X table accesses
    u64 addr0 = 0xfee00010ull;
    u64 dc0 = 0x51ull | (1ull << 32); // data=0x51, masked=1
    vgpu_mmio(MSIX_T + 0, &addr0, 8, 1);
    vgpu_mmio(MSIX_T + 8, &dc0, 8, 1);
    assert(rd64(MSIX_T + 0) == addr0);
    assert(rd64(MSIX_T + 8) == dc0);

    // Set up entry 1 unmasked via 32-bit writes for queue 0
    wr32(MSIX_T + 16 + 0, 0xfee00020u);
    wr32(MSIX_T + 16 + 4, 0);
    wr32(MSIX_T + 16 + 8, 0x52);
    wr32(MSIX_T + 16 + 12, 0);

    // Assign config -> vec 0, queue 0 -> vec 1
    wr16(COMMON + 0x10, 0);
    wr16(COMMON + 0x16, 0);
    wr16(COMMON + 0x1a, 1);
    assert(rd16(COMMON + 0x10) == 0 && rd16(COMMON + 0x1a) == 1);

    // Raise INTx while MSI-X disabled, then enable MSI-X and verify vgpu_msix_check clears isr + drops INTx
    msix_state = 0;
    vgpu_notify_display();
    vgpu_poll();
    assert(irq_line == 1);
    msix_state = 1 | 2; // enabled + Function Mask
    vgpu_msix_check();
    assert(irq_line == 0);

    // Queue vector delivery while Function Mask is set -> pending in PBA, no MSI yet
    msi_count = 0;
    ctrl_hdr(REQ_BUF, CMD_GET_DISPLAY_INFO, 0, 0);
    assert(ctrl_submit(24, 408) == RESP_OK_DISPLAY_INFO);
    assert(msi_count == 0);
    assert((rd32(MSIX_P) & 2) == 2);

    // Clear Function Mask -> vgpu_msix_check delivers vec 1
    msix_state = 1;
    vgpu_msix_check();
    assert(msi_count == 1 && last_msi_addr == 0xfee00020ull && last_msi_data == 0x52);
    assert((rd32(MSIX_P) & 2) == 0);

    // Unmask vec 0 with 64-bit write after queuing config event -> delivers vec 0
    msi_count = 0;
    vgpu_notify_display();
    vgpu_poll();
    assert(msi_count == 0 && (rd32(MSIX_P) & 1) == 1);
    u64 dc0_unmask = 0x51ull;
    vgpu_mmio(MSIX_T + 8, &dc0_unmask, 8, 1);
    assert(msi_count == 1 && last_msi_addr == 0xfee00010ull && last_msi_data == 0x51);
    assert((rd32(MSIX_P) & 1) == 0);

    // Direct unmasked MSI-X queue delivery
    msi_count = 0;
    ctrl_hdr(REQ_BUF, CMD_GET_DISPLAY_INFO, 0, 0);
    assert(ctrl_submit(24, 408) == RESP_OK_DISPLAY_INFO);
    assert(msi_count == 1 && last_msi_addr == 0xfee00020ull && last_msi_data == 0x52);

    // VRING_AVAIL_F_NO_INTERRUPT: an MSI is sent all the same (Haiku sets the flag inside its handler and counts one
    // interrupt per command, so a skipped one stops its display); INTx honors it
    msi_count = 0;
    p16(CTRL_AVAIL + 0, 1);
    for (int i = 1; i <= 3; i++) {
        ctrl_hdr(REQ_BUF, CMD_GET_DISPLAY_INFO, 0, 0);
        assert(ctrl_submit(24, 408) == RESP_OK_DISPLAY_INFO);
        assert(msi_count == i && last_msi_data == 0x52);
    }
    msix_state = 0; // not ctrl_submit: it expects the INTx line up
    ctrl_hdr(REQ_BUF, CMD_GET_DISPLAY_INFO, 0, 0);
    p16(CTRL_AVAIL + 4 + (ctrl_avail_idx % 64) * 2, 0);
    p16(CTRL_AVAIL + 2, ++ctrl_avail_idx);
    wr16(NOTIFY + 0, 0);
    ctrl_used_idx++;
    assert(g32(RESP_BUF) == RESP_OK_DISPLAY_INFO && msi_count == 3 && irq_line == 0);
    msix_state = 1;
    p16(CTRL_AVAIL + 0, 0);

    // Create a resource, then do virtio reset (device_status = 0):
    // MSI-X table MUST be preserved; vectors/status/queues/resources MUST be reset.
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 42); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 8); p32(REQ_BUF + 36, 8);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);

    wr8(COMMON + 0x14, 0); // device_status = 0
    assert(!vgpu_follows());
    assert(rd8(COMMON + 0x14) == 0);
    assert(rd16(COMMON + 0x10) == 0xffff);
    wr16(COMMON + 0x16, 0);
    assert(rd16(COMMON + 0x1a) == 0xffff);
    assert(rd16(COMMON + 0x1c) == 0);
    // MSI-X table entries preserved
    assert(rd64(MSIX_T + 0) == 0xfee00010ull);
    assert(rd32(MSIX_T + 8) == 0x51 && rd32(MSIX_T + 12) == 0);
    assert(rd32(MSIX_T + 16 + 0) == 0xfee00020u && rd32(MSIX_T + 16 + 8) == 0x52);

    // Re-init without vgpu_reset and confirm resource 42 was freed (creating id 42 succeeds)
    ctrl_avail_idx = ctrl_used_idx = 0;
    memset(ram + CTRL_AVAIL, 0, 4096);
    memset(ram + CTRL_USED, 0, 4096);
    wr8(COMMON + 0x14, 1 | 2);
    wr32(COMMON + 0x08, 0); wr32(COMMON + 0x0c, 1u << 1);
    wr32(COMMON + 0x08, 1); wr32(COMMON + 0x0c, 1u);
    wr8(COMMON + 0x14, 1 | 2 | 8);
    setup_queue(0, 64, CTRL_DESC, CTRL_AVAIL, CTRL_USED);
    wr8(COMMON + 0x14, 1 | 2 | 8 | 4);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 42); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 8); p32(REQ_BUF + 36, 8);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);

    // Machine reset (vgpu_reset) clears MSI-X table and re-masks entries
    vgpu_reset(&cpu);
    assert(rd64(MSIX_T + 0) == 0 && rd32(MSIX_T + 8) == 0 && rd32(MSIX_T + 12) == 1);
    assert(rd32(MSIX_T + 16 + 0) == 0 && rd32(MSIX_T + 16 + 12) == 1);
    msix_state = 0;
}

static void flush_full(u32 id, u32 w, u32 h) {
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, w); p32(REQ_BUF + 36, h);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, id); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, w); p32(REQ_BUF + 36, h);
    p32(REQ_BUF + 40, id); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
}
static void scanout(u32 id, u32 w, u32 h) {
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, w); p32(REQ_BUF + 36, h);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, id);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
}
static u8 pinned_copy[64 * 64 * 4];
static Screen other;
static u8 other_copy[64 * 64 * 4];
static pthread_mutex_t other_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t other_cv = PTHREAD_COND_INITIALIZER;
static int other_state; // 1: has its slot, 2: may exit
static void *other_reader(void *a) { // a second reader thread (the control thread's role): pins its own slot
    (void)a;
    assert(vgpu_screen(&other));
    memcpy(other_copy, other.p, (size_t)other.pitch * other.h);
    pthread_mutex_lock(&other_mu);
    other_state = 1;
    pthread_cond_broadcast(&other_cv);
    while (other_state != 2)
        pthread_cond_wait(&other_cv, &other_mu);
    pthread_mutex_unlock(&other_mu);
    return NULL;
}
static void *short_reader(void *a) { // a control "watch" thread: reads once and exits
    Screen s;
    *(int *)a = vgpu_screen(&s);
    return NULL;
}
static void cursor_hot(u32 hx) {
    ctrl_hdr(REQ_BUF, CMD_UPDATE_CURSOR, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 10); p32(REQ_BUF + 32, 20); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 10); p32(REQ_BUF + 44, hx); p32(REQ_BUF + 48, 0); p32(REQ_BUF + 52, 0);
    cur_submit();
}
/* A reader keeps using the slot it was given (the window copies it after the lock is dropped): flushes, resizes and
   cursor updates must never write or free it until that reader asks again. */
static void test_reader_pins(void) {
    Screen s;
    scanout(1, 64, 64);
    flush_full(1, 64, 64);
    assert(vgpu_screen(&s));
    const u8 *mine = s.p;
    int h = s.h, pitch = s.pitch;
    memcpy(pinned_copy, mine, (size_t)pitch * h);
    pthread_t t;
    assert(!pthread_create(&t, NULL, other_reader, NULL));
    pthread_mutex_lock(&other_mu);
    while (other_state != 1)
        pthread_cond_wait(&other_cv, &other_mu);
    pthread_mutex_unlock(&other_mu);
    for (int i = 0; i < 40; i++) {
        ram[FB_PAGE0 + 0] = (u8)(0x80 + i); // pixel (0,0) changes every frame
        if (i % 3 == 1)
            scanout(1, 32, 32); // smaller and back: sizes change under the readers
        else if (i % 3 == 2)
            scanout(1, 64, 64);
        flush_full(1, 64, 64);
        assert(!memcmp(mine, pinned_copy, (size_t)pitch * h));
        assert(!memcmp(other.p, other_copy, (size_t)other.pitch * other.h));
    }
    pthread_mutex_lock(&other_mu);
    other_state = 2;
    pthread_cond_broadcast(&other_cv);
    pthread_mutex_unlock(&other_mu);
    assert(!pthread_join(t, NULL));
    assert(vgpu_screen(&s) && s.p[0] == (u8)(0x80 + 39)); // asking again gives the newest frame
    assert(s.p != mine); // the last flush could not land in the slot this thread had pinned
    for (int i = 0; i < 20; i++) { // threads that exit give their reader entries back
        int got = 0;
        assert(!pthread_create(&t, NULL, short_reader, &got) && !pthread_join(t, NULL));
        assert(got);
    }

    Pointer p;
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0); // the cursor test freed id 10
    p32(REQ_BUF + 24, 10); p32(REQ_BUF + 28, 1); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 10); p32(REQ_BUF + 28, 1);
    p64(REQ_BUF + 32, CUR_PIXELS); p32(REQ_BUF + 40, 64 * 64 * 4); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    cursor_hot(1);
    assert(vgpu_pointer(&p, NULL, NULL));
    const u8 *cur = p.p;
    u8 cur_copy[64 * 64 * 4];
    memcpy(cur_copy, cur, sizeof cur_copy);
    for (int i = 0; i < 12; i++) {
        ram[CUR_PIXELS + 3] = (u8)(10 + i); // a new cursor picture each time
        ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
        p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
        p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 10); p32(REQ_BUF + 52, 0);
        assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
        cursor_hot(2 + (u32)(i & 1));
        assert(!memcmp(cur, cur_copy, sizeof cur_copy));
    }
    assert(vgpu_pointer(&p, NULL, NULL) && p.p[3] == 21);
}

/* Linux makes the cursor's dumb buffer B8G8R8X8 while its pixels carry alpha: transparent must stay transparent. */
static void test_cursor_x_format(void) {
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 11); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);
    memset(ram + CUR_PIXELS, 0, 64 * 64 * 4); // transparent corner
    ram[CUR_PIXELS + 4] = 10; ram[CUR_PIXELS + 5] = 20; ram[CUR_PIXELS + 6] = 30; ram[CUR_PIXELS + 7] = 255;
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 11); p32(REQ_BUF + 28, 1);
    p64(REQ_BUF + 32, CUR_PIXELS); p32(REQ_BUF + 40, 64 * 64 * 4); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 11); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_UPDATE_CURSOR, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 5); p32(REQ_BUF + 32, 5); p32(REQ_BUF + 36, 0);
    p32(REQ_BUF + 40, 11); p32(REQ_BUF + 44, 0); p32(REQ_BUF + 48, 0); p32(REQ_BUF + 52, 0);
    cur_submit();
    Pointer p;
    assert(vgpu_pointer(&p, NULL, NULL));
    assert(p.p[0] == 0 && p.p[1] == 0 && p.p[2] == 0 && p.p[3] == 0); // not an opaque black box
    assert(p.p[4] == 10 && p.p[5] == 20 && p.p[6] == 30 && p.p[7] == 255);
    assert(p.premult == 1);
}

// Suspend and resume: a scanout and a cursor survive a save, a reset by load and a restore, and the queues go on
// working from where the guest left them.
static void test_suspend_round_trip(void) {
    for (u32 i = 0; i < 64 * 64; i++) { // resource 30's pixels: a pattern per pixel
        u64 off = i * 4, base = off < 8192 ? FB_PAGE0 + off : FB_PAGE2 + (off - 8192);
        ram[base] = (u8)i, ram[base + 1] = (u8)(i >> 3), ram[base + 2] = (u8)(i * 7), ram[base + 3] = 0;
    }
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
    p32(REQ_BUF + 24, 30); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    assert(ctrl_submit(40, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
    p32(REQ_BUF + 24, 30); p32(REQ_BUF + 28, 2);
    p64(REQ_BUF + 32, FB_PAGE0); p32(REQ_BUF + 40, 8192); p32(REQ_BUF + 44, 0);
    p64(REQ_BUF + 48, FB_PAGE2); p32(REQ_BUF + 56, 8192); p32(REQ_BUF + 60, 0);
    assert(ctrl_submit(64, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 30); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 30);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p32(REQ_BUF + 40, 30); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    Screen before;
    assert(vgpu_screen(&before) && before.w == 64 && before.h == 64);
    static u8 want[64 * 64 * 4];
    for (int y = 0; y < 64; y++)
        memcpy(want + y * 256, before.p + y * before.pitch, 256);
    Pointer pc;
    assert(vgpu_pointer(&pc, NULL, NULL)); // resource 11 from test_cursor_x_format
    u8 cur[8];
    memcpy(cur, pc.p, 8);

    char path[] = "/tmp/check_vgpu_snapXXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    Snap *w = snap_create(path);
    assert(w);
    vgpu_save(w);
    assert(!snap_close(w));
    Snap *r = snap_open(path);
    assert(r);
    vgpu_load(r);
    snap_close(r);
    unlink(path);

    Screen after;
    assert(vgpu_screen(&after) && after.w == 64 && after.h == 64);
    for (int y = 0; y < 64; y++)
        assert(!memcmp(want + y * 256, after.p + y * after.pitch, 256));
    assert(vgpu_pointer(&pc, NULL, NULL) && pc.premult == 1 && !memcmp(cur, pc.p, 8));
    // The rings resumed where they were: a new command goes through and the restored backing still transfers.
    ram[FB_PAGE0] = 0x5a;
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 1); p32(REQ_BUF + 36, 1);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 30); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 64); p32(REQ_BUF + 36, 64);
    p32(REQ_BUF + 40, 30); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    assert(vgpu_screen(&after) && after.p[0] == 0x5a);
}

// Zero-copy mmap scanout swap: padded height (640x512 scanned out at 640x480), double-buffering,
// partial update materialization, and re-flush without transfer.
static void test_zerocopy_swap_and_partial(void) {
    enum { W = 640, H = 512, SH = 480, BYTES = W * H * 4, BUF0 = 0x100000, BUF1 = 0x260000 };
    memset(ram + BUF0, 0x33, BYTES);
    memset(ram + BUF1, 0x77, BYTES);
    // Distinct marker pixels at (0,0) and (W-1, SH-1)
    ram[BUF0 + 0] = 0x11; ram[BUF0 + ((SH - 1) * W + (W - 1)) * 4] = 0x22;
    ram[BUF1 + 0] = 0xaa; ram[BUF1 + ((SH - 1) * W + (W - 1)) * 4] = 0xbb;

    for (int k = 0; k < 2; k++) {
        u32 id = 40 + (u32)k;
        u64 buf = k == 0 ? BUF0 : BUF1;
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
        p32(REQ_BUF + 24, id); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, H);
        assert(ctrl_submit(40, 24) == RESP_OK_NODATA);
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
        p32(REQ_BUF + 24, id); p32(REQ_BUF + 28, 1);
        p64(REQ_BUF + 32, buf); p32(REQ_BUF + 40, BYTES); p32(REQ_BUF + 44, 0);
        assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    }

    // Frame 1: res 40 full visible 640x480 transfer + scanout + flush
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 40); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 40);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 40); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);

    Screen s1;
    assert(vgpu_screen(&s1) && s1.w == W && s1.h == SH && s1.seq > 0);
    assert(s1.p[0] == 0x11 && s1.p[(SH - 1) * s1.pitch + (W - 1) * 4] == 0x22);
    u64 seq1 = s1.seq;

    // Frame 2: res 41 full visible 640x480 transfer + scanout + flush
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 41); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 41);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 41); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);

    Screen s2;
    assert(vgpu_screen(&s2) && s2.w == W && s2.h == SH && s2.seq == seq1 + 1);
    assert(s2.p[0] == 0xaa && s2.p[(SH - 1) * s2.pitch + (W - 1) * 4] == 0xbb);

    // Partial update (1x1 at 0,0) on swapped-out res 40 must preserve (W-1, SH-1) == 0x22
    ram[BUF0 + 0] = 0x55;
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, 1); p32(REQ_BUF + 36, 1);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 40); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 40);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 40); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);

    Screen s3;
    assert(vgpu_screen(&s3) && s3.seq == seq1 + 2);
    assert(s3.p[0] == 0x55 && s3.p[(SH - 1) * s3.pitch + (W - 1) * 4] == 0x22);

    // Re-flush res 41 without a new transfer
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 41);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 41); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);

    Screen s4;
    assert(vgpu_screen(&s4) && s4.seq == seq1 + 3);
    assert(s4.p[0] == 0xaa && s4.p[(SH - 1) * s4.pitch + (W - 1) * 4] == 0xbb);

    // Padding-row preservation (Finding #2): write distinct marker into padding rows SH..H-1 of res 40,
    // flush at 640x480, then do a full-visible 640x480 overwrite of res 40 (which swaps with another slot),
    // then expand SET_SCANOUT to 640x512 and flush — padding row SH must keep res 40's original marker,
    // never stale pixels from another buffer!
    memset(ram + BUF0 + SH * W * 4, 0x99, (H - SH) * W * 4);
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, H);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 40); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 40);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 40); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    // Now overwrite only the visible 640x480 of res 40 (triggers full_vis shortcut + tail preservation)
    ram[BUF0 + 0] = 0xc3;
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 40); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    // Expand scanout to full 640x512 and verify padding row SH has 0x99 (not 0x77/0x33/stale)
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, H);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 40);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, H);
    p32(REQ_BUF + 40, 40); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    Screen s5;
    assert(vgpu_screen(&s5) && s5.w == W && s5.h == H);
    assert(s5.p[0] == 0xc3 && s5.p[SH * s5.pitch] == 0x99 && s5.p[(H - 1) * s5.pitch + (W - 1) * 4] == 0x99);

    // Suspend/resume round-trip with a swapped-out mmap resource (Finding #5 & #7c)
    char path[] = "/tmp/check_vgpu_zc_snapXXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);
    Snap *sw = snap_create(path);
    assert(sw);
    vgpu_save(sw);
    assert(!snap_close(sw));
    Snap *sr = snap_open(path);
    assert(sr);
    vgpu_load(sr);
    snap_close(sr);
    unlink(path);
    Screen s6;
    assert(vgpu_screen(&s6) && s6.w == W && s6.h == H);
    assert(s6.p[0] == 0xc3 && s6.p[SH * s6.pitch] == 0x99);
    // Post-resume transfer + flush still works cleanly
    ram[BUF0 + 0] = 0xd4;
    ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, 40); p32(REQ_BUF + 52, 0);
    assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, H);
    p32(REQ_BUF + 40, 40); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    Screen s7;
    assert(vgpu_screen(&s7) && s7.p[0] == 0xd4 && s7.p[SH * s7.pitch] == 0x99);

    // Exhaust NSLOTS (7) and MAX_MMAP_RES (8) by creating & flushing 10 large resources (Finding #4 & #7b)
    for (u32 id = 50; id < 60; id++) {
        ram[BUF0 + 0] = (u8)id;
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_CREATE_2D, 0, 0);
        p32(REQ_BUF + 24, id); p32(REQ_BUF + 28, 2); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
        assert(ctrl_submit(40, 24) == RESP_OK_NODATA);
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_ATTACH_BACKING, 0, 0);
        p32(REQ_BUF + 24, id); p32(REQ_BUF + 28, 1);
        p64(REQ_BUF + 32, BUF0); p32(REQ_BUF + 40, W * SH * 4); p32(REQ_BUF + 44, 0);
        assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
        ctrl_hdr(REQ_BUF, CMD_TRANSFER_TO_HOST_2D, 0, 0);
        p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
        p64(REQ_BUF + 40, 0); p32(REQ_BUF + 48, id); p32(REQ_BUF + 52, 0);
        assert(ctrl_submit(56, 24) == RESP_OK_NODATA);
        ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
        p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
        p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, id);
        assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
        p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
        p32(REQ_BUF + 40, id); p32(REQ_BUF + 44, 0);
        assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
        Screen sm;
        assert(vgpu_screen(&sm) && sm.p[0] == (u8)id);
    }
    // Verify earlier swapped-out resource (id=50, detached when NSLOTS wrapped) still has its exact pixels!
    ctrl_hdr(REQ_BUF, CMD_SET_SCANOUT, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 0); p32(REQ_BUF + 44, 50);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    ctrl_hdr(REQ_BUF, CMD_RESOURCE_FLUSH, 0, 0);
    p32(REQ_BUF + 24, 0); p32(REQ_BUF + 28, 0); p32(REQ_BUF + 32, W); p32(REQ_BUF + 36, SH);
    p32(REQ_BUF + 40, 50); p32(REQ_BUF + 44, 0);
    assert(ctrl_submit(48, 24) == RESP_OK_NODATA);
    Screen s50;
    assert(vgpu_screen(&s50) && s50.p[0] == 50);

    for (u32 id = 50; id < 60; id++) {
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_UNREF, 0, 0);
        p32(REQ_BUF + 24, id); p32(REQ_BUF + 28, 0);
        assert(ctrl_submit(32, 24) == RESP_OK_NODATA);
    }
    for (u32 id = 40; id <= 41; id++) {
        ctrl_hdr(REQ_BUF, CMD_RESOURCE_UNREF, 0, 0);
        p32(REQ_BUF + 24, id); p32(REQ_BUF + 28, 0);
        assert(ctrl_submit(32, 24) == RESP_OK_NODATA);
    }
}

int main(void) {
    negotiate_and_init();
    test_display_and_edid();
    test_scanout_and_formats();
    test_cursor();
    test_reader_pins();
    test_cursor_x_format();
    test_suspend_round_trip();
    test_zerocopy_swap_and_partial();
    test_errors_and_bounds();
    test_resize_and_msix();
    test_ring_wrap();
    test_scanout_crop_and_fragmented_backing();
    test_hostile_indirect_chains();
    test_resource_and_byte_limits();
    test_msix_queue_mask_noirq_and_reset();
    printf("check_vgpu: ok\n");
    return 0;
}
