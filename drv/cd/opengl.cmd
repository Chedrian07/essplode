@echo off
rem OpenGL for Windows 7 SP1, 10 and 11: Mesa (sfgl.dll, sfgl32.dll) on top of the graphics driver's Direct3D 11. setup.cmd and
rem win7\setup7.cmd call this after the driver is in; it also runs on its own, as administrator.
rem opengl.cmd /remove takes it out again: programs then get Windows' own OpenGL 1.1. Either way it counts from the next restart.
setlocal disabledelayedexpansion
rem started by a 32-bit program: again with the 64-bit cmd, whose folders are the real ones
if not defined PROCESSOR_ARCHITEW6432 goto native
"%SystemRoot%\Sysnative\cmd.exe" /c call "%~f0" %*
exit /b
:native
set "sys=%SystemRoot%\System32"
set "wow=%SystemRoot%\SysWOW64"
set "key=HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}"
set "ours=Get-ChildItem '%key%' -ErrorAction SilentlyContinue | Where-Object { (Get-ItemProperty $_.PSPath).MatchingDeviceId -like 'pci\ven_1234&dev_1111*' }"
if /i "%~1"=="/remove" goto remove
if not exist "%~dp0sfgl.dll" exit /b 0
if not exist "%~dp0sfgl32.dll" exit /b 1
rem A program may be using the old files: Windows lets them be renamed, and the next run deletes them.
del /f /q "%sys%\sfgl.old*" "%wow%\sfgl.old*" >nul 2>&1
if exist "%sys%\sfgl.dll" ren "%sys%\sfgl.dll" sfgl.old%random% >nul 2>&1
if exist "%wow%\sfgl.dll" ren "%wow%\sfgl.dll" sfgl.old%random% >nul 2>&1
copy /y "%~dp0sfgl.dll" "%sys%\sfgl.dll" >nul || exit /b 1
copy /y "%~dp0sfgl32.dll" "%wow%\sfgl.dll" >nul || exit /b 1
rem Where Windows' opengl32.dll looks for a graphics driver's OpenGL: names of files in System32 and SysWOW64
powershell -NoProfile -ExecutionPolicy Bypass -Command "$k = @(%ours%); if (-not $k) { exit 1 }; foreach ($d in $k) { foreach ($n in 'OpenGLDriverName', 'OpenGLDriverNameWow') { New-ItemProperty $d.PSPath $n -Value 'sfgl.dll' -PropertyType String -Force -ErrorAction Stop | Out-Null }; foreach ($n in 'OpenGLVersion', 'OpenGLFlags', 'OpenGLVersionWow', 'OpenGLFlagsWow') { New-ItemProperty $d.PSPath $n -Value 1 -PropertyType DWord -Force -ErrorAction Stop | Out-Null } }"
exit /b %errorlevel%
:remove
powershell -NoProfile -ExecutionPolicy Bypass -Command "%ours% | ForEach-Object { $d = $_.PSPath; foreach ($n in 'OpenGLDriverName', 'OpenGLDriverNameWow', 'OpenGLVersion', 'OpenGLFlags', 'OpenGLVersionWow', 'OpenGLFlagsWow') { Remove-ItemProperty $d $n -ErrorAction SilentlyContinue } }"
for %%d in ("%sys%" "%wow%") do (
  del /f /q "%%~d\sfgl.dll" "%%~d\sfgl.old*" >nul 2>&1
  if exist "%%~d\sfgl.dll" ren "%%~d\sfgl.dll" sfgl.old%random% >nul 2>&1
)
rem What a program still holds, Windows deletes at the next start (MoveFileEx, 4 = MOVEFILE_DELAY_UNTIL_REBOOT; Q stands for a quote)
if exist "%sys%\sfgl.old*" goto held
if exist "%wow%\sfgl.old*" goto held
exit /b 0
:held
powershell -NoProfile -ExecutionPolicy Bypass -Command "Add-Type -Name K -Namespace Sfgl -MemberDefinition ('[DllImport(Qkernel32.dllQ, CharSet = CharSet.Unicode)] public static extern bool MoveFileEx(string a, IntPtr b, int f);'.Replace('Q', [string][char]34)); Get-ChildItem ($env:SystemRoot + '\System32\sfgl.old*'), ($env:SystemRoot + '\SysWOW64\sfgl.old*') | ForEach-Object { [void][Sfgl.K]::MoveFileEx($_.FullName, [IntPtr]::Zero, 4) }"
exit /b 0
