# The same work again and again, timed in Windows: program starts, PowerShell starts, threads that hand over to each other,
# files, and a window. One line for each round: work NAME ms.
function Out-Com($s) { cmd /c "echo @@$s>\\.\COM1" }
$sw = New-Object System.Diagnostics.Stopwatch
function Time-It($name, $f) { $sw.Restart(); & $f; Out-Com ("work " + $name + " " + $sw.ElapsedMilliseconds) }
$d = "$env:temp\work"; New-Item -ItemType Directory -Force $d | Out-Null
Set-Content "$d\l.cmd" "@for /l %%i in (1,1,150) do @hostname.exe >nul"
Add-Type 'using System.Threading; public class PP { public static void Run(int n) { var a = new AutoResetEvent(false); var b = new AutoResetEvent(false); var t = new Thread(() => { for (int i = 0; i < n; i++) { a.WaitOne(); b.Set(); } }); t.Start(); for (int i = 0; i < n; i++) { a.Set(); b.WaitOne(); } t.Join(); } }'
for ($r = 0; $r -lt 6; $r++) {
  Time-It 'launch' { & cmd /c "$d\l.cmd" }
  Time-It 'pshell' { for ($i = 0; $i -lt 2; $i++) { powershell -noprofile -command "Get-Process | Sort-Object CPU | Out-Null" } }
  Time-It 'switch' { [PP]::Run(60000) }
  Time-It 'files' { for ($i = 0; $i -lt 1500; $i++) { [IO.File]::WriteAllText("$d\f$i", "x" * 200) }; Get-ChildItem $d -Filter f* | Remove-Item }
  Time-It 'window' { for ($i = 0; $i -lt 3; $i++) { $p = Start-Process "$env:windir\system32\charmap.exe" -PassThru; $null = $p.WaitForInputIdle(20000); $p.Kill(); $p.WaitForExit() } }
}
Remove-Item -Recurse -Force $d
Out-Com 'end'
