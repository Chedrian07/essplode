@echo off
set O=\\.\COM1
echo @@start>%O%
powershell -noprofile -executionpolicy bypass -file "%~dp0t.ps1"
if errorlevel 1 (
  echo @@mic error powershell exit %errorlevel%>%O%
  echo @@end>%O%
)
