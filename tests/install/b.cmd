@echo off
set O=\\.\COM1
echo @@start>%O%
if exist c:\sf\gpu goto after
powershell -noprofile -command "Start-Process d:\inst.cmd -Verb RunAs"
goto :eof
:after
powershell -noprofile -command "Get-PnpDevice -Class Display | %% { 'st {0:x}' -f (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemStatus).Data; 'pnp '+$_.FriendlyName+' '+$_.Status+' '+$_.Problem }; Get-CimInstance Win32_VideoController | %% { 'video '+$_.Name+' '+$_.CurrentHorizontalResolution+'x'+$_.CurrentVerticalResolution+' '+$_.CurrentRefreshRate }" > %TEMP%\s.txt 2>&1
for /f "usebackq delims=" %%l in ("%TEMP%\s.txt") do echo @@%%l>%O%
echo @@end>%O%
