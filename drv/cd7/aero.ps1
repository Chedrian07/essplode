# At sign-in, until it has worked: Windows 7 picked its Basic theme for the display it was installed on and keeps it.
# Opens the Windows 7 theme (glass) unless the user has chosen another one, and closes the Personalization window that leaves.
$k = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes'
$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
function theme { (Get-ItemProperty $k).CurrentTheme }
function pages($sh) { @($sh.Windows() | ? { try { $_.Document.Folder.Self.Path -like '*{ED834ED6-4B5A-4bfe-8F11-A626DCB6A921}*' -or $_.Document.Folder.Self.Path -like '*{26EE0668-A00A-44D7-9371-BEB064C98683}\1\pageThemeHub*' } catch { $false } }) }
for ($i = 0; $i -lt 60 -and !(Get-Process explorer -ErrorAction SilentlyContinue); $i++) { Start-Sleep 1 }
Start-Sleep 5 # the desktop can open files now
for ($n = 0; $n -lt 3 -and (theme) -like '*\basic.theme'; $n++) {
  $sh = New-Object -ComObject Shell.Application
  Start-Process "$env:SystemRoot\Resources\Themes\aero.theme"
  for ($i = 0; $i -lt 40; $i++) {
    Start-Sleep -Milliseconds 500
    if ((theme) -like '*\aero.theme' -and @(pages $sh).Count) { Start-Sleep 1; @(pages $sh) | % { $_.Quit() }; break }
  }
}
if ((theme) -notlike '*\basic.theme') { Remove-ItemProperty $run SuperfastAero -ErrorAction SilentlyContinue }
