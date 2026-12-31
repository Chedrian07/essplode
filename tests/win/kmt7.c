// SPDX-License-Identifier: GPL-3.0-only
// kmt7: what Windows 7's compositor asks the kernel before it starts: prints each D3DKMT answer to COM1 (Superfast's 3D driver tests)
#include <windows.h>
#include <d3dkmthk.h>
#pragma function(memset)
void *memset(void *d, int c, size_t n) { for (size_t i = 0; i < n; i++) ((volatile char *)d)[i] = (char)c; return d; }
static HANDLE out;
static void print(const char *f, ...) {
    char b[400];
    va_list a;
    __builtin_va_start(a, f);
    int n = wvsprintfA(b, f, a);
    b[n++] = '\r', b[n++] = '\n';
    DWORD w;
    WriteFile(out, "@@kmt ", 6, &w, 0), WriteFile(out, b, n, &w, 0);
}
void start(void) {
    out = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    D3DKMT_OPENADAPTERFROMHDC o = {0};
    o.hDc = GetDC(0);
    NTSTATUS s = D3DKMTOpenAdapterFromHdc(&o);
    print("open %x adapter %x source %d", s, o.hAdapter, o.VidPnSourceId);
    for (int t = 0; t <= 13; t++) {
        static BYTE b[4096];
        for (int k = 0; k < 4096; k++) ((volatile BYTE *)b)[k] = 0;
        D3DKMT_QUERYADAPTERINFO q = {o.hAdapter, (KMTQUERYADAPTERINFOTYPE)t, b, t == 1 ? sizeof(D3DKMT_UMDFILENAMEINFO) : t == 3 ? 24 : t == 11 ? 4 : t == 9 ? sizeof(D3DKMT_CURRENTDISPLAYMODE) : t == 4 ? 16 : t == 8 ? 2080 : t == 5 ? sizeof(D3DKMT_FLIPQUEUEINFO) : t == 6 ? 12 : 4};
        if (t == 2 || t == 7 || t == 10 || t == 12) q.PrivateDriverDataSize = 64;
        if (t == 9) ((D3DKMT_CURRENTDISPLAYMODE *)b)->VidPnSourceId = o.VidPnSourceId;
        s = D3DKMTQueryAdapterInfo(&q);
        if (t == 9) {
            D3DKMT_DISPLAYMODE *c = &((D3DKMT_CURRENTDISPLAYMODE *)b)->DisplayMode;
            print("current %x: %dx%d format %d int %d refresh %d/%d order %d orient %d fixed %d flags %x", s, c->Width, c->Height, c->Format, c->IntegerRefreshRate, c->RefreshRate.Numerator, c->RefreshRate.Denominator, c->ScanLineOrdering, c->DisplayOrientation, c->DisplayFixedOutput, *(UINT *)&c->Flags);
        }
        print("query %d: %x, %x %x %x %x", t, s, ((DWORD *)b)[0], ((DWORD *)b)[1], ((DWORD *)b)[2], ((DWORD *)b)[3]);
    }
    D3DKMT_CREATEDEVICE c = {0};
    c.hAdapter = o.hAdapter;
    s = D3DKMTCreateDevice(&c);
    print("device %x: %x", s, c.hDevice);
    D3DKMT_GETSHAREDPRIMARYHANDLE p = {o.hAdapter, o.VidPnSourceId, 0};
    s = D3DKMTGetSharedPrimaryHandle(&p);
    print("shared primary %x: %x", s, p.hSharedPrimary);
    for (int i = 0; i < 3; i++) {
        D3DKMT_WAITFORVERTICALBLANKEVENT w = {o.hAdapter, c.hDevice, o.VidPnSourceId};
        DWORD t0 = GetTickCount();
        s = D3DKMTWaitForVerticalBlankEvent(&w);
        print("vblank %x after %d ms", s, GetTickCount() - t0);
    }
    D3DKMT_GETSCANLINE l = {o.hAdapter, o.VidPnSourceId};
    s = D3DKMTGetScanLine(&l);
    print("scanline %x: vblank %d line %d", s, l.InVerticalBlank, l.ScanLine);
    D3DKMT_GETDISPLAYMODELIST m = {o.hAdapter, o.VidPnSourceId, 0, 0};
    s = D3DKMTGetDisplayModeList(&m);
    print("modes %x: %d", s, m.ModeCount);
    static D3DKMT_DISPLAYMODE dm[64];
    if (m.ModeCount && m.ModeCount < 64) {
        m.pModeList = dm;
        s = D3DKMTGetDisplayModeList(&m);
        for (UINT i = 0; i < m.ModeCount; i++)
            print("mode %dx%d format %d int %d refresh %d/%d order %d orient %d fixed %d flags %x", dm[i].Width, dm[i].Height, dm[i].Format, dm[i].IntegerRefreshRate, dm[i].RefreshRate.Numerator, dm[i].RefreshRate.Denominator, dm[i].ScanLineOrdering, dm[i].DisplayOrientation, dm[i].DisplayFixedOutput, *(UINT *)&dm[i].Flags);
    }
    D3DKMT_GETMULTISAMPLEMETHODLIST ms = {o.hAdapter, o.VidPnSourceId, 1024, 768, D3DDDIFMT_X8R8G8B8, 0, 0};
    s = D3DKMTGetMultisampleMethodList(&ms);
    print("multisample %x: %d", s, ms.MethodCount);
    D3DKMT_GETDEVICESTATE ds = {0};
    ds.hDevice = c.hDevice, ds.StateType = D3DKMT_DEVICESTATE_EXECUTION;
    s = D3DKMTGetDeviceState(&ds);
    print("state %x: %d", s, ds.ExecutionState);
    static DISPLAY_DEVICEW dd;
    static DEVMODEW dm2;
    static D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME gn;
    for (DWORD i = 0; i < 4; i++) {
        memset(&dd, 0, sizeof dd), memset(&dm2, 0, sizeof dm2), memset(&gn, 0, sizeof gn);
        dd.cb = sizeof dd;
        if (!EnumDisplayDevicesW(0, i, &dd, 0))
            break;
        dm2.dmSize = sizeof dm2;
        EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm2);
        lstrcpyW(gn.DeviceName, dd.DeviceName);
        s = D3DKMTOpenAdapterFromGdiDisplayName(&gn);
        char nm[64], st[64];
        WideCharToMultiByte(0, 0, dd.DeviceName, -1, nm, 64, 0, 0), WideCharToMultiByte(0, 0, dd.DeviceString, -1, st, 64, 0, 0);
        print("display %s (%s) flags %x: %dx%d %d bits %d Hz flags %x; gdi name %x adapter %x source %d luid %x", nm, st, dd.StateFlags, dm2.dmPelsWidth, dm2.dmPelsHeight, dm2.dmBitsPerPel, dm2.dmDisplayFrequency, dm2.dmDisplayFlags, s, gn.hAdapter, gn.VidPnSourceId, gn.AdapterLuid.LowPart);
    }
    print("done");
    ExitProcess(0);
}
