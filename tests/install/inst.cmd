@echo off
set O=\\.\COM1
md c:\sf
cd /d c:\sf
copy /y d:\sfkm.* . >nul
copy /y d:\sfum.dll . >nul
copy /y d:\mk.cdf . >nul
call :all > log.txt 2>&1
for /f "usebackq delims=" %%l in ("log.txt") do echo @@%%l>%O%
echo @@installed>%O%
logman stop dx -ets
tracerpt c:\sf\t.etl -of CSV -o c:\sf\t.csv -summary c:\sf\s.txt -y >nul
echo @@csv>%O%
copy /b c:\sf\t.csv %O% >nul
echo @@csvend>%O%
echo 1 > gpu
call d:\b.cmd
goto :eof
:all
d:\makecat.exe -v mk.cdf
powershell -noprofile -command "$c=New-Object Security.Cryptography.X509Certificates.X509Certificate2('d:\sf.pfx','test'); Set-AuthenticodeSignature c:\sf\sfkm.cat $c -HashAlgorithm SHA256 | fl Status,StatusMessage"
logman start dx -p Microsoft-Windows-DxgKrnl 0xffffffffffffffff 5 -o c:\sf\t.etl -ets
pnputil /add-driver c:\sf\sfkm.inf /install
powershell -noprofile -command "Get-Content c:\windows\inf\setupapi.dev.log -Tail 45 | select-string sfkm,error,!!!,fail"
