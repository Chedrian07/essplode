// SPDX-License-Identifier: GPL-3.0-only
// dwm7: asks the Desktop Window Manager API whether composition is on, then to turn it on; prints the answers to COM1
#include <windows.h>
#include <dwmapi.h>
static HANDLE out;
static void print(const char *f, ...) {
    char b[400];
    va_list a;
    __builtin_va_start(a, f);
    int n = wvsprintfA(b, f, a);
    b[n++] = '\r', b[n++] = '\n';
    DWORD w;
    WriteFile(out, "@@dwm7 ", 7, &w, 0), WriteFile(out, b, n, &w, 0);
}
void start(void) {
    out = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    HMODULE d = LoadLibraryA("dwmapi.dll");
    typedef HRESULT(WINAPI * IsOn)(BOOL *);
    typedef HRESULT(WINAPI * Enable)(UINT);
    IsOn is = (IsOn)GetProcAddress(d, "DwmIsCompositionEnabled");
    Enable en = (Enable)GetProcAddress(d, "DwmEnableComposition");
    BOOL on = 2;
    print("DwmIsCompositionEnabled %x: %d", is(&on), on);
    print("DwmEnableComposition %x", en(DWM_EC_ENABLECOMPOSITION));
    Sleep(5000);
    on = 2;
    print("DwmIsCompositionEnabled %x: %d", is(&on), on);
    for (int o = 100; o < 140; o++) { // the API's unnamed exports: which ordinals exist
        FARPROC f = GetProcAddress(d, (LPCSTR)(ULONG_PTR)o);
        if (f) print("ordinal %d at %p", o, f);
    }
    ExitProcess(0);
}
