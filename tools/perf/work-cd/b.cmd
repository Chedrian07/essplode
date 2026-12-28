@echo off
set O=\\.\COM1
echo @@start>%O%
powershell -noprofile -executionpolicy bypass -file d:\t.ps1
