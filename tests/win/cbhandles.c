// SPDX-License-Identifier: GPL-3.0-only
// Creates, uses, and releases dynamic constant buffers past 1<<20 in total without calling Flush():
// first in frames of ~5000 buffers (exercising mid-frame room() flushes), then in one pass with no Present until the end.
// Draws with a fresh constant buffer after 1<<20 and checks the readback colour. Prints to COM1.
// cbhandles.exe [total_buffers, default 1100000].
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
int _fltused;
#pragma function(memcpy, memset)
void *memcpy(void *d, const void *s, size_t n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); return r; }
void *memset(void *d, int v, size_t n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory"); return r; }
static HANDLE out;
static void print(const char *f, ...) {
    char b[600];
    va_list a;
    __builtin_va_start(a, f);
    b[0] = b[1] = '@';
    int n = 2 + wvsprintfA(b + 2, f, a);
    b[n++] = '\r', b[n++] = '\n';
    DWORD w;
    WriteFile(out, b, n, &w, 0);
}
static const GUID iid_tex = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};
static const GUID iid_factory = {0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}};
static const GUID iid_factory2 = {0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}};
static const GUID iid_dxgidevice = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
static const char src[] =
    "cbuffer c : register(b0) { float4 col; };\n"
    "float4 vs(uint i : SV_VertexID) : SV_Position {\n"
    "    float2 t = float2(i & 1, i >> 1) * 2;\n"
    "    return float4(t * float2(2, -2) + float2(-1, 1), 0.5, 1);\n"
    "}\n"
    "float4 ps() : SV_Target { return col; }\n";
static int absdiff(int a, int b) { return a > b ? a - b : b - a; }
static void die(const char *msg, HRESULT e) {
    print("cbhandles: FAIL %s (%x)", msg, (unsigned)e);
    ExitProcess(1);
}
static void draw_cb(ID3D11Device *d, ID3D11DeviceContext *x, const D3D11_BUFFER_DESC *cd, unsigned idx) {
    ID3D11Buffer *cb = 0;
    HRESULT e = ID3D11Device_CreateBuffer(d, cd, 0, &cb);
    if (e < 0 || !cb) { print("cbhandles: FAIL CreateBuffer %x at %u", (unsigned)e, idx); ExitProcess(1); }
    D3D11_MAPPED_SUBRESOURCE ms;
    e = ID3D11DeviceContext_Map(x, (ID3D11Resource *)cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms);
    if (e < 0) { print("cbhandles: FAIL Map %x at %u", (unsigned)e, idx); ExitProcess(1); }
    float *p = ms.pData;
    p[0] = 0.25f, p[1] = 0.75f, p[2] = 0.5f, p[3] = 1.f;
    ID3D11DeviceContext_Unmap(x, (ID3D11Resource *)cb, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(x, 0, 1, &cb);
    ID3D11DeviceContext_Draw(x, 3, 0);
    ID3D11Buffer_Release(cb);
}
void start(void) {
    out = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    unsigned total = 1100000;
    const char *sp = GetCommandLineA();
    while (*sp && *sp != ' ') sp++;
    while (*sp == ' ') sp++;
    if (*sp >= '0' && *sp <= '9') {
        unsigned v = 0;
        while (*sp >= '0' && *sp <= '9') v = v * 10 + (unsigned)(*sp++ - '0');
        if (v) total = v;
    }
    HMODULE mc = LoadLibraryA("d3dcompiler_47.dll"), md = LoadLibraryA("d3d11.dll");
    if (!mc || !md) die("load dll", 0);
    HRESULT (WINAPI *compile)(const void *, SIZE_T, const char *, const D3D_SHADER_MACRO *, ID3DInclude *, const char *, const char *, UINT, UINT, ID3DBlob **, ID3DBlob **) =
        (void *)GetProcAddress(mc, "D3DCompile");
    HRESULT (WINAPI *create)(void *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **) =
        (void *)GetProcAddress(md, "D3D11CreateDevice");
    if (!compile || !create) die("GetProcAddress", 0);

    WNDCLASSA wc = {0};
    wc.lpfnWndProc = wndproc, wc.hInstance = GetModuleHandleA(0), wc.lpszClassName = "cbh";
    RegisterClassA(&wc);
    RECT r = {0, 0, 256, 256};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, 0);
    HWND w = CreateWindowExA(0, "cbh", "cbhandles", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, r.right - r.left, r.bottom - r.top, 0, 0, wc.hInstance, 0);
    ID3D11Device *d = 0; ID3D11DeviceContext *x = 0; D3D_FEATURE_LEVEL fl, want = D3D_FEATURE_LEVEL_11_0;
    HRESULT e = create(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, &want, 1, D3D11_SDK_VERSION, &d, &fl, &x);
    if (e < 0 || !d || !x) die("no device", e);

    IDXGIDevice *dd = 0; IDXGIAdapter *ad = 0; DXGI_ADAPTER_DESC ade;
    ID3D11Device_QueryInterface(d, &iid_dxgidevice, (void **)&dd);
    IDXGIDevice_GetAdapter(dd, &ad);
    IDXGIAdapter_GetDesc(ad, &ade);
    char an[128]; WideCharToMultiByte(CP_ACP, 0, ade.Description, -1, an, 128, 0, 0);

    // Try flip-discard (Windows 10/11); fall back to legacy discard for Windows 7 / Vista.
    IDXGISwapChain *sc = 0;
    IDXGIFactory2 *f2 = 0;
    if (SUCCEEDED(IDXGIAdapter_GetParent(ad, &iid_factory2, (void **)&f2)) && f2) {
        DXGI_SWAP_CHAIN_DESC1 sd = {0};
        sd.Width = 256, sd.Height = 256, sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM, sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, sd.BufferCount = 2, sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        IDXGISwapChain1 *sc1 = 0;
        if (SUCCEEDED(IDXGIFactory2_CreateSwapChainForHwnd(f2, (IUnknown *)d, w, &sd, 0, 0, &sc1)))
            sc = (IDXGISwapChain *)sc1;
    }
    if (!sc) {
        IDXGIFactory *f = 0;
        e = IDXGIAdapter_GetParent(ad, &iid_factory, (void **)&f);
        if (e < 0 || !f) die("no dxgi factory", e);
        DXGI_SWAP_CHAIN_DESC sd = {0};
        sd.BufferDesc.Width = 256, sd.BufferDesc.Height = 256, sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1, sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, sd.BufferCount = 1;
        sd.OutputWindow = w, sd.Windowed = 1, sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        e = IDXGIFactory_CreateSwapChain(f, (IUnknown *)d, &sd, &sc);
        if (e < 0 || !sc) die("no swap chain", e);
    }

    ID3D11Texture2D *bb = 0; ID3D11RenderTargetView *rtv = 0;
    e = IDXGISwapChain_GetBuffer(sc, 0, &iid_tex, (void **)&bb);
    if (e < 0 || !bb) die("GetBuffer", e);
    e = ID3D11Device_CreateRenderTargetView(d, (ID3D11Resource *)bb, 0, &rtv);
    if (e < 0 || !rtv) die("CreateRenderTargetView backbuffer", e);

    ID3DBlob *vb = 0, *pb = 0, *err = 0;
    e = compile(src, sizeof src - 1, 0, 0, 0, "vs", "vs_4_0", 0, 0, &vb, &err);
    if (e < 0 || !vb) die("compile vs", e);
    e = compile(src, sizeof src - 1, 0, 0, 0, "ps", "ps_4_0", 0, 0, &pb, &err);
    if (e < 0 || !pb) die("compile ps", e);
    ID3D11VertexShader *vs = 0; ID3D11PixelShader *ps = 0;
    e = ID3D11Device_CreateVertexShader(d, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), 0, &vs);
    if (e < 0 || !vs) die("CreateVertexShader", e);
    e = ID3D11Device_CreatePixelShader(d, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), 0, &ps);
    if (e < 0 || !ps) die("CreatePixelShader", e);

    // Offscreen target and staging texture for pixel readback.
    D3D11_TEXTURE2D_DESC td = {64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *rt = 0, *st = 0; ID3D11RenderTargetView *ortv = 0;
    e = ID3D11Device_CreateTexture2D(d, &td, 0, &rt);
    if (e < 0 || !rt) die("no rt", e);
    e = ID3D11Device_CreateRenderTargetView(d, (ID3D11Resource *)rt, 0, &ortv);
    if (e < 0 || !ortv) die("no ortv", e);
    td.Usage = D3D11_USAGE_STAGING, td.BindFlags = 0, td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    e = ID3D11Device_CreateTexture2D(d, &td, 0, &st);
    if (e < 0 || !st) die("no staging", e);

    D3D11_BUFFER_DESC cd = {16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    D3D11_VIEWPORT vp = {0, 0, 256, 256, 0, 1};
    ID3D11Buffer *none = 0;
    float clear[4] = {0, 0, 0, 1};
    print("cbhandles: %s, target %u buffers", an, total);

    // Phase 1: ~5000 buffers per frame so room() flushes mid-frame several times before each Present.
    unsigned half = total / 2, done = 0, per_frame = 5000, frames = 0;
    while (done < half) {
        MSG m;
        while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageA(&m);
        ID3D11DeviceContext_OMSetRenderTargets(x, 1, &rtv, 0);
        ID3D11DeviceContext_ClearRenderTargetView(x, rtv, clear);
        ID3D11DeviceContext_RSSetViewports(x, 1, &vp);
        ID3D11DeviceContext_IASetPrimitiveTopology(x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(x, vs, 0, 0);
        ID3D11DeviceContext_PSSetShader(x, ps, 0, 0);
        unsigned batch = half - done < per_frame ? half - done : per_frame;
        for (unsigned i = 0; i < batch; i++)
            draw_cb(d, x, &cd, done + i);
        ID3D11DeviceContext_PSSetConstantBuffers(x, 0, 1, &none);
        IDXGISwapChain_Present(sc, 0, 0);
        done += batch, frames++;
    }

    // Phase 2: remaining buffers in one continuous pass with no Present or Flush until the end.
    ID3D11DeviceContext_OMSetRenderTargets(x, 1, &rtv, 0);
    ID3D11DeviceContext_ClearRenderTargetView(x, rtv, clear);
    ID3D11DeviceContext_RSSetViewports(x, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(x, vs, 0, 0);
    ID3D11DeviceContext_PSSetShader(x, ps, 0, 0);
    while (done < total) {
        draw_cb(d, x, &cd, done);
        done++;
    }
    ID3D11DeviceContext_PSSetConstantBuffers(x, 0, 1, &none);
    IDXGISwapChain_Present(sc, 0, 0);
    frames++;

    // Draw once more with a brand-new constant buffer after passing 1<<20 and check the pixel.
    D3D11_VIEWPORT ovp = {0, 0, 64, 64, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(x, 1, &ortv, 0);
    ID3D11DeviceContext_ClearRenderTargetView(x, ortv, clear);
    ID3D11DeviceContext_RSSetViewports(x, 1, &ovp);
    ID3D11DeviceContext_IASetPrimitiveTopology(x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(x, vs, 0, 0);
    ID3D11DeviceContext_PSSetShader(x, ps, 0, 0);
    draw_cb(d, x, &cd, done);
    ID3D11DeviceContext_PSSetConstantBuffers(x, 0, 1, &none);

    ID3D11DeviceContext_CopyResource(x, (ID3D11Resource *)st, (ID3D11Resource *)rt);
    D3D11_MAPPED_SUBRESOURCE ms;
    e = ID3D11DeviceContext_Map(x, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &ms);
    if (e < 0) die("readback Map", e);
    const unsigned char *px = (const unsigned char *)ms.pData + 32 * ms.RowPitch + 32 * 4;
    int pr = px[0], pg = px[1], pb_ = px[2], pa = px[3];
    ID3D11DeviceContext_Unmap(x, (ID3D11Resource *)st, 0);

    int ok = absdiff(pr, 64) <= 2 && absdiff(pg, 191) <= 2 && absdiff(pb_, 128) <= 2 && absdiff(pa, 255) <= 2;
    print("cbhandles: %s after %u buffers (%u frames), pixel=(%d,%d,%d,%d) want=(64,191,128,255)",
          ok ? "PASS" : "FAIL", done + 1, frames, pr, pg, pb_, pa);
    ExitProcess(ok ? 0 : 1);
}
