@echo off
rem Windows 7 SP1 64-bit: what setup.cmd does for Windows 10 and 11, from the win7 folder of the same disc (setup.cmd calls it on
rem Windows 7; it also runs on its own). setup7.cmd /q: no questions, no restart. Reports to COM1.
rem The driver's catalog (sfkm7.cat) is signed by the test certificate sf.cer, which this script trusts as root and publisher,
rem so the install asks nothing (docs/win7-3d.md). Windows 7 ranks its own Standard VGA driver higher, so pnputil only
rem stages the package and sfinst7.exe puts it on the device.
setlocal
set O=\\.\COM1
set Q=
if /i "%~1"=="/q" set Q=1
rem started by a 32-bit program: again with the 64-bit cmd, whose folders and registry are the real ones
if defined PROCESSOR_ARCHITEW6432 (
  "%SystemRoot%\Sysnative\cmd.exe" /c ""%~f0" %*"
  exit /b
)
rem 64-bit and Service Pack 1 (build 7601) only, before anything is changed
set A=%PROCESSOR_ARCHITECTURE%
set why=
if /i not "%A%"=="AMD64" set why=a 64-bit Windows 7
ver | find " 6.1.7601" >nul || set why=Windows 7 with Service Pack 1
if defined why (
  >%O% echo failed at version
  echo  The Superfast driver needs %why%. Nothing was changed.
  if not defined Q pause
  exit /b 1
)
if defined Q goto go
net session >nul 2>&1 || (powershell -noprofile -command "Start-Process '%~f0' -Verb RunAs" & exit /b)
echo.
echo  This puts the Superfast graphics driver and guest tools into this Windows 7. It
echo    - turns on Windows' test-signing mode, as the driver has no Microsoft signature
echo    - makes this Windows trust the certificate that signed the driver
echo    - gives the graphics device 60 seconds before Windows calls it hung
echo    - turns Windows hibernation off (Superfast suspends the whole machine instead)
echo    - configures WebDAV sharing (drive Z: at logon) and installs the driver, then restarts Windows
echo.
choice /m " Go on"
if errorlevel 2 exit /b
:go
>%O% echo @@setup7 start
set step=tools
if exist "%~dp0..\sftools.exe" (
  if not exist "%ProgramFiles%\Superfast" mkdir "%ProgramFiles%\Superfast" >nul 2>&1
  taskkill /f /im sftools.exe >nul 2>&1
  copy /y "%~dp0..\sftools.exe" "%ProgramFiles%\Superfast\sftools.exe" >nul || goto bad
  reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v SuperfastClipboard /f >nul 2>&1
  del /f /q "%LOCALAPPDATA%\Superfast\sftools.exe" >nul 2>&1
  reg add "HKLM\Software\Microsoft\Windows\CurrentVersion\Run" /v SuperfastClipboard /t REG_SZ /d "\"%ProgramFiles%\Superfast\sftools.exe\"" /f >nul || goto bad
  if not defined Q start "" "%ProgramFiles%\Superfast\sftools.exe"
)
set step=testsigning
bcdedit /set {current} testsigning on >nul || goto bad
set step=root
certutil -f -addstore Root "%~dp0sf.cer" >nul || goto bad
set step=publisher
certutil -f -addstore TrustedPublisher "%~dp0sf.cer" >nul || goto bad
set step=tdr
reg add HKLM\System\CurrentControlSet\Control\GraphicsDrivers /v TdrDelay /t REG_DWORD /d 60 /f >nul || goto bad
reg add HKLM\System\CurrentControlSet\Control\GraphicsDrivers /v TdrDdiDelay /t REG_DWORD /d 60 /f >nul || goto bad
set step=webclient
sc config WebClient start= auto >nul 2>&1
rem No pointer acceleration: until the guest tools start, Superfast moves Windows' pointer with mouse counts, and 1:1 lands exactly.
rem For this user, the sign-in screen, and new users.
for %%k in ("HKCU\Control Panel\Mouse" "HKU\.DEFAULT\Control Panel\Mouse") do (
  reg add %%k /v MouseSpeed /t REG_SZ /d 0 /f >nul 2>&1
  reg add %%k /v MouseThreshold1 /t REG_SZ /d 0 /f >nul 2>&1
  reg add %%k /v MouseThreshold2 /t REG_SZ /d 0 /f >nul 2>&1
  reg add %%k /v MouseSensitivity /t REG_SZ /d 10 /f >nul 2>&1
)
reg load HKU\SfDefault "%SystemDrive%\Users\Default\NTUSER.DAT" >nul 2>&1 && (
  reg add "HKU\SfDefault\Control Panel\Mouse" /v MouseSpeed /t REG_SZ /d 0 /f >nul 2>&1
  reg add "HKU\SfDefault\Control Panel\Mouse" /v MouseThreshold1 /t REG_SZ /d 0 /f >nul 2>&1
  reg add "HKU\SfDefault\Control Panel\Mouse" /v MouseThreshold2 /t REG_SZ /d 0 /f >nul 2>&1
  reg add "HKU\SfDefault\Control Panel\Mouse" /v MouseSensitivity /t REG_SZ /d 10 /f >nul 2>&1
  reg unload HKU\SfDefault >nul 2>&1
)
reg add HKLM\SYSTEM\CurrentControlSet\Services\WebClient\Parameters /v FileSizeLimitInBytes /t REG_DWORD /d 0xffffffff /f >nul 2>&1
reg add HKLM\SYSTEM\CurrentControlSet\Services\WebClient\Parameters /v FileAttributesLimitInBytes /t REG_DWORD /d 0xffffffff /f >nul 2>&1
rem no proxy auto-detection in this guest: DHCP offers no WPAD/PAC, so WinINet only waits on DNS for wpad
reg add "HKLM\Software\Microsoft\Windows\CurrentVersion\Internet Settings" /v AutoDetect /t REG_DWORD /d 0 /f >nul 2>&1
rem The emulator's clock chip keeps UTC, as for Windows 10 and 11 (their unattended setup sets the same value)
reg add HKLM\SYSTEM\CurrentControlSet\Control\TimeZoneInformation /v RealTimeIsUniversal /t REG_DWORD /d 1 /f >nul 2>&1
set step=share
rem sftools connects drive Z: when a folder is shared. Earlier versions ran net use at sign-in: its console window
rem opened over the user's work about two minutes after the start and took the keyboard.
if exist "%ProgramFiles%\Superfast\sftools.exe" reg delete HKLM\Software\Microsoft\Windows\CurrentVersion\Run /v Mac /f >nul 2>&1
set step=power
rem Suspend in Superfast saves the whole machine (an emulator snapshot) and needs nothing from Windows. Windows 7's own
rem hibernation is turned off: after it the driver finds a new GPU with none of its state and Windows stops with 0x116.
rem The sleep button does nothing, so nothing reaches S4 by accident.
set "sleepbutton=96996bc0-ad50-47ec-923b-6f41874dd9eb"
powercfg /hibernate off >nul 2>&1
for %%s in (SCHEME_CURRENT SCHEME_BALANCED SCHEME_MIN SCHEME_MAX) do (
  powercfg /setacvalueindex %%s SUB_BUTTONS %sleepbutton% 0 >nul 2>&1
  powercfg /setdcvalueindex %%s SUB_BUTTONS %sleepbutton% 0 >nul 2>&1
)
powercfg /setactive SCHEME_CURRENT >nul 2>&1 || >%O% echo @@setup7 power settings failed
:driver
rem Glass, for every user: Windows 7 chose its Basic theme for the display it was installed on and keeps it. Active Setup runs
rem user7.cmd once for each user at their next sign-in, also when another account's password was given to run this setup.
if not exist "%ProgramFiles%\Superfast" mkdir "%ProgramFiles%\Superfast" >nul 2>&1
copy /y "%~dp0aero.ps1" "%ProgramFiles%\Superfast\aero.ps1" >nul 2>&1
copy /y "%~dp0user7.cmd" "%ProgramFiles%\Superfast\user7.cmd" >nul 2>&1
set "active=HKLM\Software\Microsoft\Active Setup\Installed Components\SuperfastUser"
reg add "%active%" /ve /t REG_SZ /d "Superfast" /f >nul 2>&1
reg add "%active%" /v Version /t REG_SZ /d "1,0" /f >nul 2>&1
reg add "%active%" /v StubPath /t REG_SZ /d "cmd /c \"%ProgramFiles%\Superfast\user7.cmd\"" /f >nul 2>&1
set step=pnputil
pnputil -i -a "%~dp0sfkm7.inf" > "%TEMP%\sf7.txt" 2>&1
for /f "usebackq delims=" %%l in ("%TEMP%\sf7.txt") do >%O% echo @@%%l
set step=sfinst7
"%~dp0sfinst7.exe" "%~dp0sfkm7.inf" || goto bad
rem OpenGL is extra: the driver works without it
if exist "%~dp0..\opengl.cmd" call "%~dp0..\opengl.cmd" || >%O% echo @@setup7 opengl failed
if defined Q (>%O% echo installed& exit /b 0)
echo.
echo  Done. Windows restarts in 10 seconds.
>%O% echo installed
shutdown /r /t 10
exit /b
:bad
if defined Q (>%O% echo failed at %step% %errorlevel%& exit /b 1)
echo.
echo  That did not work (step %step%).
>%O% echo failed at %step%
pause
exit /b 1
