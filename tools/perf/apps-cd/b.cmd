@echo off
setlocal
set O=\\.\COM1
mode com1: baud=115200 parity=n data=8 stop=1 to=off xon=off odsr=off octs=off dtr=off rts=off idsr=off >nul
echo @@start>%O%
powershell -noprofile -executionpolicy bypass -file %~dp0t.ps1
echo @@end>%O%
