$sp = [System.IO.Ports.SerialPort]::new('COM1', 115200)
$sp.Open()
function W($s) { $sp.WriteLine($s) }

$apps = @(
  @{ N='edge'; X='msedge'; P="${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"; A='--no-first-run about:blank' },
  @{ N='firefox'; X='firefox'; P="$env:ProgramFiles\Mozilla Firefox\firefox.exe"; A='about:blank' },
  @{ N='notepad'; X='notepad'; P="$env:windir\system32\notepad.exe"; A='' },
  @{ N='mspaint'; X='mspaint'; P="$env:windir\system32\mspaint.exe"; A='' },
  @{ N='explorer'; X='explorer'; P="$env:windir\explorer.exe"; A='C:\Windows' },
  @{ N='taskmgr'; X='taskmgr'; P="$env:windir\system32\taskmgr.exe"; A='' }
)

function Measure-App($a, $tag) {
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  if ($a.A -ne '') {
    $p = Start-Process -FilePath $a.P -ArgumentList $a.A -PassThru
  } else {
    $p = Start-Process -FilePath $a.P -PassThru
  }
  $wt = -1; $st = -1; $wtitle = ''; $wh = 0
  while ($sw.ElapsedMilliseconds -lt 20000) {
    $q = @(Get-Process -Name $a.X -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 -and $_.MainWindowTitle })
    if ($q.Count -gt 0) {
      $wt = $sw.ElapsedMilliseconds
      $wtitle = $q[0].MainWindowTitle
      $wh = $q[0].MainWindowHandle
      break
    }
    Start-Sleep -Milliseconds 50
  }
  while ($sw.ElapsedMilliseconds -lt 20000) {
    $c1 = @(Get-Process -Name $a.X -ErrorAction SilentlyContinue | Measure-Object -Property CPU -Sum)[0].Sum
    if ($null -eq $c1) { $c1 = 0 }
    Start-Sleep -Milliseconds 500
    $c2 = @(Get-Process -Name $a.X -ErrorAction SilentlyContinue | Measure-Object -Property CPU -Sum)[0].Sum
    if ($null -eq $c2) { $c2 = 0 }
    $d = $c2 - $c1
    if ($d -lt 0) { $d = 0 }
    if ($d -lt 0.025) { $st = $sw.ElapsedMilliseconds; break }
  }
  W "@@$tag $($a.N) window $wt settled $st"
  if ($a.X -eq 'explorer') {
    if ($wh -ne 0) {
      $es = @(Get-Process -Name explorer -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 -and ($_.MainWindowTitle -eq $wtitle -or $_.MainWindowHandle -eq $wh) })
      foreach ($e in $es) { [void]$e.CloseMainWindow() }
    }
  } else {
    $ps = @(Get-Process -Name $a.X -ErrorAction SilentlyContinue)
    foreach ($x in $ps) { [void]$x.CloseMainWindow() }
    Start-Sleep -Seconds 3
    Get-Process -Name $a.X -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
  }
  Start-Sleep -Seconds 5
}

try {
  Start-Sleep -Seconds 20
  foreach ($a in $apps) {
    if (Test-Path -LiteralPath $a.P) { Measure-App $a 'app' } else { W "@@app $($a.N) missing" }
  }
  foreach ($a in $apps) {
    if (Test-Path -LiteralPath $a.P) { Measure-App $a 'warm' } else { W "@@warm $($a.N) missing" }
  }
} finally {
  $sp.Close()
}
