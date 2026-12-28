# Runs inside Windows for avxapps.sh, from its CD. Serves page.html to Firefox and Edge, and writes their answers to COM1.
$cd = $PSScriptRoot; $sp = [IO.Ports.SerialPort]::new('COM1', 115200); $sp.Open()
function W($s) { $sp.WriteLine("@@$s") }
Add-Type -Name K -Namespace N -MemberDefinition '[DllImport("kernel32")] public static extern bool IsProcessorFeaturePresent(uint n);'
W "go 0 0"; W ("cpu-avx2 " + $(if ([N.K]::IsProcessorFeaturePresent(40)) { 'yes' } else { 'no' }) + " 0")
$t0 = Get-Date
# The C runtime's sine and friends have an FMA path: the bits of the answers, compared outside.
$r = New-Object Random 5; $o = New-Object IO.MemoryStream
foreach ($f in 'Sin', 'Cos', 'Tan', 'Atan', 'Exp', 'Log') { $l = ''; for ($i = 0; $i -lt 12; $i++) { $l += [BitConverter]::DoubleToInt64Bits([Math]::$f($r.NextDouble() * 30 + .01)).ToString('x16') }; W "math-$f $l 0" }
$b = New-Object byte[] 33554432; (New-Object Random 6).NextBytes($b); $p = "$env:temp\avx.bin"; [IO.File]::WriteAllBytes($p, $b)
foreach ($a in 'MD5', 'SHA1', 'SHA256', 'SHA512') { $w = [Diagnostics.Stopwatch]::StartNew(); $h = (Get-FileHash $p -Algorithm $a).Hash.Substring(0, 16); W "hash-$a $h $($w.ElapsedMilliseconds)" }
$w = [Diagnostics.Stopwatch]::StartNew(); Remove-Item "$p.zip" -ErrorAction 0; Compress-Archive $p "$p.zip"; Expand-Archive "$p.zip" "$env:temp\avxz" -Force
W "zip $((Get-FileHash "$env:temp\avxz\avx.bin").Hash.Substring(0, 16)) $($w.ElapsedMilliseconds)"
$h = [Net.HttpListener]::new(); $h.Prefixes.Add('http://localhost:8099/'); $h.Start()
$types = @{ '.html' = 'text/html'; '.wasm' = 'application/wasm'; '.webm' = 'video/webm'; '.mp4' = 'video/mp4'; '.opus' = 'audio/ogg' }
$script:g = $null
function Serve($who) { # until the page has finished, or 10 minutes
  $end = (Get-Date).AddMinutes(10)
  while ((Get-Date) -lt $end) {
    if (-not $script:g) { $script:g = $h.GetContextAsync() } # one that is left from the last browser goes on
    if (-not $script:g.Wait(1000)) { continue }
    $c = $script:g.Result; $script:g = $null; $c.Response.KeepAlive = $false
    try {
      if ($c.Request.HttpMethod -eq 'POST') { $s = [IO.StreamReader]::new($c.Request.InputStream).ReadToEnd(); W $s; $c.Response.Close(); if ($s -like "$who-end*") { return } }
      else {
        $f = Join-Path $cd ($c.Request.Url.LocalPath.TrimStart('/'))
        if (Test-Path -LiteralPath $f -PathType Leaf) { $d = [IO.File]::ReadAllBytes($f); $t = $types[[IO.Path]::GetExtension($f)]; if ($t) { $c.Response.ContentType = $t }; $c.Response.ContentLength64 = $d.Length; $c.Response.OutputStream.Write($d, 0, $d.Length) }
        else { $c.Response.StatusCode = 404 }
        $c.Response.Close()
      }
    } catch { }
  }
  W "$who-timeout error 0"
}
$ff = "$env:ProgramFiles\Mozilla Firefox\firefox.exe"; $ed = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
if (Test-Path $ed) { Start-Process $ed "--no-first-run --user-data-dir=`"$env:temp\avxedge`" --autoplay-policy=no-user-gesture-required --new-window http://localhost:8099/page.html?who=edge"; Serve 'edge'; Get-Process msedge -ErrorAction 0 | Stop-Process -Force -ErrorAction 0 } else { W 'edge error 0 missing' }
if (Test-Path $ff) { $q = "$env:temp\avxff"; New-Item -ItemType Directory -Force $q | Out-Null; Copy-Item "$cd\user.js" $q; Start-Process $ff "-new-instance -profile `"$q`" http://localhost:8099/page.html?who=firefox"; Serve 'firefox' } else { W 'firefox error 0 missing' }
Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Application Error'; StartTime = $t0 } -ErrorAction 0 | ForEach-Object { W ("crash " + (($_.Properties[0, 3, 6, 7] | ForEach-Object Value) -join '_') + " 0") }
W 'all-done 0 0'
