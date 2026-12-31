// SPDX-License-Identifier: GPL-3.0-only
// Windows display-only driver for Superfast's display: its own refresh interrupt and a hardware pointer. Windows still draws in software.
#include <ntddk.h>
#include <windef.h>
#include <ntstrsafe.h>
#include <dispmprt.h>
#include <dderror.h>
#include <devioctl.h>
#ifdef SF_WIN7 // Windows 7 (WDDM 1.1): no no-execute pool, no MmMapIoSpaceEx, no handover of the firmware's screen
#define NonPagedPoolNx NonPagedPool
#define MmMapIoSpaceEx(a, n, p) MmMapIoSpace(a, n, (p) & PAGE_WRITECOMBINE ? MmWriteCombined : MmNonCached)
#endif

static void copy(void *d, const void *s, SIZE_T n) { __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory"); } // Superfast runs this at full speed

// What displib.lib's stack checks need; the kit's own version brings a load configuration that lld does not fill in.
UINT_PTR __security_cookie = 0x2B992DDFA232;
__attribute__((naked)) void __security_check_cookie(UINT_PTR v) { __asm__("cmpq __security_cookie(%rip), %rcx\n jne 1f\n ret\n1: int3"); }

#ifdef SAY // to Superfast's firmware log (FW_LOG=1 with -s's Q35_LOG)
static void say(const char *f, ...) {
    char b[160];
    va_list a;
    va_start(a, f);
    RtlStringCbVPrintfA(b, sizeof b, f, a);
    for (char *p = b; *p; p++)
        __asm__ volatile("outb %b0, %w1" : : "a"(*p), "Nd"(0x402));
}
#else
#define say(...) ((void)0)
#endif

#if defined TRACING && defined SAY
#define SEEN(n) say("> " n "\n")
#else
#define SEEN(n) ((void)0)
#endif
enum { R_ID = 0x600, R_VSYNC = 0x604, R_HZ = 0x608, R_NATIVE = 0x60c, R_CURX = 0x610, R_CURY = 0x614, R_CURON = 0x618, R_CURSIZE = 0x61c, R_CUROFF = 0x620, R_CHANGES = 0x624, R_SCALE = 0x628 }; // R_CHANGES counts changes of R_NATIVE (the Mac's window)
enum { VBE = 0x500, CURSOR_MAX = 64 };

#ifdef SF_FULL
#include "sfgpu.h"
#endif
typedef struct {
    DXGKRNL_INTERFACE dx;
    DXGK_START_INFO start;
    DXGK_DISPLAY_INFORMATION post;
    volatile UCHAR *reg, *fb;
    PHYSICAL_ADDRESS fbpa;
    ULONG fbsize, w, h, pitch, hz, curoff;
    BOOLEAN visible, vsync, started, curshape;
    D3DDDI_VIDEO_PRESENT_TARGET_ID target;
#ifdef SF_FULL
    SfShared *sh;
    KSPIN_LOCK lock;
    volatile LONG ids;
    ULONG fence, preempt, vsyncs, shown, changes;
    volatile LONG replug; // the Mac's window changed size: the monitor goes and comes back with the new size
    PHYSICAL_ADDRESS address; // of what is shown
#endif
} Dev;

typedef struct { USHORT w, h; } Mode;
static const Mode modes[] = {{1024, 768}, {1152, 864}, {1280, 720}, {1280, 800}, {1280, 1024}, {1440, 900}, {1600, 900}, {1680, 1050}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {2560, 1600}};
enum { NMODES = sizeof modes / sizeof *modes };

static ULONG rd(Dev *d, ULONG r) { return READ_REGISTER_ULONG((volatile ULONG *)(d->reg + r)); }
static void wr(Dev *d, ULONG r, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(d->reg + r), v); }
static void vbe(Dev *d, int i, USHORT v) { WRITE_REGISTER_USHORT((volatile USHORT *)(d->reg + VBE + i * 2), v); }
static void set_mode(Dev *d, ULONG w, ULONG h) {
    vbe(d, 4, 0);
    vbe(d, 1, (USHORT)w), vbe(d, 2, (USHORT)h), vbe(d, 3, 32);
    vbe(d, 4, 0x41); // on, linear
    vbe(d, 6, (USHORT)w), vbe(d, 8, 0), vbe(d, 9, 0);
    d->w = w, d->h = h, d->pitch = w * 4;
}

/* ---- the device ---- */
#ifdef SF_FULL
static BOOLEAN gpu_start(Dev *d);
static void gpu_stop(Dev *d);
#endif
static NTSTATUS add(IN_CONST_PDEVICE_OBJECT pdo, OUT_PPVOID ctx) {
    Dev *d = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof *d, 'psfS');
    UNREFERENCED_PARAMETER(pdo);
    if (!d)
        return STATUS_NO_MEMORY;
    RtlZeroMemory(d, sizeof *d);
    *ctx = d;
    return STATUS_SUCCESS;
}
static NTSTATUS remove_(IN_CONST_PVOID ctx) {
    ExFreePoolWithTag((void *)ctx, 'psfS');
    return STATUS_SUCCESS;
}
static NTSTATUS start(IN_CONST_PVOID ctx, IN_PDXGK_START_INFO si, IN_PDXGKRNL_INTERFACE dx, OUT_PULONG sources, OUT_PULONG children) {
    Dev *d = (Dev *)ctx;
    DXGK_DEVICE_INFO info;
    NTSTATUS s;
    RtlCopyMemory(&d->dx, dx, sizeof d->dx);
    d->start = *si;
    say("sfdisp: start\n");
    s = d->dx.DxgkCbGetDeviceInformation(d->dx.DeviceHandle, &info);
    if (!NT_SUCCESS(s))
        return s;
    for (ULONG i = 0; info.TranslatedResourceList && i < info.TranslatedResourceList->List[0].PartialResourceList.Count; i++) {
        CM_PARTIAL_RESOURCE_DESCRIPTOR *r = &info.TranslatedResourceList->List[0].PartialResourceList.PartialDescriptors[i];
        if (r->Type != CmResourceTypeMemory)
            continue;
        if (r->u.Memory.Length >= 1 << 20)
            d->fbpa = r->u.Memory.Start, d->fbsize = r->u.Memory.Length;
        else if (!d->reg)
            d->reg = MmMapIoSpaceEx(r->u.Memory.Start, r->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (!d->reg || !d->fbsize || rd(d, R_ID) != 'SFDP')
        return STATUS_GRAPHICS_DRIVER_MISMATCH;
    d->fb = MmMapIoSpaceEx(d->fbpa, d->fbsize, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!d->fb)
        return STATUS_NO_MEMORY;
#ifndef SF_WIN7
    d->dx.DxgkCbAcquirePostDisplayOwnership(d->dx.DeviceHandle, &d->post);
#endif
    d->hz = rd(d, R_HZ);
    d->curoff = d->fbsize - CURSOR_MAX * CURSOR_MAX * 4;
    d->w = d->post.Width, d->h = d->post.Height, d->pitch = d->post.Pitch;
    if (!d->w)
        set_mode(d, 1280, 800);
#ifdef SF_FULL
    if (!gpu_start(d))
        return STATUS_NO_MEMORY;
    d->changes = rd(d, R_CHANGES); // also tells the Mac that this Windows follows its window's size
#endif
    d->started = TRUE;
    say("sfdisp: started %dx%d\n", d->w, d->h);
    *sources = *children = 1;
    return STATUS_SUCCESS;
}
static void unmap(Dev *d) {
    if (d->reg) {
#ifdef SF_FULL
        gpu_stop(d);
#endif
        wr(d, R_VSYNC, 0), wr(d, R_CURON, 0);
        MmUnmapIoSpace((void *)d->reg, 4096);
    }
    if (d->fb)
        MmUnmapIoSpace((void *)d->fb, d->fbsize);
    d->reg = d->fb = 0, d->started = FALSE;
}
static NTSTATUS stop(IN_CONST_PVOID ctx) {
    unmap((Dev *)ctx);
    return STATUS_SUCCESS;
}
#ifndef SF_WIN7
static NTSTATUS stop_release(PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID t, PDXGK_DISPLAY_INFORMATION i) {
    Dev *d = ctx;
    i->Width = d->w, i->Height = d->h, i->Pitch = d->pitch, i->ColorFormat = D3DDDIFMT_X8R8G8B8;
    i->PhysicAddress = d->fbpa, i->TargetId = t, i->AcpiId = d->post.AcpiId;
    unmap(d);
    return STATUS_SUCCESS;
}
#endif
static NTSTATUS ioctl_(IN_CONST_PVOID ctx, IN_ULONG src, IN_PVIDEO_REQUEST_PACKET p) { return STATUS_NOT_SUPPORTED; }
#ifndef SF_FULL
static BOOLEAN isr(IN_CONST_PVOID ctx, IN_ULONG msg) { // a message for each refresh
    Dev *d = (Dev *)ctx;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA n;
    if (!d->started)
        return FALSE;
    if (!d->vsync)
        return TRUE;
    RtlZeroMemory(&n, sizeof n);
    n.InterruptType = DXGK_INTERRUPT_DISPLAYONLY_VSYNC;
    n.DisplayOnlyVsync.VidPnTargetId = 0;
    d->dx.DxgkCbNotifyInterrupt(d->dx.DeviceHandle, &n);
    d->dx.DxgkCbQueueDpc(d->dx.DeviceHandle);
    return TRUE;
}
static void dpc(IN_CONST_PVOID ctx) {
    Dev *d = (Dev *)ctx;
    d->dx.DxgkCbNotifyDpc(d->dx.DeviceHandle);
}
static NTSTATUS control_interrupt(IN_CONST_HANDLE h, IN_CONST_DXGK_INTERRUPT_TYPE t, IN_BOOLEAN on) {
    Dev *d = (Dev *)h;
    if (t != DXGK_INTERRUPT_DISPLAYONLY_VSYNC)
        return STATUS_NOT_SUPPORTED;
    d->vsync = on;
    wr(d, R_VSYNC, on);
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS scanline(IN_CONST_HANDLE h, INOUT_PDXGKARG_GETSCANLINE a) {
    Dev *d = (Dev *)h;
    LARGE_INTEGER f, t = KeQueryPerformanceCounter(&f);
    ULONG lines = d->h + 30, l = (ULONG)(t.QuadPart * d->hz % f.QuadPart * lines / f.QuadPart);
    a->InVerticalBlank = l >= d->h;
    a->ScanLine = l >= d->h ? d->h : l;
    return STATUS_SUCCESS;
}

/* ---- the monitor ---- */
static NTSTATUS relations(IN_CONST_PVOID ctx, PDXGK_CHILD_DESCRIPTOR c, ULONG size) {
    if (size < 2 * sizeof *c)
        return STATUS_BUFFER_TOO_SMALL;
    c->ChildDeviceType = TypeVideoOutput;
    c->ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;
    c->ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_HD15;
    c->ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
    c->ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
    c->AcpiUid = 0, c->ChildUid = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS child_status(IN_CONST_PVOID ctx, INOUT_PDXGK_CHILD_STATUS s, IN_BOOLEAN quick) {
    if (s->Type != StatusConnection)
        return STATUS_NOT_SUPPORTED;
    s->HotPlug.Connected = TRUE;
    return STATUS_SUCCESS;
}
static void edid(Dev *d, UCHAR *e) { // a monitor of the native size; a longer line than the picture, as a real one has
    static const UCHAR head[54] = {0, 255, 255, 255, 255, 255, 255, 0, 0x4e, 0x66, 1, 0, 1, 0, 0, 0, 51, 36, 1, 4, 0xa5, 52, 32, 120, 6, 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    static const UCHAR name[18] = {0, 0, 0, 0xfc, 0, 'S', 'u', 'p', 'e', 'r', 'f', 'a', 's', 't', 10, ' ', ' ', ' '}, none[18] = {0, 0, 0, 0x10};
    ULONG n = rd(d, R_NATIVE), w = n & 0xffff, h = n >> 16, hb = 160, vb = 35, clk = (ULONG)((ULONGLONG)(w + hb) * (h + vb) * d->hz / 10000), sum = 0;
    // Windows takes its scale (100 %, 200 %) from the monitor's size: on a Retina screen (R_SCALE 200) that of a real one, else 52 by 32 cm
    ULONG pct = rd(d, R_SCALE), mw = 520, mh = 320;
    if (pct >= 125 && pct <= 400)
        mw = w * 635 / (24 * pct), mh = h * 635 / (24 * pct);
    if (clk > 0xffff)
        clk = 0xffff;
    RtlCopyMemory(e, head, 54);
    e[21] = (UCHAR)(mw / 10), e[22] = (UCHAR)(mh / 10);
    e[12] = (UCHAR)w, e[13] = (UCHAR)(w >> 8), e[14] = (UCHAR)h, e[15] = (UCHAR)(h >> 8); // a monitor of each size: Windows gives it its preferred mode
    UCHAR t[18] = {(UCHAR)clk, (UCHAR)(clk >> 8), (UCHAR)w, (UCHAR)hb, (UCHAR)(w >> 8 << 4 | hb >> 8), (UCHAR)h, (UCHAR)vb, (UCHAR)(h >> 8 << 4), 48, 32, 0x35, 0, (UCHAR)mw, (UCHAR)mh, (UCHAR)(mw >> 8 << 4 | mh >> 8), 0, 0, 0x1a};
    RtlCopyMemory(e + 54, t, 18), RtlCopyMemory(e + 72, name, 18), RtlCopyMemory(e + 90, none, 18), RtlCopyMemory(e + 108, none, 18);
    e[126] = 0;
    for (int i = 0; i < 127; i++)
        sum += e[i];
    e[127] = (UCHAR)(0 - sum);
}
static NTSTATUS descriptor(IN_CONST_PVOID ctx, IN_ULONG uid, INOUT_PDXGK_DEVICE_DESCRIPTOR x) {
    UCHAR e[128];
    if (x->DescriptorOffset >= 128)
        return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    edid((Dev *)ctx, e);
    x->DescriptorLength = min(x->DescriptorLength, 128 - x->DescriptorOffset);
    RtlCopyMemory(x->DescriptorBuffer, e + x->DescriptorOffset, x->DescriptorLength);
    return STATUS_SUCCESS;
}
static NTSTATUS power(IN_CONST_PVOID ctx, IN_ULONG uid, IN_DEVICE_POWER_STATE s, IN_POWER_ACTION a) {
    Dev *d = (Dev *)ctx;
    if (uid == DISPLAY_ADAPTER_HW_ID && s == PowerDeviceD0 && d->started)
        set_mode(d, d->w, d->h);
    return STATUS_SUCCESS;
}
static void reset(IN_CONST_PVOID ctx) {}
static void unload(void) {}
static NTSTATUS interface_(IN_CONST_PVOID ctx, IN_PQUERY_INTERFACE q) { return STATUS_NOT_SUPPORTED; }
#ifndef SF_FULL
static NTSTATUS caps(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_QUERYADAPTERINFO a) {
    DXGK_DRIVERCAPS *c = a->pOutputData;
    if (a->Type != DXGKQAITYPE_DRIVERCAPS)
        return STATUS_NOT_SUPPORTED;
    if (a->OutputDataSize < sizeof *c)
        return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(c, sizeof *c);
    c->WDDMVersion = DXGKDDI_WDDMv1_2;
    c->HighestAcceptableAddress.QuadPart = -1;
    c->SupportNonVGA = TRUE;
    c->MaxPointerWidth = c->MaxPointerHeight = CURSOR_MAX;
    c->PointerCaps.Color = 1;
    return STATUS_SUCCESS;
}
#endif

/* ---- the pointer ---- */
static NTSTATUS pointer_position(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETPOINTERPOSITION a) {
    Dev *d = (Dev *)h;
    if (a->Flags.Visible)
        wr(d, R_CURX, (ULONG)a->X), wr(d, R_CURY, (ULONG)a->Y);
    wr(d, R_CURON, a->Flags.Visible && d->curshape);
    return STATUS_SUCCESS;
}
static NTSTATUS pointer_shape(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETPOINTERSHAPE a) { SEEN("pointer_shape");
    Dev *d = (Dev *)h;
    if (!a->Flags.Color || a->Width > CURSOR_MAX || a->Height > CURSOR_MAX)
        return STATUS_NOT_SUPPORTED;
#ifdef SF_WIN7
    if (!a->Width || !a->Height)
        return STATUS_NOT_SUPPORTED;
#endif
    for (ULONG y = 0; y < a->Height; y++)
        copy((UCHAR *)d->fb + d->curoff + y * a->Width * 4, (const UCHAR *)a->pPixels + y * a->Pitch, a->Width * 4);
    d->curshape = TRUE;
    wr(d, R_CUROFF, d->curoff);
#ifdef SF_WIN7 // Windows 7 pads the picture, so the position it gives is not the tip's: bits 8-15 and 24-31 say where that is
    wr(d, R_CURSIZE, a->Width | min(a->XHot, a->Width - 1) << 8 | a->Height << 16 | min(a->YHot, a->Height - 1) << 24);
#else
    wr(d, R_CURSIZE, a->Width | a->Height << 16); // the new picture from here on
#endif
    return STATUS_SUCCESS;
}

#ifndef SF_FULL
/* ---- pictures ---- */
static NTSTATUS present(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_PRESENT_DISPLAYONLY a) {
    Dev *d = (Dev *)h;
    const UCHAR *src = a->pSource;
    NTSTATUS s = STATUS_SUCCESS;
    if (!d->visible || a->BytesPerPixel != 4)
        return STATUS_SUCCESS;
    __try {
        for (ULONG i = 0; i < a->NumMoves + a->NumDirtyRects; i++) {
            RECT r = i < a->NumMoves ? a->pMoves[i].DestRect : a->pDirtyRect[i - a->NumMoves];
            LONG x0 = max(r.left, 0), x1 = min(r.right, (LONG)d->w), y1 = min(r.bottom, (LONG)d->h);
            if (x1 <= x0)
                continue;
            for (LONG y = max(r.top, 0); y < y1; y++)
                copy((UCHAR *)d->fb + (SIZE_T)y * d->pitch + x0 * 4, src + (SSIZE_T)y * a->Pitch + x0 * 4, (SIZE_T)(x1 - x0) * 4);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s = GetExceptionCode();
    }
    return s;
}
static NTSTATUS visibility(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY a) {
    Dev *d = (Dev *)h;
    d->visible = a->Visible;
    if (!a->Visible)
        RtlZeroMemory((void *)d->fb, (SIZE_T)d->pitch * d->h);
    return STATUS_SUCCESS;
}
#endif

/* ---- modes ---- */
static void signal(Dev *d, D3DKMDT_VIDEO_SIGNAL_INFO *v, ULONG w, ULONG h) {
    v->VideoStandard = D3DKMDT_VSS_OTHER;
    v->TotalSize.cx = v->ActiveSize.cx = w;
    v->TotalSize.cy = v->ActiveSize.cy = h;
    v->VSyncFreq.Numerator = d->hz * 1000, v->VSyncFreq.Denominator = 1000;
    v->HSyncFreq.Numerator = d->hz * h * 1000, v->HSyncFreq.Denominator = 1000;
    v->PixelRate = (SIZE_T)w * h * d->hz;
    v->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}
static int mode_at(Dev *d, ULONG i, Mode *m) { // the Mac's choice first
    ULONG n = rd(d, R_NATIVE);
    Mode native = {(USHORT)n, (USHORT)(n >> 16)};
    if (i == 0) {
        *m = native;
        return 1;
    }
    if (i > NMODES)
        return 0;
    *m = modes[i - 1];
    if (m->w == native.w && m->h == native.h)
        m->w = 0;
    return 1;
}
static NTSTATUS supported(IN_CONST_HANDLE h, INOUT_PDXGKARG_ISSUPPORTEDVIDPN a) { SEEN("supported");
    Dev *d = (Dev *)h;
    const DXGK_VIDPN_INTERFACE *vi;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    D3DKMDT_HVIDPNTOPOLOGY top;
    SIZE_T n = 0;
    NTSTATUS s;
    a->IsVidPnSupported = FALSE;
    if (!a->hDesiredVidPn) {
        a->IsVidPnSupported = TRUE;
        return STATUS_SUCCESS;
    }
    s = d->dx.DxgkCbQueryVidPnInterface(a->hDesiredVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (NT_SUCCESS(s))
        s = vi->pfnGetTopology(a->hDesiredVidPn, &top, &ti);
    if (NT_SUCCESS(s))
        s = ti->pfnGetNumPathsFromSource(top, 0, &n);
    if (NT_SUCCESS(s))
        a->IsVidPnSupported = n <= 1;
    return s;
}
static NTSTATUS recommend_vidpn(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST a) { SEEN("recommend_vidpn"); return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN; }
static NTSTATUS source_modes(Dev *d, D3DKMDT_HVIDPN v, const DXGK_VIDPN_INTERFACE *vi, ULONG src, const D3DKMDT_VIDPN_TARGET_MODE *pin) {
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
    D3DKMDT_HVIDPNSOURCEMODESET set;
    D3DKMDT_VIDPN_SOURCE_MODE *m;
    Mode q;
    NTSTATUS s = vi->pfnCreateNewSourceModeSet(v, src, &set, &si);
    if (!NT_SUCCESS(s))
        return s;
    for (ULONG i = 0; mode_at(d, i, &q); i++) {
        if (!q.w || (pin && (pin->VideoSignalInfo.ActiveSize.cx != q.w || pin->VideoSignalInfo.ActiveSize.cy != q.h)))
            continue;
        s = si->pfnCreateNewModeInfo(set, &m);
        if (!NT_SUCCESS(s))
            goto bad;
        m->Type = D3DKMDT_RMT_GRAPHICS;
        m->Format.Graphics.PrimSurfSize.cx = m->Format.Graphics.VisibleRegionSize.cx = q.w;
        m->Format.Graphics.PrimSurfSize.cy = m->Format.Graphics.VisibleRegionSize.cy = q.h;
        m->Format.Graphics.Stride = q.w * 4;
        m->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        m->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
        m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
        s = si->pfnAddMode(set, m);
        if (!NT_SUCCESS(s)) {
            si->pfnReleaseModeInfo(set, m);
            if (s != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
                goto bad;
        }
    }
    s = vi->pfnAssignSourceModeSet(v, src, set);
    if (NT_SUCCESS(s))
        return s;
bad:
    vi->pfnReleaseSourceModeSet(v, set);
    return s;
}
static NTSTATUS target_modes(Dev *d, D3DKMDT_HVIDPN v, const DXGK_VIDPN_INTERFACE *vi, ULONG t, const D3DKMDT_VIDPN_SOURCE_MODE *pin) {
    const DXGK_VIDPNTARGETMODESET_INTERFACE *ti;
    D3DKMDT_HVIDPNTARGETMODESET set;
    D3DKMDT_VIDPN_TARGET_MODE *m;
    Mode q;
    NTSTATUS s = vi->pfnCreateNewTargetModeSet(v, t, &set, &ti);
    if (!NT_SUCCESS(s))
        return s;
    for (ULONG i = 0; mode_at(d, i, &q); i++) {
        if (!q.w || (pin && (pin->Format.Graphics.PrimSurfSize.cx != q.w || pin->Format.Graphics.PrimSurfSize.cy != q.h)))
            continue;
        s = ti->pfnCreateNewModeInfo(set, &m);
        if (!NT_SUCCESS(s))
            goto bad;
        signal(d, &m->VideoSignalInfo, q.w, q.h);
        m->Preference = i ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED;
        s = ti->pfnAddMode(set, m);
        if (!NT_SUCCESS(s)) {
            ti->pfnReleaseModeInfo(set, m);
            if (s != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
                goto bad;
        }
    }
    s = vi->pfnAssignTargetModeSet(v, t, set);
    if (NT_SUCCESS(s))
        return s;
bad:
    vi->pfnReleaseTargetModeSet(v, set);
    return s;
}
static NTSTATUS cofunc(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST a) { SEEN("cofunc");
    Dev *d = (Dev *)h;
    const DXGK_VIDPN_INTERFACE *vi;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *smi;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *tmi;
    D3DKMDT_HVIDPNTOPOLOGY top;
    D3DKMDT_HVIDPNSOURCEMODESET sms;
    D3DKMDT_HVIDPNTARGETMODESET tms;
    const D3DKMDT_VIDPN_PRESENT_PATH *p, *next;
    D3DKMDT_HVIDPN v = a->hConstrainingVidPn;
    NTSTATUS s = d->dx.DxgkCbQueryVidPnInterface(v, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (!NT_SUCCESS(s) || !NT_SUCCESS(s = vi->pfnGetTopology(v, &top, &ti)))
        return s;
    s = ti->pfnAcquireFirstPathInfo(top, &p);
    while (s == STATUS_SUCCESS) {
        const D3DKMDT_VIDPN_SOURCE_MODE *sp = 0;
        const D3DKMDT_VIDPN_TARGET_MODE *tp = 0;
        D3DKMDT_VIDPN_PRESENT_PATH np = *p;
        ULONG src = p->VidPnSourceId, tgt = p->VidPnTargetId;
        int change = 0;
        s = vi->pfnAcquireSourceModeSet(v, src, &sms, &smi);
        if (!NT_SUCCESS(s))
            goto out;
        if (smi->pfnAcquirePinnedModeInfo(sms, &sp) != STATUS_SUCCESS)
            sp = 0;
        s = vi->pfnAcquireTargetModeSet(v, tgt, &tms, &tmi);
        if (!NT_SUCCESS(s)) {
            if (sp)
                smi->pfnReleaseModeInfo(sms, sp);
            vi->pfnReleaseSourceModeSet(v, sms);
            goto out;
        }
        if (tmi->pfnAcquirePinnedModeInfo(tms, &tp) != STATUS_SUCCESS)
            tp = 0;
        if (!sp && !(a->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && a->EnumPivot.VidPnSourceId == src))
            s = source_modes(d, v, vi, src, tp);
        if (NT_SUCCESS(s) && !tp && !(a->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && a->EnumPivot.VidPnTargetId == tgt))
            s = target_modes(d, v, vi, tgt, sp);
        if (sp)
            smi->pfnReleaseModeInfo(sms, sp);
        vi->pfnReleaseSourceModeSet(v, sms);
        if (tp)
            tmi->pfnReleaseModeInfo(tms, tp);
        vi->pfnReleaseTargetModeSet(v, tms);
        if (!NT_SUCCESS(s))
            goto out;
        if (a->EnumPivotType != D3DKMDT_EPT_SCALING && p->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
            RtlZeroMemory(&np.ContentTransformation.ScalingSupport, sizeof np.ContentTransformation.ScalingSupport);
            np.ContentTransformation.ScalingSupport.Identity = 1;
            change = 1;
        }
        if (a->EnumPivotType != D3DKMDT_EPT_ROTATION && p->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
            RtlZeroMemory(&np.ContentTransformation.RotationSupport, sizeof np.ContentTransformation.RotationSupport);
            np.ContentTransformation.RotationSupport.Identity = 1;
            change = 1;
        }
        if (change && !NT_SUCCESS(s = ti->pfnUpdatePathSupportInfo(top, &np)))
            goto out;
        s = ti->pfnAcquireNextPathInfo(top, p, &next);
        ti->pfnReleasePathInfo(top, p);
        p = next;
    }
    return NT_SUCCESS(s) || s == STATUS_GRAPHICS_DATASET_IS_EMPTY ? STATUS_SUCCESS : s;
out:
    ti->pfnReleasePathInfo(top, p);
    return s;
}
static NTSTATUS commit(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_COMMITVIDPN_CONST a) { SEEN("commit");
    Dev *d = (Dev *)h;
    const DXGK_VIDPN_INTERFACE *vi;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
    D3DKMDT_HVIDPNSOURCEMODESET set;
    const D3DKMDT_VIDPN_SOURCE_MODE *m;
    D3DKMDT_HVIDPN v = a->hFunctionalVidPn;
    NTSTATUS s;
    if (a->Flags.PathPoweredOff)
        return STATUS_SUCCESS;
    s = d->dx.DxgkCbQueryVidPnInterface(v, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (!NT_SUCCESS(s) || !NT_SUCCESS(s = vi->pfnAcquireSourceModeSet(v, 0, &set, &si)))
        return s == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE ? STATUS_SUCCESS : s;
    s = si->pfnAcquirePinnedModeInfo(set, &m);
    if (s == STATUS_SUCCESS && m) {
        ULONG w = m->Format.Graphics.PrimSurfSize.cx, hh = m->Format.Graphics.PrimSurfSize.cy;
        si->pfnReleaseModeInfo(set, m);
        if (w != d->w || hh != d->h || d->pitch != w * 4)
            set_mode(d, w, hh);
    }
    vi->pfnReleaseSourceModeSet(v, set);
    return STATUS_SUCCESS;
}
static NTSTATUS path_update(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST a) { SEEN("path_update"); return STATUS_SUCCESS; }
static NTSTATUS monitor_modes(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST a) { SEEN("monitor_modes");
    Dev *d = (Dev *)h;
    const DXGK_MONITORSOURCEMODESET_INTERFACE *mi = a->pMonitorSourceModeSetInterface;
    D3DKMDT_MONITOR_SOURCE_MODE *m;
    Mode q;
    for (ULONG i = 0; mode_at(d, i, &q); i++) {
        NTSTATUS s;
        if (!q.w)
            continue;
        s = mi->pfnCreateNewModeInfo(a->hMonitorSourceModeSet, &m);
        if (!NT_SUCCESS(s))
            return s;
        signal(d, &m->VideoSignalInfo, q.w, q.h);
        m->ColorBasis = D3DKMDT_CB_SRGB;
        m->ColorCoeffDynamicRanges.FirstChannel = m->ColorCoeffDynamicRanges.SecondChannel = m->ColorCoeffDynamicRanges.ThirdChannel = 8;
        m->ColorCoeffDynamicRanges.FourthChannel = 8;
        m->Origin = D3DKMDT_MCO_DRIVER;
        m->Preference = i ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED;
        s = mi->pfnAddMode(a->hMonitorSourceModeSet, m);
        if (!NT_SUCCESS(s)) {
            mi->pfnReleaseModeInfo(a->hMonitorSourceModeSet, m);
            if (s != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
                return s;
        }
    }
    return STATUS_SUCCESS;
}
#ifndef SF_VISTA
static NTSTATUS hw_caps(IN_CONST_HANDLE h, INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY a) { SEEN("hw_caps");
    RtlZeroMemory(&a->VidPnHWCaps, sizeof a->VidPnHWCaps);
    return STATUS_SUCCESS;
}
#endif

/* ---- a crash's screen ---- */
#ifndef SF_WIN7
static NTSTATUS crash_on(PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID t, PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS f, UINT *w, UINT *h, D3DDDIFORMAT *fmt) {
    Dev *d = ctx;
    *w = d->w, *h = d->h, *fmt = D3DDDIFMT_A8R8G8B8;
    return d->started ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}
static void crash_write(PVOID ctx, PVOID src, UINT w, UINT h, UINT pitch, UINT x, UINT y) {
    Dev *d = ctx;
    for (UINT i = 0; i < h && y + i < d->h; i++)
        if (x < d->w)
            copy((UCHAR *)d->fb + (y + i) * d->pitch + x * 4, (UCHAR *)src + i * pitch, min(w, d->w - x) * 4);
}
#endif

#ifndef SF_FULL
NTSTATUS DriverEntry(DRIVER_OBJECT *o, UNICODE_STRING *path) {
    KMDDOD_INITIALIZATION_DATA k = {0};
    k.Version = DXGKDDI_INTERFACE_VERSION;
    k.DxgkDdiAddDevice = add;
    k.DxgkDdiStartDevice = start;
    k.DxgkDdiStopDevice = stop;
    k.DxgkDdiRemoveDevice = remove_;
    k.DxgkDdiDispatchIoRequest = ioctl_;
    k.DxgkDdiInterruptRoutine = isr;
    k.DxgkDdiDpcRoutine = dpc;
    k.DxgkDdiQueryChildRelations = relations;
    k.DxgkDdiQueryChildStatus = child_status;
    k.DxgkDdiQueryDeviceDescriptor = descriptor;
    k.DxgkDdiSetPowerState = power;
    k.DxgkDdiResetDevice = reset;
    k.DxgkDdiUnload = unload;
    k.DxgkDdiQueryInterface = interface_;
    k.DxgkDdiQueryAdapterInfo = caps;
    k.DxgkDdiSetPointerPosition = pointer_position;
    k.DxgkDdiSetPointerShape = pointer_shape;
    k.DxgkDdiIsSupportedVidPn = supported;
    k.DxgkDdiRecommendFunctionalVidPn = recommend_vidpn;
    k.DxgkDdiEnumVidPnCofuncModality = cofunc;
    k.DxgkDdiSetVidPnSourceVisibility = visibility;
    k.DxgkDdiCommitVidPn = commit;
    k.DxgkDdiUpdateActiveVidPnPresentPath = path_update;
    k.DxgkDdiRecommendMonitorModes = monitor_modes;
    k.DxgkDdiGetScanLine = scanline;
    k.DxgkDdiQueryVidPnHWCapability = hw_caps;
    k.DxgkDdiPresentDisplayOnly = present;
    k.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = stop_release;
    k.DxgkDdiSystemDisplayEnable = crash_on;
    k.DxgkDdiSystemDisplayWrite = crash_write;
    k.DxgkDdiControlInterrupt = control_interrupt;
    say("sfdisp: entry\n");
    NTSTATUS s = DxgkInitializeDisplayOnlyDriver(o, path, &k);
    say("sfdisp: init %x\n", s);
    return s;
}
#endif
