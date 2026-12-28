# Run by check.sh (WIN7=1) inside Windows 7, whose PowerShell is 2.0. Each result is a word on COM1.
param([switch]$Gfx)
function say($t) { cmd /c "echo $t>\\.\COM1" }
say 'w7go'
Add-Type -TypeDefinition 'using System.Runtime.InteropServices; public class W7 {
  [DllImport("winmm.dll")] public static extern int waveOutGetNumDevs();
  [DllImport("dwmapi.dll")] public static extern int DwmIsCompositionEnabled(out bool on); }'
1..20 | % { try {
  $q = [Net.WebRequest]::Create('http://www.msftconnecttest.com/connecttest.txt'); $q.Timeout = 3000
  $a = $q.GetResponse(); if ([int]$a.StatusCode -eq 200) { say 'netok200' }; $a.Close()
} catch { say 'neterr' } }
try {
  $p = New-Object Media.SoundPlayer "$env:SystemRoot\Media\chimes.wav"; $p.PlaySync()
  if ([W7]::waveOutGetNumDevs() -gt 0) { say 'w7sndok' }
} catch { say 'w7snderr' }
$on = $false; $rc = [W7]::DwmIsCompositionEnabled([ref]$on)
if ($rc -eq 0 -and $on) { say 'w7aero' } else { say 'w7basic' }
if ($Gfx) {
$g = Start-Process "$env:ProgramFiles\Microsoft Games\Solitaire\Solitaire.exe" -PassThru
Start-Sleep 12
say 'w7solitaire'
Start-Sleep 12
if ($g -and !$g.HasExited) { say 'w7solok'; $g.CloseMainWindow() | Out-Null }
}
say 'w7done'
Remove-Item $MyInvocation.MyCommand.Path
