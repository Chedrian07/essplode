// SPDX-License-Identifier: GPL-3.0-only
// sfinst7.exe INF: puts the driver in INF onto Superfast's display device even though Windows 7 ranks its own signed
// "Standard VGA" driver higher than a driver package without a Microsoft-trusted catalog (UpdateDriverForPlugAndPlayDevices, forced).
// Prints the result and whether a restart is needed to COM1.
#include <windows.h>
typedef BOOL(WINAPI *Update)(HWND, LPCWSTR, LPCWSTR, DWORD, PBOOL);
static void say(const char *s) {
    HANDLE o = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    DWORD w;
    if (o != INVALID_HANDLE_VALUE) WriteFile(o, s, lstrlenA(s), &w, 0), CloseHandle(o);
}
void start(void) {
    int n;
    WCHAR **a = CommandLineToArgvW(GetCommandLineW(), &n), full[MAX_PATH];
    char b[160];
    BOOL reboot = FALSE, ok = FALSE;
    Update u = (Update)GetProcAddress(LoadLibraryA("newdev.dll"), "UpdateDriverForPlugAndPlayDevicesW");
    DWORD e = 0;
    if (n < 2 || !u || !GetFullPathNameW(a[1], MAX_PATH, full, 0))
        e = ERROR_INVALID_PARAMETER;
    else if (!(ok = u(0, L"PCI\\VEN_1234&DEV_1111", full, 1 /* INSTALLFLAG_FORCE */, &reboot)))
        e = GetLastError();
    wsprintfA(b, "@@sfinst7 %s error %lx reboot %d\r\n", ok ? "ok" : "failed", e, reboot);
    say(b);
    ExitProcess(ok ? 0 : 1);
}
