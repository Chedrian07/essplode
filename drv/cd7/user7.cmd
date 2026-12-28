@echo off
rem Once for each user of this Windows 7, at their next sign-in (Active Setup, set by setup7.cmd): no pointer acceleration, as the
rem Mac places the pointer, and glass (aero.ps1, which needs the desktop and so runs from the Run key and then removes the entry).
reg add "HKCU\Control Panel\Mouse" /v MouseSpeed /t REG_SZ /d 0 /f >nul 2>&1
reg add "HKCU\Control Panel\Mouse" /v MouseThreshold1 /t REG_SZ /d 0 /f >nul 2>&1
reg add "HKCU\Control Panel\Mouse" /v MouseThreshold2 /t REG_SZ /d 0 /f >nul 2>&1
rem (a bare "powershell" does not start from Run)
reg add HKCU\Software\Microsoft\Windows\CurrentVersion\Run /v SuperfastAero /t REG_SZ /d "\"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe\" -WindowStyle Hidden -NoProfile -ExecutionPolicy Bypass -File \"%ProgramFiles%\Superfast\aero.ps1\"" /f >nul 2>&1
