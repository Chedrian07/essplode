@echo off
set O=\\.\COM1
echo @@start>%O%
if not exist "%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" goto cs
powershell -noprofile -executionpolicy bypass -file "%~dp0t.ps1"
if errorlevel 1 (
  echo @@mic error powershell exit %errorlevel%>%O%
  echo @@end>%O%
)
exit /b
:cs
"%SystemRoot%\Microsoft.NET\Framework64\v2.0.50727\csc.exe" /nologo /out:"%TEMP%\sfmic.exe" "%~dp0t.cs" "%~dp0m.cs" && "%TEMP%\sfmic.exe"
if not %errorlevel%==0 (
  echo @@mic error compiler or program exit %errorlevel%>%O%
  echo @@end>%O%
)
