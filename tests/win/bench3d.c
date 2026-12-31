// SPDX-License-Identifier: GPL-3.0-only
// A game-like Direct3D 11 load: a 1280x720 window with a flip swap chain, N small draws a frame, each with its own
// constant buffer update (Map DISCARD), presented without waiting for vertical sync. Prints frames per second to COM1
// for N = 1, 200, 1000, 4000. bench3d.exe [seconds per N, default 5].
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
static const GUID iid_factory2 = {0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}};
static const GUID iid_dxgidevice = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
static const char src[] =
    "cbuffer c : register(b0) { float4 off; float4 col; };\n"
    "struct V { float4 p : SV_Position; float4 c : COLOR; };\n"
    "V vs(uint i : SV_VertexID) { V v; float2 t = float2(i == 1 ? .02 : 0, i == 2 ? .03 : 0); v.p = float4(t + off.xy, .5, 1); v.c = col; return v; }\n"
    "float4 ps(V v) : SV_Target { return v.c; }\n";
void start(void) {
    out = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    int secs = 5;
    const char *cl = GetCommandLineA(), *sp = cl;
    while (*sp && *sp != ' ') sp++;
    while (*sp == ' ') sp++;
    if (*sp >= '1' && *sp <= '9') secs = *sp - '0';
    HRESULT (WINAPI *compile)(const void *, SIZE_T, const char *, const D3D_SHADER_MACRO *, ID3DInclude *, const char *, const char *, UINT, UINT, ID3DBlob **, ID3DBlob **) =
        (void *)GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile");
    HRESULT (WINAPI *create)(void *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **) =
        (void *)GetProcAddress(LoadLibraryA("d3d11.dll"), "D3D11CreateDevice");
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = wndproc, wc.hInstance = GetModuleHandleA(0), wc.lpszClassName = "b3d";
    RegisterClassA(&wc);
    RECT r = {0, 0, 1280, 720};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, 0);
    HWND w = CreateWindowExA(0, "b3d", "bench3d", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, r.right - r.left, r.bottom - r.top, 0, 0, wc.hInstance, 0);
    ID3D11Device *d; ID3D11DeviceContext *x; D3D_FEATURE_LEVEL fl, want = D3D_FEATURE_LEVEL_11_0;
    HRESULT e = create(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, &want, 1, D3D11_SDK_VERSION, &d, &fl, &x);
    if (e < 0) { print("bench3d: no device %x", e); ExitProcess(1); }
    IDXGIDevice *dd; IDXGIAdapter *ad; IDXGIFactory2 *f; DXGI_ADAPTER_DESC ade;
    ID3D11Device_QueryInterface(d, &iid_dxgidevice, (void **)&dd);
    IDXGIDevice_GetAdapter(dd, &ad);
    IDXGIAdapter_GetDesc(ad, &ade);
    char an[128]; WideCharToMultiByte(CP_ACP, 0, ade.Description, -1, an, 128, 0, 0);
    IDXGIAdapter_GetParent(ad, &iid_factory2, (void **)&f);
    DXGI_SWAP_CHAIN_DESC1 sd = {0};
    sd.Width = 1280, sd.Height = 720, sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM, sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, sd.BufferCount = 2, sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1 *sc;
    e = IDXGIFactory2_CreateSwapChainForHwnd(f, (IUnknown *)d, w, &sd, 0, 0, &sc);
    if (e < 0) { print("bench3d: no swap chain %x", e); ExitProcess(1); }
    ID3D11Texture2D *bb; ID3D11RenderTargetView *rtv;
    IDXGISwapChain1_GetBuffer(sc, 0, &iid_tex, (void **)&bb);
    ID3D11Device_CreateRenderTargetView(d, (ID3D11Resource *)bb, 0, &rtv);
    ID3DBlob *vb, *pb, *err;
    compile(src, sizeof src - 1, 0, 0, 0, "vs", "vs_4_0", 0, 0, &vb, &err);
    compile(src, sizeof src - 1, 0, 0, 0, "ps", "ps_4_0", 0, 0, &pb, &err);
    ID3D11VertexShader *vs; ID3D11PixelShader *ps;
    ID3D11Device_CreateVertexShader(d, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), 0, &vs);
    ID3D11Device_CreatePixelShader(d, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), 0, &ps);
    D3D11_BUFFER_DESC cd = {32, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Buffer *cb;
    ID3D11Device_CreateBuffer(d, &cd, 0, &cb);
    D3D11_VIEWPORT vp = {0, 0, 1280, 720, 0, 1};
    print("bench3d: %s, feature level %x", an, fl);
    static const int ns[] = {1, 200, 1000, 4000};
    LARGE_INTEGER fq, t0, t1;
    QueryPerformanceFrequency(&fq);
    for (int k = 0; k < 4; k++) {
        int n = ns[k], frames = 0;
        QueryPerformanceCounter(&t0);
        for (;;) {
            MSG m;
            while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE))
                DispatchMessageA(&m);
            float clear[4] = {.1f, .1f, .2f, 1};
            ID3D11DeviceContext_OMSetRenderTargets(x, 1, &rtv, 0);
            ID3D11DeviceContext_ClearRenderTargetView(x, rtv, clear);
            ID3D11DeviceContext_RSSetViewports(x, 1, &vp);
            ID3D11DeviceContext_IASetPrimitiveTopology(x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(x, vs, 0, 0);
            ID3D11DeviceContext_PSSetShader(x, ps, 0, 0);
            ID3D11DeviceContext_VSSetConstantBuffers(x, 0, 1, &cb);
            for (int i = 0; i < n; i++) {
                D3D11_MAPPED_SUBRESOURCE ms;
                ID3D11DeviceContext_Map(x, (ID3D11Resource *)cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms);
                float *p = ms.pData;
                p[0] = (i % 64) / 32.f - 1, p[1] = (i / 64 % 64) / 32.f - 1, p[2] = p[3] = 0;
                p[4] = (i & 7) / 7.f, p[5] = (frames & 63) / 63.f, p[6] = .5f, p[7] = 1;
                ID3D11DeviceContext_Unmap(x, (ID3D11Resource *)cb, 0);
                ID3D11DeviceContext_Draw(x, 3, 0);
            }
            IDXGISwapChain1_Present(sc, 0, 0);
            frames++;
            QueryPerformanceCounter(&t1);
            if (t1.QuadPart - t0.QuadPart >= fq.QuadPart * secs)
                break;
        }
        int fps10 = (int)(frames * 10 * fq.QuadPart / (t1.QuadPart - t0.QuadPart));
        print("bench3d: %d draws a frame: %d.%d frames/s, %d draws/s", n, fps10 / 10, fps10 % 10, fps10 * n / 10);
    }
    print("bench3d: done");
    ExitProcess(0);
}
