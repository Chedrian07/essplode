@echo off
title Superfast graphics driver
ver | find " 6.1." >nul && goto win7
ver | find " 6.0." >nul && goto vista
if /i "%~1"=="/q" goto go
if /i "%~1"=="/power" goto powerlater
net session >nul 2>&1 || (powershell -noprofile -command "Start-Process '%~f0' -Verb RunAs" & exit /b)
echo.
rem setup.cmd /q: no questions, no restart (Windows 11 setup runs it, see windows11.sh)
echo  This puts the Superfast graphics driver into this Windows. It
echo    - turns on Windows' test-signing mode, as the driver has no Microsoft signature
echo    - makes this Windows trust the certificate that signed the driver
echo    - gives the graphics device 60 seconds before Windows calls it hung (shader compiles on first use can take a while)
echo    - configures the Windows sleep button for hibernation and turns fast startup off
echo    - configures WebDAV sharing (drive Z: at logon) and installs the driver, then restarts Windows
echo.
choice /m " Go on"
if errorlevel 2 exit /b
:go
set step=clipboardtools
if exist "%~dp0sftools.exe" (
  if not exist "%ProgramFiles%\Superfast" mkdir "%ProgramFiles%\Superfast" >nul 2>&1
  taskkill /f /im sftools.exe >nul 2>&1
  copy /y "%~dp0sftools.exe" "%ProgramFiles%\Superfast\sftools.exe" >nul || goto bad
  rem sftools runs in the user's normal session (Z: and Explorer windows live there). Clock sync after restore
  rem only works for an elevated session; elsewhere Windows' own time service corrects the clock.
  powershell -NoProfile -Command "Unregister-ScheduledTask -TaskName 'SuperfastTools' -Confirm:$false" >nul 2>&1
  rem a per-user copy that sftools made when the Program Files one was missing: this install replaces it
  reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v SuperfastClipboard /f >nul 2>&1
  del /f /q "%LOCALAPPDATA%\Superfast\sftools.exe" >nul 2>&1
  reg add "HKLM\Software\Microsoft\Windows\CurrentVersion\Run" /v SuperfastClipboard /t REG_SZ /d "\"%ProgramFiles%\Superfast\sftools.exe\"" /f >nul || goto bad
  if /i not "%~1"=="/q" start "" "%ProgramFiles%\Superfast\sftools.exe"
)
set step=testsigning
bcdedit /set {current} testsigning on || goto bad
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
rem WebDAV speed: let the redirector cache a whole folder's attributes,
rem not just the first 1000000 bytes of PROPFIND replies, or big folders are re-asked file by file
reg add HKLM\SYSTEM\CurrentControlSet\Services\WebClient\Parameters /v FileAttributesLimitInBytes /t REG_DWORD /d 0xffffffff /f >nul 2>&1
rem no proxy auto-detection in this guest: DHCP offers no WPAD/PAC, so WinINet only waits on DNS for wpad
reg add "HKLM\Software\Microsoft\Windows\CurrentVersion\Internet Settings" /v AutoDetect /t REG_DWORD /d 0 /f >nul 2>&1
set step=share
rem sftools connects drive Z: when a folder is shared. Earlier versions ran net use at sign-in: its console window
rem opened over the user's work about two minutes after the start and took the keyboard.
if exist "%ProgramFiles%\Superfast\sftools.exe" reg delete HKLM\Software\Microsoft\Windows\CurrentVersion\Run /v Mac /f >nul 2>&1
set step=power
call :power && goto driver
rem Windows' own setup runs this before power settings can change. Its answer file runs the copy below with /power at the first sign-in.
if /i "%~1"=="/q" (mkdir "%ProgramFiles%\Superfast" >nul 2>&1 & copy /y "%~f0" "%ProgramFiles%\Superfast\setup.cmd" >nul 2>&1 & goto driver)
echo  Warning - could not configure Suspend or Fast Startup. Continuing driver installation.
:driver
set step=pnputil
pnputil /add-driver "%~dp0sfkm.inf" /install
if not errorlevel 1 goto good
if errorlevel 259 if not errorlevel 260 goto good
if errorlevel 3010 if not errorlevel 3011 goto good
goto bad
:good
rem OpenGL is extra: the driver works without it
if exist "%~dp0opengl.cmd" call "%~dp0opengl.cmd" || echo opengl failed>\\.\COM1
if /i "%~1"=="/q" (echo installed>\\.\COM1& exit /b 0)
echo.
echo  Done. Windows restarts in 10 seconds.
echo installed>\\.\COM1
shutdown /r /t 10
exit /b
:bad
if /i "%~1"=="/q" (>\\.\COM1 echo failed at %step% %errorlevel%& exit /b 1)
echo.
echo  That did not work. remove.cmd removes the driver but leaves the power settings in place.
echo failed>\\.\COM1
pause
exit /b
rem setup.cmd /power: only the power settings
:powerlater
call :power && echo power settings done>\\.\COM1
exit /b
:power
rem Suspend in Superfast presses the sleep button: Windows hibernates and the next start resumes. No fast startup, so Shut Down really shuts down.
rem A reduced hiberfile supports fast startup only. Use the sleep button setting GUID for AC and DC.
set "sleepbutton=96996bc0-ad50-47ec-923b-6f41874dd9eb"
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power" /v HiberbootEnabled /t REG_DWORD /d 0 /f >nul
set what=hibernate
powercfg /hibernate on >nul || goto powerwarn
set what=hiberfile
powercfg /hibernate /type full >nul || goto powerwarn
set what=button
powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS %sleepbutton% 2 >nul || goto powerwarn
powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS %sleepbutton% 2 >nul || goto powerwarn
set what=scheme
powercfg /setactive SCHEME_CURRENT >nul || goto powerwarn
rem The other plans too, if this Windows has them
for %%s in (SCHEME_BALANCED SCHEME_MIN SCHEME_MAX) do (
  powercfg /setacvalueindex %%s SUB_BUTTONS %sleepbutton% 2 >nul 2>&1
  powercfg /setdcvalueindex %%s SUB_BUTTONS %sleepbutton% 2 >nul 2>&1
)
rem Turning hibernation on can turn fast startup back on
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power" /v HiberbootEnabled /t REG_DWORD /d 0 /f >nul
exit /b 0
:powerwarn
echo power settings failed at %what%>\\.\COM1
exit /b 1
:win7
rem Windows 7 SP1: its own driver build and steps (win7\setup7.cmd)
if not exist "%~dp0win7\setup7.cmd" (
  echo  This disc has no Windows 7 driver.
  if /i not "%~1"=="/q" pause
  exit /b 1
)
call "%~dp0win7\setup7.cmd" %*
exit /b

:vista
rem Windows Vista SP1 or SP2: its own driver build and steps (vista\setup6.cmd)
if not exist "%~dp0vista\setup6.cmd" (
  echo  This disc has no Windows Vista driver.
  if /i not "%~1"=="/q" pause
  exit /b 1
)
call "%~dp0vista\setup6.cmd" %*
exit /b
