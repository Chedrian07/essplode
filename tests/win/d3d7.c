// SPDX-License-Identifier: GPL-3.0-only
// Windows 7 check of the graphics driver: draws a triangle with Direct3D 11 (feature level 10.x or 11) in a window, reads a
// pixel back and prints to COM1. Shaders are compiled with D3D10CompileShader from d3d10.dll, which every Windows 7 has.
// d3d7.exe [seconds]: keeps drawing for that long (default 20) so a screenshot can be taken.
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d11.h>
#include <d3d10_1.h>
#include <d3d9.h>
int _fltused;
#pragma function(memcpy, memset)
void *memcpy(void *d, const void *s, size_t n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); return r; }
void *memset(void *d, int v, size_t n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory"); return r; }
static HANDLE out;
static void print(const char *f, ...) {
    char b[400];
    va_list a;
    __builtin_va_start(a, f);
    int n = wvsprintfA(b, f, a);
    b[n++] = '\r', b[n++] = '\n';
    DWORD w;
    WriteFile(out, "@@d3d7 ", 7, &w, 0), WriteFile(out, b, n, &w, 0);
}
static const char vs[] = "struct O { float4 p : SV_Position; float4 c : COLOR; };\n"
                         "O main(uint i : SV_VertexID) { O o; float2 v[3] = { float2(0, .8), float2(.7, -.6), float2(-.7, -.6) };\n"
                         "float4 c[3] = { float4(1, 0, 0, 1), float4(0, 1, 0, 1), float4(0, 0, 1, 1) };\n"
                         "o.p = float4(v[i], 0, 1); o.c = c[i]; return o; }\n";
static const char ps[] = "float4 main(float4 p : SV_Position, float4 c : COLOR) : SV_Target { return c; }\n";
static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) { return DefWindowProcA(w, m, a, b); }
typedef HRESULT(WINAPI *Compile)(LPCSTR, SIZE_T, LPCSTR, CONST D3D10_SHADER_MACRO *, LPD3D10INCLUDE, LPCSTR, LPCSTR, UINT, ID3D10Blob **, ID3D10Blob **);
typedef HRESULT(WINAPI *Create)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT, const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
static const GUID iid_tex = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};
static void probe(void) { // what Windows 7's compositor would get: Direct3D 9Ex and Direct3D 10.1 devices
    typedef HRESULT(WINAPI * C9)(UINT, IDirect3D9Ex **);
    typedef HRESULT(WINAPI * C10)(IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT, D3D10_FEATURE_LEVEL1, UINT, ID3D10Device1 **);
    C9 c9 = (C9)GetProcAddress(LoadLibraryA("d3d9.dll"), "Direct3DCreate9Ex");
    C10 c10 = (C10)GetProcAddress(LoadLibraryA("d3d10_1.dll"), "D3D10CreateDevice1");
    IDirect3D9Ex *d9 = 0;
    HRESULT e = c9 ? c9(D3D_SDK_VERSION, &d9) : -1;
    print("Direct3DCreate9Ex %x", e);
    if (e >= 0) {
        D3DCAPS9 k;
        e = IDirect3D9Ex_GetDeviceCaps(d9, 0, D3DDEVTYPE_HAL, &k);
        print("caps %x: ps %x vs %x", e, k.PixelShaderVersion, k.VertexShaderVersion);
        D3DDISPLAYMODEEX dm = {sizeof dm};
        D3DDISPLAYROTATION rot;
        e = IDirect3D9Ex_GetAdapterDisplayModeEx(d9, 0, &dm, &rot);
        print("display mode %x: %dx%d format %d refresh %d", e, dm.Width, dm.Height, dm.Format, dm.RefreshRate);
        D3DDISPLAYMODE dm9;
        e = IDirect3D9Ex_GetAdapterDisplayMode(d9, 0, &dm9);
        print("display mode9 %x: %dx%d format %d", e, dm9.Width, dm9.Height, dm9.Format);
        D3DFORMAT fs[] = {D3DFMT_X8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_R5G6B5, D3DFMT_A2R10G10B10};
        for (int i = 0; i < 4; i++)
            print("modes of %d: %d, type check %x", fs[i], IDirect3D9Ex_GetAdapterModeCount(d9, 0, fs[i]), IDirect3D9Ex_CheckDeviceType(d9, 0, D3DDEVTYPE_HAL, fs[i], fs[i], FALSE));
        D3DDISPLAYMODEFILTER fl = {sizeof fl, D3DFMT_X8R8G8B8, D3DSCANLINEORDERING_PROGRESSIVE};
        print("modes ex: %d", IDirect3D9Ex_GetAdapterModeCountEx(d9, 0, &fl));
        print("adapters %d, monitor %p", IDirect3D9Ex_GetAdapterCount(d9), IDirect3D9Ex_GetAdapterMonitor(d9, 0));
        WNDCLASSA wc = {0};
        wc.lpfnWndProc = DefWindowProcA, wc.hInstance = GetModuleHandleA(0), wc.lpszClassName = "d3d7p";
        RegisterClassA(&wc);
        HWND w = CreateWindowExA(0, "d3d7p", "probe", WS_OVERLAPPEDWINDOW, 0, 0, 200, 200, 0, 0, wc.hInstance, 0);
        D3DPRESENT_PARAMETERS pp = {0};
        pp.Windowed = TRUE, pp.SwapEffect = D3DSWAPEFFECT_DISCARD, pp.hDeviceWindow = w, pp.BackBufferFormat = D3DFMT_UNKNOWN;
        IDirect3DDevice9Ex *dev = 0;
        e = IDirect3D9Ex_CreateDeviceEx(d9, 0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED, &pp, 0, &dev);
        print("CreateDeviceEx %x", e);
        if (dev) IDirect3DDevice9Ex_Release(dev);
    }
    D3D10_FEATURE_LEVEL1 lv[] = {D3D10_FEATURE_LEVEL_10_1, D3D10_FEATURE_LEVEL_10_0, D3D10_FEATURE_LEVEL_9_3};
    for (int i = 0; i < 3 && c10; i++) {
        ID3D10Device1 *d = 0;
        e = c10(0, D3D10_DRIVER_TYPE_HARDWARE, 0, D3D10_CREATE_DEVICE_BGRA_SUPPORT, lv[i], D3D10_1_SDK_VERSION, &d);
        print("D3D10CreateDevice1 level %x: %x", lv[i], e);
        if (d) ID3D10Device1_Release(d);
    }
}
void start(void) {
    out = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    { char *c = GetCommandLineA(); int n = lstrlenA(c); while (n && c[n - 1] == ' ') n--; if (n > 2 && c[n - 1] == 'p' && c[n - 2] == ' ') { probe(); ExitProcess(0); } }
    int secs = 20;
    { char *c = GetCommandLineA(), *s = c + lstrlenA(c); while (s > c && s[-1] == ' ') s--; while (s > c && s[-1] >= '0' && s[-1] <= '9') s--; if (*s >= '0' && *s <= '9') { secs = 0; while (*s >= '0' && *s <= '9') secs = secs * 10 + *s++ - '0'; } }
    HMODULE um = LoadLibraryA("sfum7.dll");
    print("sfum7.dll %p (error %d), OpenAdapter10_2 %p", um, um ? 0 : GetLastError(), um ? GetProcAddress(um, "OpenAdapter10_2") : 0);
    Compile compile = (Compile)GetProcAddress(LoadLibraryA("d3d10.dll"), "D3D10CompileShader");
    Create create = (Create)GetProcAddress(LoadLibraryA("d3d11.dll"), "D3D11CreateDeviceAndSwapChain");
    if (!compile || !create) { print("no compiler %p or no d3d11 %p", compile, create); ExitProcess(1); }
    WNDCLASSA k = {0};
    k.lpfnWndProc = proc, k.hInstance = GetModuleHandleA(0), k.lpszClassName = "d3d7", k.hCursor = LoadCursorA(0, (LPCSTR)IDC_ARROW);
    RegisterClassA(&k);
    HWND w = CreateWindowExA(0, "d3d7", "Direct3D 11 on Superfast", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 532, 554, 0, 0, k.hInstance, 0);
    DXGI_SWAP_CHAIN_DESC sd = {0};
    sd.BufferDesc.Width = 512, sd.BufferDesc.Height = 512, sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1, sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, sd.BufferCount = 1, sd.OutputWindow = w, sd.Windowed = TRUE;
    D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0}, got = 0;
    IDXGISwapChain *sc = 0; ID3D11Device *d = 0; ID3D11DeviceContext *c = 0;
    HRESULT e = create(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, want, 3, D3D11_SDK_VERSION, &sd, &sc, &d, &got, &c);
    print("D3D11CreateDeviceAndSwapChain %x, level %x", e, got);
    if (e < 0) ExitProcess(1);
    ID3D10Blob *bv = 0, *bp = 0, *err = 0;
    e = compile(vs, sizeof vs - 1, "vs", 0, 0, "main", "vs_4_0", 0, &bv, &err);
    if (e >= 0) e = compile(ps, sizeof ps - 1, "ps", 0, 0, "main", "ps_4_0", 0, &bp, &err);
    if (e < 0) { print("compile %x: %s", e, err ? (char *)ID3D10Blob_GetBufferPointer(err) : ""); ExitProcess(1); }
    ID3D11VertexShader *v = 0; ID3D11PixelShader *p = 0; ID3D11Texture2D *bb = 0, *st = 0; ID3D11RenderTargetView *rt = 0;
    e = ID3D11Device_CreateVertexShader(d, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), 0, &v);
    if (e >= 0) e = ID3D11Device_CreatePixelShader(d, ID3D10Blob_GetBufferPointer(bp), ID3D10Blob_GetBufferSize(bp), 0, &p);
    if (e >= 0) e = IDXGISwapChain_GetBuffer(sc, 0, &iid_tex, (void **)&bb);
    if (e >= 0) e = ID3D11Device_CreateRenderTargetView(d, (ID3D11Resource *)bb, 0, &rt);
    D3D11_TEXTURE2D_DESC td = {512, 512, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    if (e >= 0) e = ID3D11Device_CreateTexture2D(d, &td, 0, &st);
    print("objects %x", e);
    if (e < 0) ExitProcess(1);
    D3D11_VIEWPORT vp = {0, 0, 512, 512, 0, 1};
    float bg[4] = {.1f, .2f, .3f, 1};
    DWORD end = GetTickCount() + secs * 1000; int frames = 0;
    do {
        MSG m;
        while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
        ID3D11DeviceContext_OMSetRenderTargets(c, 1, &rt, 0);
        ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
        ID3D11DeviceContext_ClearRenderTargetView(c, rt, bg);
        ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(c, v, 0, 0), ID3D11DeviceContext_PSSetShader(c, p, 0, 0);
        ID3D11DeviceContext_Draw(c, 3, 0);
        if (!frames) {
            D3D11_MAPPED_SUBRESOURCE m;
            ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)st, (ID3D11Resource *)bb);
            e = ID3D11DeviceContext_Map(c, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
            if (e >= 0) {
                UINT *px = m.pData;
                print("pixels: centre %x, top-left %x, bottom-left inside %x", px[256 * (m.RowPitch / 4) + 256], px[5 * (m.RowPitch / 4) + 5], px[380 * (m.RowPitch / 4) + 200]);
                ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)st, 0);
            } else print("map %x", e);
        }
        e = IDXGISwapChain_Present(sc, 1, 0);
        frames++;
    } while (e >= 0 && (int)(GetTickCount() - end) < 0);
    print("presented %d frames, last %x, removed %x", frames, e, ID3D11Device_GetDeviceRemovedReason(d));
    ExitProcess(0);
}
