# Windows 7 SP1 64-bit: the 3D driver

The same driver source as Windows 10 and 11. Windows 7 needs WDDM 1.1, so its parts are built with `SF_WIN7` as separate
files: `sfkm7.sys`, `sfum7.dll` and `sfum732.dll`. Without `SF_WIN7`, `sfkm.sys`, `sfdisp.sys`, `sfum.dll` and
`sfum32.dll` build byte for byte as before; only the PE timestamp and checksum differ.

## State

- Works: the driver installs, signed only on the Mac. Device Manager shows "Superfast Graphics" with no error, and the
  desktop is drawn through it.
- Works: Direct3D 11 (feature level 11_0) draws, and so do a Direct3D 9Ex device and a Direct3D 10.1 device at level
  10_1. `tests/win/d3d7.c` checks these.
- Works: Aero. DWM composites through the driver (glass, shadows, taskbar previews), and GDI's drawing is right: text in
  cmd, Notepad and Explorer, the taskbar and the Start menu. Three things were in the way; each is described below.

### Why Aero did not start, and what fixed it

1. **WDDM 1.1 needs three things together.** Windows 7's kernel reports a driver as WDDM 1.1 (`KMTQAITYPE_DRIVERVERSION`
   1105) only if it has `DxgkDdiRenderKm`, `DxgkDdiQueryVidPnHWCapability` and
   `PresentationCaps.SupportKernelModeCommandBuffer`. Without them it reports 1000 (WDDM 1.0). DWM then limits itself to
   feature level 9_3, fails, and logs event 9007 ("WDDM is not in use"). `render_km` (GDI acceleration) was added for
   this. `AlignmentShift = 4` is set too, because the spec wants at least 2.
2. **DescribeAllocation's refresh rate must equal the mode's.** Windows 7 flips only to an allocation whose refresh
   rate is exactly the committed mode's `VSyncFreq`: `hz*1000/1000`, not `hz/1`. Otherwise DWM's flips never reach
   `DxgkDdiPresent` or `SetVidPnSourceAddress`, its present queue never retires, and it quits (event 9002). WDDM 1.1
   has no `Flags` or `Rotation` fields to fill there.
3. **GDI's source blocks.** Windows 7's GDI (cdd) packs small bitmaps into blocks of their own inside one staging
   surface. Each block has its own pitch, passed as `SrcPitch` in BitBlt, AlphaBlend, StretchBlt and TransparentBlt,
   with source rects far below the surface's height. ClearType's coverage is a block of 4 bytes per pixel, found by
   `AlphaSurfPitch` and `DstToAlphaOffsetX/Y`. Those offsets can be tens of thousands of rows, so they need 32 bits.
   When a source pitch differs from the surface's, `render_km` sends `SFC_GDI` (drv/sfgpu.h) with it, and the Mac side
   (`gdi()` in src/render.m) reads pixel (x, y) at `y*pitch + x*4` of the surface's memory. `SFC_GDI` also does every
   ROP3, premultiplied alpha blend, colour key, stretch (point, or filtered for HALFTONE) and ClearType. ClearType
   ignores the gamma tables and mixes linearly. Windows 10 never sends `SFC_GDI`.

4. **One number per device.** Without `MultiEngineAware`, Windows 7 never calls `DxgkDdiCreateContext`; Render, RenderKm and
   Present get the device's handle. `KDevice` therefore starts with the same fields as `KContext` and has its own number,
   by which the Mac keeps object ids apart. Before this, DWM and any other 3D program shared one, and Solitaire froze the desktop.

Ruled out along the way: fences and DMA completion; the Primary flag and VidPnSourceId of DWM's primaries;
SetDisplayMode (it succeeds); and making GDI's surfaces linear and CPU-visible (not needed). MultiEngineAware crashes
Windows 7 (0x3B), so it is off there. Offering X8R8G8B8 source modes leaves a black screen.
- Works: glass after a clean install. Windows 7 picks its Basic theme for the display it was installed on and keeps it when
  a better driver arrives. Active Setup runs `user7.cmd` once for each user, which puts `aero.ps1` in their Run key; it opens `aero.theme`,
  closes the Personalization window that leaves, and removes itself. A theme the user picked is left alone.
- Not yet: Direct3D 10.1 devices at feature levels 10_0 and 9_x (E_NOINTERFACE).

## Building

    cd drv
    sh build7.sh                          # out/sfkm7.sys and out/sfinst7.exe (SAY=1 TRACING=1 for traces on port 0x402)
    W7=1 sh buildum.sh                    # out/sfum7.dll, out/sfum732.dll (SAY=1: c:\sf\umd7.log in the guest)
    KEY=/path/to/key sh cd7.sh            # out/cd7 and build/driver7.iso, signed with SHA-1
    KEY=/path/to/key sh cd.sh             # build/driver.iso: the Windows 10/11 disc, with out/cd7 as its win7 folder

`cd7.sh` only reads `sf.key` from `KEY`. From that key it makes its own test certificate in `out/sf7.pem`: SHA-1, an end
entity with code signing, and a fixed serial and fixed dates, so every build makes the same bytes. The kernel code
integrity check of Windows 7 SP1 refuses two kinds of certificate:

- certificates signed with SHA-256, which it cannot check;
- certificates with no extensions at all, even though user mode accepts them.

osslsigncode signatures made with this certificate load. This was tested with a driver that does nothing, signed four
ways:

- with a self-signed CA certificate (loads);
- with page hashes (loads);
- with a SHA-256 file digest (loads);
- with a certificate without extensions (refused with "Windows cannot verify the digital signature").

No key or pfx goes into the guest.

## Installing in a Windows 7 test copy

Run this only on an APFS clone, never on the original (`tools/check/images.sh` makes `w7base`; `SF` is the test folder):

    cp -c "$SF/keep/w7base.img" w7g.img && cp "$SF/keep/w7base.fd" w7g.fd
    HDA_MUTE=1 build/superfast -w -a -p 2 -m 4096 -n -g -f build/edk2-x86_64-code-cumpute.fd -v w7g.fd -d w7g.img -c build/driver.iso

`-g` adds the GPU device. Without it the driver fails with code 43.

One disc serves every Windows: `D:\setup.cmd` sees Windows 7 (`ver` 6.1) and hands over to `win7\setup7.cmd`, which
does what setup.cmd does for Windows 10 and 11, adapted to Windows 7. Without `/q` it asks for elevation (PowerShell
2.0's `Start-Process -Verb RunAs`) and confirmation and restarts at the end; `setup.cmd /q`, run elevated, asks
nothing and does not restart. It:

- copies the guest tools (`sftools.exe`) to Program Files and starts them at every sign-in (HKLM Run);
- turns on test-signing mode, trusts `sf.cer` as a root and as a publisher, and sets TdrDelay and TdrDdiDelay to 60 s;
- sets WebClient to start automatically, lifts its file-size limits, turns off proxy auto-detection and maps Z: to
  the Mac at sign-in;
- turns off pointer acceleration (this user, the sign-in screen and new users);
- turns Windows hibernation off and makes the sleep button do nothing (see below; Suspend in Essplode is an emulator
  snapshot and needs nothing from Windows);
- stages the package with `pnputil -i -a` and puts it on the device with `sfinst7.exe`.

Windows 7 ranks its own Standard VGA driver above a package without a Microsoft catalog, so `sfinst7.exe` forces the
install. The install is silent: the catalog is signed by the certificate setup adds to Root and TrustedPublisher, so
Windows takes it as an Authenticode catalog from a trusted publisher (the driver-signing policy itself still ends at
an untrusted root, 0x800b0109, as for any test certificate). `drv/mkcat7.py` writes the catalog the way makecat does:
version 1 (`1.3.6.1.4.1.311.12.1.2`; Windows 7 rejects version 2 with 0x8009310B), members tagged by their SHA-1 in
upper-case hex as NUL-terminated UTF-16 and sorted by tag, and the obsolete link `<<<Obsolete>>>` in the indirect
data. Unsorted or unterminated tags make Windows call the package tampered (0xE000024B) and ask. The results reach COM1 as `@@setup7` and
`@@sfinst7` lines and a last `installed` or `failed at STEP`. `drv/cd7.sh` still makes a Windows 7-only disc,
`build/driver7.iso`, whose `setup7.cmd` finds no guest tools beside it and skips them.

Checks:

- `wmic path win32_videocontroller get name,configmanagererrorcode` should print `0 Superfast Graphics`.
- `D:\d3d7.exe 5` draws the triangle and prints `@@d3d7` lines with the pixels read back.
- `d3d7.exe p` tries Direct3D 9Ex and the Direct3D 10.1 feature levels.

To see what DWM decides:

- `tests/win/kmt7.c` prints the D3DKMT answers that the compositor relies on.
- Set HKCU `Software\Microsoft\Windows\DWM` `Composition=1` and `CompositionPolicy=2`, and HKLM `UseMachineCheck=0`.
- Start an ETW session (`logman start t -p Microsoft-Windows-Dwm-Dwm 0xffffffffffffffff 5 -o c:\t.etl -ets`, plus
  `Microsoft-Windows-Dwm-Core`).
- Restart `uxsms`, stop the session, and read it with `tracerpt c:\t.etl -of CSV`. Look for the `Capabilities_*`
  events.

## Not done

- Windows hibernation (so setup7.cmd turns it off): Windows 7 comes back to a black screen and stops with 0x116
  (VIDEO_TDR_FAILURE), because the new emulator process has none of the GPU's state. Suspend in Essplode (an
  emulator snapshot, `suspend FILE` and `-r FILE`) works.
- ClearType gamma tables.
- Direct3D 10 levels 10_0 and 9_x.
