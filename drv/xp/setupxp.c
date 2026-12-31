// SPDX-License-Identifier: GPL-3.0-only
/* Installs sfxp.inf, which lies next to this program, for our display; XP asks about the missing signature itself. Then the guest
 * tools one folder up take the place of older ones: while those run, new ones would only leave again. */
#include <windows.h>
#include <newdev.h>
static void run(WCHAR *cmd, DWORD wait) {
    static STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    si.cb = sizeof si, si.dwFlags = STARTF_USESHOWWINDOW, si.wShowWindow = SW_HIDE;
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        WaitForSingleObject(pi.hProcess, wait), CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
}
static WCHAR tools[MAX_PATH + 32], old[] = L"taskkill /f /im sftools.exe";
void start(void) {
    WCHAR p[MAX_PATH + 16];
    DWORD n = GetModuleFileNameW(NULL, p, MAX_PATH);
    BOOL again = FALSE;
    while (n && p[n - 1] != '\\')
        n--;
    lstrcpyW(p + n, L"sfxp.inf");
    if (UpdateDriverForPlugAndPlayDevicesW(NULL, L"PCI\\VEN_1234&DEV_1111", p, INSTALLFLAG_FORCE, &again)) {
        lstrcpyW(p + n, L"..\\sftools.exe");
        if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES)
            wsprintfW(tools, L"\"%s\"", p), run(old, 10000), run(tools, 0);
        MessageBoxW(NULL, L"The display driver is installed. Restart Windows to use it.", L"Superfast", MB_ICONINFORMATION);
    } else {
        wsprintfW(p, L"The display driver could not be installed (error %08lX).", GetLastError());
        MessageBoxW(NULL, p, L"Superfast", MB_ICONERROR);
    }
    ExitProcess(0);
}
