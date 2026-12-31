// SPDX-License-Identifier: GPL-3.0-only
/* The display driver for Windows XP x64: an XPDM miniport for our display (1234:1111). Windows' own framebuf.dll draws; this
 * lists the sizes and sets them. The first size is always the one the Mac's window asks for (R_NATIVE), and Windows asks for the
 * list again when a program enumerates it (the first answer can be the old list), which is how sftools.exe follows the window. */
#include <ntdef.h>
#include <dderror.h>
#include <devioctl.h>
#include <miniport.h>
#include <ntddvdeo.h>
#include <video.h>

enum { VBE = 0x500, R_ID = 0x600, R_NATIVE = 0x60c, R_CURX = 0x610, R_CURY = 0x614, R_CURON = 0x618, R_CURSIZE = 0x61c, R_CUROFF = 0x620 }; // in BAR 2
enum { CURSOR = 64, CURSOR_BYTES = CURSOR * CURSOR * 4 }; // the largest pointer; its picture is in the last bytes of the display memory
enum { X = 1, Y = 2, BPP = 3, ENABLE = 4, VIRT_W = 6, OFF_X = 8, OFF_Y = 9 }; // VBE registers
typedef struct {
    PUCHAR reg;
    PULONG cur; // the pointer's picture, or NULL
    PHYSICAL_ADDRESS fb;
    ULONG shape; // there is a picture to show
    ULONG fbsize, native, now, bpp; // sizes are width | height << 16
} Dev;
#define SIZE(w, h) ((w) | (h) << 16)
static const ULONG sizes[] = {SIZE(640, 480), SIZE(800, 600), SIZE(1024, 768), SIZE(1152, 864), SIZE(1280, 720), SIZE(1280, 800), SIZE(1280, 960),
    SIZE(1280, 1024), SIZE(1400, 1050), SIZE(1440, 900), SIZE(1600, 900), SIZE(1600, 1200), SIZE(1680, 1050), SIZE(1920, 1080), SIZE(1920, 1200), SIZE(2560, 1440), SIZE(2560, 1600)};
static const UCHAR depths[] = {32, 16, 8};
enum { NSIZES = sizeof sizes / sizeof *sizes, NDEPTHS = sizeof depths };

static void vbe(Dev *d, int r, int v) { VideoPortWriteRegisterUshort((PUSHORT)(d->reg + VBE + r * 2), (USHORT)v); }
static void wr(Dev *d, int r, ULONG v) { VideoPortWriteRegisterUlong((PULONG)(d->reg + r), v); }
static int fits(Dev *d, ULONG s, ULONG bpp) {
    ULONG w = s & 0xffff, h = s >> 16;
    ULONG mw = bpp == 32 ? 4096 : 2560, mh = bpp == 32 ? 4096 : 1600; // the Mac shows fewer colours up to 2560x1600
    return w >= 640 && h >= 480 && w <= mw && h <= mh && w * h * (bpp / 8) <= d->fbsize - CURSOR_BYTES;
}
// The mode's index holds the mode itself: a list that changes between two calls cannot turn one into another. Sizes stop at 4096,
// which leaves bits 13 to 15 of the width free; Windows adds its own flags in bits 30 and 31.
static ULONG index_of(ULONG s, ULONG bpp) { return s | (bpp == 16 ? 1u << 15 : bpp == 8 ? 1u << 14 : 0); }
static void mode_info(ULONG s, ULONG bpp, PVIDEO_MODE_INFORMATION m) {
    VideoPortZeroMemory(m, sizeof *m);
    m->Length = sizeof *m;
    m->ModeIndex = index_of(s, bpp);
    m->VisScreenWidth = m->VideoMemoryBitmapWidth = s & 0xffff;
    m->VisScreenHeight = m->VideoMemoryBitmapHeight = s >> 16;
    m->ScreenStride = (s & 0xffff) * (bpp / 8);
    m->NumberOfPlanes = 1, m->BitsPerPlane = bpp;
    m->Frequency = 60;
    m->XMillimeter = 320, m->YMillimeter = 240;
    m->AttributeFlags = VIDEO_MODE_COLOR | VIDEO_MODE_GRAPHICS;
    if (bpp == 32)
        m->NumberRedBits = m->NumberGreenBits = m->NumberBlueBits = 8, m->RedMask = 0xff0000, m->GreenMask = 0xff00, m->BlueMask = 0xff;
    else if (bpp == 16)
        m->NumberRedBits = m->NumberBlueBits = 5, m->NumberGreenBits = 6, m->RedMask = 0xf800, m->GreenMask = 0x7e0, m->BlueMask = 0x1f;
    else
        m->NumberRedBits = m->NumberGreenBits = m->NumberBlueBits = 6, m->AttributeFlags |= VIDEO_MODE_PALETTE_DRIVEN | VIDEO_MODE_MANAGED_PALETTE;
}
// Puts up to max modes in out, or only counts them (the window can change between the two): the window's size, the size in use (once the window has moved on) and the usual ones.
static ULONG list(Dev *d, PVIDEO_MODE_INFORMATION out, ULONG max) {
    ULONG n = 0;
    for (int k = -2; k < NSIZES; k++) {
        ULONG s = k == -2 ? d->native : k == -1 ? d->now : sizes[k];
        if (k > -2 && s == d->native || k >= 0 && s == d->now)
            continue;
        for (int b = 0; b < NDEPTHS; b++)
            if (n < max && fits(d, s, depths[b])) {
                if (out)
                    mode_info(s, depths[b], &out[n]);
                n++;
            }
    }
    return n;
}
static VP_STATUS set_mode(Dev *d, ULONG i, int keep) { // keep: leave the picture's memory alone
    ULONG bpp = i >> 14 & 1 ? 8 : i >> 15 & 1 ? 16 : 32, s = i & 0x3fff3fff;
    if (!fits(d, s, bpp))
        return ERROR_INVALID_PARAMETER;
    if (!keep)
        d->shape = 0, wr(d, R_CURON, 0); // its picture is cleared too
    vbe(d, ENABLE, 0);
    vbe(d, X, s & 0xffff), vbe(d, Y, s >> 16), vbe(d, BPP, bpp);
    vbe(d, VIRT_W, s & 0xffff), vbe(d, OFF_X, 0), vbe(d, OFF_Y, 0);
    vbe(d, ENABLE, keep ? 0xc1 : 0x41); // on, with linear memory
    vbe(d, VIRT_W, s & 0xffff);
    d->now = s, d->bpp = bpp;
    return NO_ERROR;
}
/* The pointer, which the Mac draws. Without it Windows draws its own into the picture, and that one trails behind the Mac's.
 * framebuf.dll hands over the two 1-bit masks (AND, then XOR) of a black and white pointer, each MaxHeight rows of WidthInBytes.
 * A pointer cannot invert the screen here: those pixels become black with a white edge, as sftools.exe makes them. */
static int bit(const UCHAR *m, ULONG pitch, ULONG x, ULONG y) { return m[y * pitch + (x >> 3)] >> (7 - (x & 7)) & 1; }
static VP_STATUS pointer_shape(Dev *d, PVIDEO_POINTER_ATTRIBUTES a, ULONG len) {
    ULONG w = a->Width, h = a->Height, pitch = a->WidthInBytes;
    if (!d->cur || !(a->Flags & VIDEO_MODE_MONO_POINTER) || !w || !h || w > CURSOR || h > CURSOR || pitch < (w + 7) / 8 || pitch > CURSOR ||
        len < FIELD_OFFSET(VIDEO_POINTER_ATTRIBUTES, Pixels) + 2 * pitch * h)
        return ERROR_INVALID_PARAMETER;
    const UCHAR *and = a->Pixels, *xor = and + pitch * h;
    for (ULONG y = 0; y < h; y++)
        for (ULONG x = 0; x < w; x++) {
            int keep = bit(and, pitch, x, y), on = bit(xor, pitch, x, y);
            ULONG c = !keep && on ? 0xffffffff : 0xff000000;
            if (keep && !on)
                c = x && bit(and, pitch, x - 1, y) && bit(xor, pitch, x - 1, y) || x + 1 < w && bit(and, pitch, x + 1, y) && bit(xor, pitch, x + 1, y) ||
                    y && bit(and, pitch, x, y - 1) && bit(xor, pitch, x, y - 1) || y + 1 < h && bit(and, pitch, x, y + 1) && bit(xor, pitch, x, y + 1) ? 0xffffffff : 0;
            VideoPortWriteRegisterUlong(d->cur + y * w + x, c);
        }
    d->shape = 1;
    wr(d, R_CUROFF, d->fbsize - CURSOR_BYTES);
    wr(d, R_CURSIZE, w | h << 16); // the new picture from here on
    wr(d, R_CURX, (ULONG)(LONG)a->Column), wr(d, R_CURY, (ULONG)(LONG)a->Row);
    wr(d, R_CURON, a->Enable != 0);
    return NO_ERROR;
}
static VP_STATUS NTAPI find(PVOID ext, PVOID ctx, PWSTR args, PVIDEO_PORT_CONFIG_INFO c, PUCHAR again) {
    Dev *d = ext;
    VIDEO_ACCESS_RANGE r[8]; // the two BARs, and the legacy VGA ranges if Windows adds them
    ULONG slot = 0;
    VideoPortZeroMemory(r, sizeof r);
    if (c->Length < sizeof *c)
        return ERROR_INVALID_PARAMETER;
    if (VideoPortGetAccessRanges(d, 0, NULL, 8, r, NULL, NULL, &slot) != NO_ERROR)
        return ERROR_DEV_NOT_EXIST;
    for (int k = 0; k < 8; k++) {
        if (r[k].RangeInIoSpace || !r[k].RangeLength)
            continue;
        if (r[k].RangeLength >= 1 << 20)
            d->fb = r[k].RangeStart, d->fbsize = r[k].RangeLength;
        else if (!d->reg && r[k].RangeLength == 4096)
            d->reg = VideoPortGetDeviceBase(d, r[k].RangeStart, r[k].RangeLength, VIDEO_MEMORY_SPACE_MEMORY);
    }
    if (!d->reg || !d->fbsize || VideoPortReadRegisterUlong((PULONG)(d->reg + R_ID)) != 0x53464450) { // "SFDP"
        if (d->reg)
            VideoPortFreeDeviceBase(d, d->reg);
        return ERROR_DEV_NOT_EXIST;
    }
    PHYSICAL_ADDRESS cur = d->fb;
    cur.QuadPart += d->fbsize - CURSOR_BYTES;
    d->cur = VideoPortGetDeviceBase(d, cur, CURSOR_BYTES, VIDEO_MEMORY_SPACE_MEMORY);
    d->native = VideoPortReadRegisterUlong((PULONG)(d->reg + R_NATIVE));
    c->NumEmulatorAccessEntries = 0, c->EmulatorAccessEntries = NULL, c->EmulatorAccessEntriesContext = 0;
    c->VdmPhysicalVideoMemoryAddress.QuadPart = 0, c->VdmPhysicalVideoMemoryLength = 0;
    c->HardwareStateSize = 0;
    ULONG mem = d->fbsize;
    static WCHAR chip[] = L"Superfast", name[] = L"Superfast Display";
    VideoPortSetRegistryParameters(d, (PWSTR)L"HardwareInformation.MemorySize", &mem, sizeof mem);
    VideoPortSetRegistryParameters(d, (PWSTR)L"HardwareInformation.ChipType", chip, sizeof chip);
    VideoPortSetRegistryParameters(d, (PWSTR)L"HardwareInformation.AdapterString", name, sizeof name);
    *again = 0;
    return NO_ERROR;
}
static BOOLEAN NTAPI init(PVOID ext) { return TRUE; }
static BOOLEAN NTAPI reset_hw(PVOID ext, ULONG cols, ULONG rows) { // before the stop screen: back to VGA, and the HAL sets text mode
    wr(ext, R_CURON, 0);
    vbe(ext, ENABLE, 0);
    return FALSE;
}
// No standby or hibernation, as with Windows' own VGA driver: a machine with a legacy BIOS cannot wake from them yet.
static VP_STATUS NTAPI get_power(PVOID ext, ULONG id, PVIDEO_POWER_MANAGEMENT p) {
    return p->PowerState == VideoPowerStandBy || p->PowerState == VideoPowerSuspend || p->PowerState == VideoPowerHibernate ? ERROR_INVALID_FUNCTION : NO_ERROR;
}
static VP_STATUS NTAPI set_power(PVOID ext, ULONG id, PVIDEO_POWER_MANAGEMENT p) {
    Dev *d = ext;
    if (p->PowerState == VideoPowerOn && d->now && !(VideoPortReadRegisterUshort((PUSHORT)(d->reg + VBE + ENABLE * 2)) & 1))
        set_mode(d, index_of(d->now, d->bpp), 1);
    return NO_ERROR;
}
static VP_STATUS NTAPI child(PVOID ext, PVIDEO_CHILD_ENUM_INFO i, PVIDEO_CHILD_TYPE type, PUCHAR desc, PULONG uid, PULONG unused) {
    return ERROR_NO_MORE_DEVICES; // no monitor to ask: Windows would leave out the sizes above what its EDID says
}
static BOOLEAN NTAPI start_io(PVOID ext, PVIDEO_REQUEST_PACKET q) {
    Dev *d = ext;
    PVOID in = q->InputBuffer, out = q->OutputBuffer;
    ULONG il = q->InputBufferLength, ol = q->OutputBufferLength;
    VP_STATUS st = ERROR_INSUFFICIENT_BUFFER;
    ULONG_PTR done = 0;
    switch (q->IoControlCode) {
    case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
        if (ol < sizeof(VIDEO_NUM_MODES))
            break;
        d->native = VideoPortReadRegisterUlong((PULONG)(d->reg + R_NATIVE));
        ((PVIDEO_NUM_MODES)out)->NumModes = list(d, NULL, ~0u);
        ((PVIDEO_NUM_MODES)out)->ModeInformationLength = sizeof(VIDEO_MODE_INFORMATION);
        done = sizeof(VIDEO_NUM_MODES), st = NO_ERROR;
        break;
    case IOCTL_VIDEO_QUERY_AVAIL_MODES: {
        ULONG n = list(d, out, ol / sizeof(VIDEO_MODE_INFORMATION));
        if (!n)
            break;
        done = n * sizeof(VIDEO_MODE_INFORMATION), st = NO_ERROR;
        break;
    }
    case IOCTL_VIDEO_QUERY_CURRENT_MODE:
        if (ol < sizeof(VIDEO_MODE_INFORMATION))
            break;
        if (!d->now) {
            st = ERROR_INVALID_FUNCTION;
            break;
        }
        mode_info(d->now, d->bpp, out);
        done = sizeof(VIDEO_MODE_INFORMATION), st = NO_ERROR;
        break;
    case IOCTL_VIDEO_SET_CURRENT_MODE:
        if (il < sizeof(VIDEO_MODE))
            break;
        st = set_mode(d, ((PVIDEO_MODE)in)->RequestedMode, 0);
        break;
    case IOCTL_VIDEO_RESET_DEVICE:
        d->shape = 0, wr(d, R_CURON, 0);
        vbe(d, ENABLE, 0);
        st = NO_ERROR;
        break;
    case IOCTL_VIDEO_MAP_VIDEO_MEMORY: {
        if (il < sizeof(VIDEO_MEMORY) || ol < sizeof(VIDEO_MEMORY_INFORMATION))
            break;
        PVIDEO_MEMORY_INFORMATION m = out;
        PVOID at = ((PVIDEO_MEMORY)in)->RequestedVirtualAddress;
        ULONG len = d->fbsize - CURSOR_BYTES, space = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_P6CACHE;
        st = VideoPortMapMemory(d, d->fb, &len, &space, &at);
        if (st != NO_ERROR)
            break;
        m->VideoRamBase = m->FrameBufferBase = at;
        m->VideoRamLength = m->FrameBufferLength = len;
        done = sizeof *m;
        break;
    }
    case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
        if (il < sizeof(VIDEO_MEMORY))
            break;
        st = VideoPortUnmapMemory(d, ((PVIDEO_MEMORY)in)->RequestedVirtualAddress, 0);
        break;
    case IOCTL_VIDEO_SET_COLOR_REGISTERS: { // 256 colours
        PVIDEO_CLUT c = in;
        if (il < sizeof(VIDEO_CLUT) || il < FIELD_OFFSET(VIDEO_CLUT, LookupTable) + c->NumEntries * sizeof c->LookupTable[0])
            break;
        if (c->FirstEntry + c->NumEntries > 256) {
            st = ERROR_INVALID_PARAMETER;
            break;
        }
        VideoPortWritePortUchar((PUCHAR)0x3c8, (UCHAR)c->FirstEntry);
        for (int k = 0; k < c->NumEntries; k++) {
            VideoPortWritePortUchar((PUCHAR)0x3c9, c->LookupTable[k].RgbArray.Red);
            VideoPortWritePortUchar((PUCHAR)0x3c9, c->LookupTable[k].RgbArray.Green);
            VideoPortWritePortUchar((PUCHAR)0x3c9, c->LookupTable[k].RgbArray.Blue);
        }
        st = NO_ERROR;
        break;
    }
    case IOCTL_VIDEO_QUERY_POINTER_CAPABILITIES: {
        PVIDEO_POINTER_CAPABILITIES c = out;
        if (ol < sizeof *c)
            break;
        if (!d->cur) {
            st = ERROR_INVALID_FUNCTION;
            break;
        }
        c->Flags = VIDEO_MODE_ASYNC_POINTER | VIDEO_MODE_MONO_POINTER; // Windows draws the others itself: 32-bit colour, and any with a shadow
        c->MaxWidth = c->MaxHeight = CURSOR;
        c->HWPtrBitmapStart = c->HWPtrBitmapEnd = ~0u; // not in memory that Windows may use
        done = sizeof *c, st = NO_ERROR;
        break;
    }
    case IOCTL_VIDEO_SET_POINTER_ATTR:
        if (il >= sizeof(VIDEO_POINTER_ATTRIBUTES))
            st = pointer_shape(d, in, il);
        break;
    case IOCTL_VIDEO_SET_POINTER_POSITION: {
        PVIDEO_POINTER_POSITION p = in;
        if (il < sizeof *p)
            break;
        wr(d, R_CURX, (ULONG)(LONG)p->Column), wr(d, R_CURY, (ULONG)(LONG)p->Row);
        wr(d, R_CURON, d->shape); // moving also shows it again
        st = NO_ERROR;
        break;
    }
    case IOCTL_VIDEO_ENABLE_POINTER:
    case IOCTL_VIDEO_DISABLE_POINTER:
        wr(d, R_CURON, q->IoControlCode == IOCTL_VIDEO_ENABLE_POINTER && d->shape);
        st = NO_ERROR;
        break;
    default:
        st = ERROR_INVALID_FUNCTION;
    }
    q->StatusBlock->Status = st;
    q->StatusBlock->Information = done;
    return TRUE;
}
ULONG NTAPI DriverEntry(PVOID a, PVOID b) {
    VIDEO_HW_INITIALIZATION_DATA h;
    VideoPortZeroMemory(&h, sizeof h);
    h.HwInitDataSize = sizeof h;
    h.AdapterInterfaceType = PCIBus;
    h.HwFindAdapter = find, h.HwInitialize = init, h.HwStartIO = start_io, h.HwResetHw = reset_hw;
    h.HwGetPowerState = get_power, h.HwSetPowerState = set_power, h.HwGetVideoChildDescriptor = child;
    h.HwDeviceExtensionSize = sizeof(Dev);
    return VideoPortInitialize(a, b, &h, NULL);
}
