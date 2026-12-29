# Windows Vista SP1 or SP2 64-bit: the display driver

**Only 64-bit Vista with Service Pack 1 or 2 is supported**; it was tested with SP2. The first release (no service pack) does not start
from UEFI firmware, which is all that Essplode has for it, and 32-bit Windows is not supported at all. `setup6.cmd` refuses both.

The Windows 7 sources (docs/win7-3d.md) built with `SF_VISTA` as well: WDDM 1.0, DDI 0x1053, `NTamd64.6.0`, no GDI
acceleration (`DxgkDdiRenderKm` is WDDM 1.1).

    VISTA=1 sh drv/build7.sh ; VISTA=1 sh drv/buildum.sh ; VISTA=1 sh drv/cd7.sh     # build/driver6.iso
    sh drv/cd.sh                                                                     # build/driver.iso, with vista/

In the guest, `setup.cmd` on the disc installs everything on Vista: driver, guest tools, shared folder, glass.

## State (2026-12-21)

- Works: the driver installs (SHA-1, test signing), starts after a restart, and shows the desktop. Vista names the
  display "Superfast Graphics".
- Works: Aero glass and Flip 3D. `setup6.cmd` turns glass on; Vista also does by itself after
  `winsat dwm` (329 F/s, 17431 MB/s in a run on two cores) and a restart. It needs an emulator that signals the PM timer's rollover (see below).
- Works, with the guest tools running: the screen follows the window's size, with glass on too (1600x900, 1000x700,
  1280x800), in about 2 to 3 seconds, also through 13 quick changes in a row, and the pointer lands exactly. Without the
  tools Vista keeps the size it had, as Windows 10 does.
- Works: Essplode's suspend and resume with glass on.
- Works: glass for 45 minutes (2026-12-22), 32 of them with windows opening, Flip 3D and resizes on repeat; `dwm.exe` stayed up and
  the Application log had no errors.
- Not tested: games, other Direct3D programs.

## What kept glass off

1. **`dwm.exe` crashed in d3d9.dll 6.0.6002.18005 at +0x202f4, at every start.** At +0xdbec d3d9.dll reads
   `D3DCAPS9.Caps`: with 0x40 (`DDCAPS_BLT`) clear it marks the adapter as one without DirectDraw support. It then makes
   no primary surface for a full-screen device, and sets the display mode with a null one. `caps9()` reports the bit in
   the Vista build. Windows 7 does not look at it.
2. **Then glass went off after some seconds to a minute.** `dwm.exe` stopped itself with a breakpoint (0x80000003, from
   milcore.dll). Vista keeps `QueryPerformanceCounter` with the 24-bit ACPI PM timer and counts its rollovers by the
   interrupt that comes when the timer's top bit changes (`TMR_STS`). The emulator never raised it, so the clock jumped
   back 4.7 s every 4.7 s. `winsat dwm` gave impossible scores for the same reason. Fixed in `src/pc.c`.

Ruled out on the way: X8R8G8B8 source modes instead of A8R8G8B8 (the screen stays black, as on Windows 7),
`FORMATOP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET` on A8R8G8B8. Untested: `MultiEngineAware`, which is off as on Windows 7
(which crashes with it).

## Looking into it

Build with `SAY=1`, make `c:\sf`, start with `FW_LOG=1`, and remove "fw: " from the log. The driver logs crashes in the
programs that use it, and Vista's log has the rest: `wevtutil qe Application /c:8 /rd:true /f:text`.

To turn glass on without the assessment (as administrator):

    reg add HKLM\Software\Microsoft\Windows\DWM /v UseMachineCheck /t REG_DWORD /d 0 /f
    reg add HKCU\Software\Microsoft\Windows\DWM /v Composition /t REG_DWORD /d 1 /f
    reg add HKCU\Software\Microsoft\Windows\DWM /v CompositionPolicy /t REG_DWORD /d 2 /f
    net stop uxsms & net start uxsms
