# Run by extra.sh inside Windows (PowerShell 2.0 on Windows 7 is enough): extra.ps1 STEP. Each answer is a line on COM1.
param([string]$step)
$port = New-Object IO.Ports.SerialPort 'COM1', 115200 # open throughout: Windows 11 frees it only some time after each use
for ($i = 0; $i -lt 60 -and !$port.IsOpen; $i++) { try { $port.Open() } catch { Start-Sleep -Milliseconds 500 } }
function say($t) { $port.WriteLine("x-$step $t") }
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$cb = [Windows.Forms.Clipboard]
$dir = 'C:\sfx'
function md5($p) { ([BitConverter]::ToString([Security.Cryptography.MD5]::Create().ComputeHash([IO.File]::ReadAllBytes($p))) -replace '-', '').ToLower() }
function files { # the files that setfiles copies and dragwin shows
  New-Item "$dir\Folder A" -ItemType Directory -Force | Out-Null
  [IO.File]::WriteAllText("$dir\Report 2026.txt", 'guestfile'); [IO.File]::WriteAllText("$dir\Folder A\inner.txt", 'inner')
}
function items($class) { # what every Explorer window shows, by UI Automation
  $a = [Windows.Automation.AutomationElement]
  $w = $a::RootElement.FindAll('Children', (New-Object Windows.Automation.PropertyCondition($a::ClassNameProperty, 'CabinetWClass')))
  $c = New-Object Windows.Automation.PropertyCondition($a::ControlTypeProperty, [Windows.Automation.ControlType]::ListItem)
  foreach ($x in $w) { $x.FindAll('Descendants', $c) }
}
function closeall { $s = New-Object -ComObject Shell.Application; @($s.Windows()) | % { try { $_.Quit() } catch {} } }
switch ($step) {
  'show' {
    $o = $cb::GetDataObject()
    if ($o) {
      say ("formats " + ($o.GetFormats() -join ',').Replace(' ', ''))
      if ($cb::ContainsText()) { say ("text " + $cb::GetText()) }
      $d = $o.GetData('DeviceIndependentBitmap')
      if ($d) {
        $b = New-Object byte[] 40; [void]$d.Read($b, 0, 40)
        say ("image " + [BitConverter]::ToInt32($b, 4) + 'x' + [Math]::Abs([BitConverter]::ToInt32($b, 8)))
        $g = $cb::GetImage(); if ($g) { $p = ([Drawing.Bitmap]$g).GetPixel(5, 5); say ("pixel " + $p.R + ' ' + $p.G + ' ' + $p.B) }
      }
      foreach ($f in $cb::GetFileDropList()) {
        if ([IO.Directory]::Exists($f)) { Get-ChildItem $f | % { say ("file " + [IO.Path]::GetFileName($f) + '/' + $_.Name + ' ' + (md5 $_.FullName)) } }
        else { say ("file " + [IO.Path]::GetFileName($f) + ' ' + (md5 $f)) }
      }
    }
  }
  'setimg' {
    $b = New-Object Drawing.Bitmap 320, 200; $g = [Drawing.Graphics]::FromImage($b); $g.Clear([Drawing.Color]::FromArgb(40, 160, 220)); $g.Dispose()
    $cb::SetDataObject($b, $true, 20, 100)
  }
  'setfiles' {
    files; $l = New-Object Collections.Specialized.StringCollection
    [void]$l.Add("$dir\Report 2026.txt"); [void]$l.Add("$dir\Folder A"); $cb::SetFileDropList($l)
  }
  'dragwin' { # an Explorer window with a file to drag, and where the file is
    Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
    files; closeall; explorer $dir; Start-Sleep 7
    foreach ($i in items) { if ($i.Current.Name -like 'Report 2026*') { $r = $i.Current.BoundingRectangle; say ("at " + [int]($r.Left + 34) + ' ' + [int]($r.Top + $r.Height / 2)); break } }
    Start-Sleep 25; closeall
  }
  'refresh' { # an open window on the shared folder, while the Mac adds a file there
    Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
    closeall; explorer 'Z:\'; Start-Sleep 9
    $n = @(items | % { $_.Current.Name }); say ("open " + $n.Count)
    $t = [Diagnostics.Stopwatch]::StartNew(); $seen = 'never'
    while ($t.Elapsed.TotalSeconds -lt 45) {
      if (items | ? { $_.Current.Name -like 'added-later*' }) { $seen = [int]$t.Elapsed.TotalSeconds; break }
      Start-Sleep 1
    }
    say "seen $seen"; closeall
  }
  'reads' { # Z: read over and over: Windows once refused it after ten reads, and Windows 7 took 5 s for each
    $bad = 0; $slow = 0
    1..30 | % {
      $t = [Diagnostics.Stopwatch]::StartNew()
      try { if (!@(Get-ChildItem Z:\ -ErrorAction Stop).Count) { $bad++ } } catch { $bad++ }
      $slow = [Math]::Max($slow, $t.ElapsedMilliseconds); Start-Sleep -Milliseconds 700
    }
    say "failed $bad, slowest $slow ms"
  }
  'many' { # small files, copied one after another: each may take a connection of its own
    $t = [Diagnostics.Stopwatch]::StartNew(); $o = "$env:TEMP\sfmany"; New-Item $o -ItemType Directory -Force | Out-Null
    $n = 0; $bad = 0
    foreach ($k in 1..600) {
      try { Copy-Item "Z:\many\$k.txt" "$o\$k.txt" -Force -ErrorAction Stop; $n++ } catch { $bad++; continue }
      if ([IO.File]::ReadAllText("$o\$k.txt").Trim() -ne "small $k") { $bad++ }
    }
    say "copied $n, wrong $bad, $([int]$t.Elapsed.TotalSeconds) s"
  }
  'sound' { (New-Object Media.SoundPlayer "$env:SystemRoot\Media\chimes.wav").PlaySync() }
  'net' { try { $q = [Net.WebRequest]::Create('http://www.msftconnecttest.com/connecttest.txt'); $q.Timeout = 8000; $a = $q.GetResponse(); say ([int]$a.StatusCode); $a.Close() } catch { say 'error' } }
}
say 'end'
$port.Close()
