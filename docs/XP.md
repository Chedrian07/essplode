# Windows XP x64: feasibility test (2026-12-21, updated 2026-12-22)

It began as a test of whether 64-bit Windows XP can start at all. It installs and starts, with sound and network, and the app
offers it as an experiment. 32-bit XP is out of scope.

XP x64 cannot start from UEFI, so it needs a legacy BIOS. That is SeaBIOS (LGPL), used as a program of its own: it is not
in this repository, and anyone who ships the built files must ship its licence files and source next to them.

## Result

The XP Professional x64 SP2 disc starts through SeaBIOS. Its loader shows the blue "Windows Setup" text screen after
about 15 s, loads every driver ("Setup is loading files ..."), and says "Setup is starting Windows" after about 65 s.
The 64-bit kernel then reaches "Welcome to Setup" (2026-12-22, about 100 s after the start). The Recovery Console,
opened from there, takes the keyboard, reads the CD, and partitions and quick-formats an 8 GB disk as NTFS.

Setup itself then partitions the disk, quick-formats it, copies its files and restarts from the disk into graphical
setup (640x480, 16 colours), all without a stop. It detects devices, takes the keyboard and the mouse, and goes on to the
product key page, about 5 minutes after the start. This disc wants a volume licence key, typed by the person who owns it.
After that page setup needs about 3 minutes more, restarts, and signs in to the desktop.

A system installed on one core finds the others when it starts with more, and uses them after a restart (tried with 4 cores and 4 GB).

Tried on the installed system (1 GB of memory, one core): keyboard, mouse, Device Manager, restart and power off from
inside XP, and a cold start to the desktop in under 40 s. The display has 32-bit
colour at 1280x800, and up to 1920x1080 in Display Properties; XP keeps the choice across restarts. A dragged window follows
the mouse about 100 times a second.

Sound (`-a`) and network (`-n`) install by themselves with the disc's own drivers, also on a system installed without them:

- **Network:** address, names, ping and a page in Internet Explorer 6. 100 MB from the Mac's shared folder took 1.5 s and
  100 MB back took 14.7 s, with the same MD5. Why sending is so much slower was not looked into.
- **Sound:** a recording of XP's startup sound matches the file on the disc (correlation 1.000), except that XP's mixer
  plays 22.05 kHz files 0.7% fast: it takes 222 samples for each 10 ms, not 220.5. With the transfer above starting
  at the same moment there was one gap of 5 ms. There is playback only, no microphone.

The guest tools (`sftools.exe` on the tools disc, the same program as for newer Windows) run by themselves; `setup.cmd` was
not tried on XP. Tried by hand, with the network on (`-n`):

- **Clipboard:** text both ways, and files both ways. XP has no clipboard notification, so the tools look every 0.3 s. Pictures were not tried.
- **Files:** dropped on the window they land on the desktop, and icons can be dragged out of the window to the Mac.
- **Shared folder:** drive Z:, with reading, writing, making folders and renaming. XP creates nothing in the root of a web
  drive, so the tools use `/_mac`, a second name for that root (`src/dav.c`).
- **Pointer:** follows the Mac's without capturing it. It needs our display driver (below), or XP's own pointer trails behind the Mac's.
- **Window size:** needs the guest tools running (`q35_follows` in `src/q35.c`). With our display driver (below) the screen takes exactly the window's size. XP's own driver has a
  fixed list, and the tools take the largest that fits.

What does not work:

- **Display:** no 3D.
- **Game controllers:** not available. `-b` machines were not tried with a USB controller, and XP is not known to include an Xbox 360 driver.
- **"Display Settings" balloon:** XP says at sign-in that the resolution and colours are very low, at 1680x1050 in 32-bit
  colour. Cause not known.

## In the app

New Machine offers "Windows XP x64" and recognizes the disc by its name (`CRMPX...`). Setup is by hand: it asks for the product
key and the time zone. The machine starts with 2 cores and 4 GB, `-b` and `-f` from `build/seabios`, no `vars.fd`, and the disc in the
drive; the empty disk makes the BIOS go on to the CD, and later the disk comes first. Extra disks, more CD drives, USB and
suspend are off, as `-b` machines have none of them. `app/build.sh` puts SeaBIOS in `Contents/Resources/seabios` only together with its
licence files and source, which `tools/seabios/build.sh` leaves next to it.

## The display driver

`drv/xp/sfxp.c` is a small XPDM miniport for our display; Windows' own `framebuf.dll` does the drawing. `sh drv/xp/build.sh` makes it with
Homebrew's `mingw-w64`, and `drv/cd.sh` puts it in the tools disc's `xp` folder. `setupxp.exe` installs it, or a newer one over it, and
puts the disc's guest tools in place of running ones: XP warns once that the driver has no signature and wants a restart. Without it XP's own VESA driver goes on working.

The first mode it lists is the size the Mac's window asks for (`R_NATIVE`), and `sftools.exe` switches to it. XP can answer
a program's first question from the list it made before the window changed, so the tools ask again. Tried from 1112x776 to 4096x2304,
in 32, 16 and 8 bits per pixel, over a restart and power off. The device ignores palette writes through its memory
window, so the driver uses ports 0x3c8 and 0x3c9. It refuses hibernation (XP says so and carries on), since a `-b`
machine has not been tried waking up; the firmware offers no standby. Not tried: XP's stop screen with this driver.

It also offers a pointer that the Mac draws (the registers `R_CURX` to `R_CUROFF`, with the picture in the last 16 KB of the display's
memory). Without one XP draws its pointer into the picture, a moment behind the Mac's. `framebuf.dll` passes on black and white
pointers alone, and XP itself draws one with a shadow, so `sftools.exe` turns the pointer's shadow off for the session. A coloured
pointer is still drawn by XP. Tried with seven of XP's pointers, which match the guest tools' pictures exactly, a coloured one,
three colour depths and a change of size.

## Try it

    sh tools/seabios/build.sh SEABIOS-SOURCE build/seabios     # tested with rel-1.17.0
    SF_BOOT=cd build/superfast -m 1024 -b build/seabios/vgabios.bin -f build/seabios/seabios.bin -a -n -d disk.img -c xp.iso

`-b` turns the legacy mode on. Without it nothing below is active, apart from 32-bit paging and the FXSAVE fix.
`build.sh` needs Homebrew's `mingw-w64`, `llvm` and `lld`. They have no i386 ELF compiler, so small wrappers
turn mingw's assembly into ELF and adapt SeaBIOS's linker scripts to lld.
`Q35_LOG=1 FW_LOG=1` prints SeaBIOS's log.

## What was already there

16-bit real mode, 32-bit protected mode with segments, the switch to long mode and interrupts through the real-mode
vector table all worked unchanged, in the interpreter. A20 is always on. SeaBIOS's own drivers read the disc.

## What was missing, and is now there

| Missing | Seen as | Now |
|---|---|---|
| The BIOS below 1 MiB, and its display ROM | needed by design | `bios_shadow` and the fw_cfg file `pci1234,1111.rom` in `src/q35.c` |
| fw_cfg items from 0x8000 on (x86 only) read as item 0 | SeaBIOS added thousands of empty ACPI tables and never finished | they read as zero |
| VGA text mode and planes | "the display is off" | `src/vgatext.h` |
| The VGA window at 0xa0000 for translated code | leftover font data in place of the stop screen: the window was ordinary memory | unmapped with `-b`, so writes reach the planes |
| An IDE controller: the disc has no AHCI driver | `STOP 0x7B`, status 0xC0000034, looking for `\ArcName\multi(0)disk(0)cdrom(224)` | `src/ide.h`: a PIIX4 (8086:7111) with PIO and DMA, in place of AHCI with `-b`; one disk and one CD |
| FXSAVE leaving the last 96 bytes of its area alone | `STOP 0xC4 (0x91)`: XP keeps its kernel stack's limits there, and we wrote zeros | fixed for every guest, tested by `check_jit` |
| Full colour and more than 640x480 | XP offered 640x480 with 16 colours only | the VBE version register can be written, as the VGA BIOS probes it; the option ROM is named after its PCI card (`pci1234,1111.rom`), else it reports the framebuffer at 0xe0000000 and XP drops every mode; depths 4 to 24 are shown (`vbe_draw` in `src/vgatext.h`); the EDID lists sizes up to 1920x1200. Tested by `check_dev` |
| A network card the disc knows | "Ethernet Controller", no driver | with `-b` the card is an 82540EM (8086:100E), with its EEPROM read bit by bit through EECD (`e1000()` in `src/net.c`), tested by `check_net` |
| Sound the disc knows | "Audio Device on High Definition Audio Bus", no driver | with `-b` the codec is laid out as an AD1983 (`verb_xp` in `src/hda.c`), tested by `check_hda`. `hdaudio.sys` knows a few codecs by ID. The DDK codec its INF lists is not in the driver, and the headphone pin needs a volume of its own, or the driver starts and offers no device |
| The clock chip in local time | XP's clock showed UTC | `pc_rtc_local` in `src/pc.c`, on with `-b`, tested by `check_dev`. XP's own time zone must be the Mac's as well, or its internet time sync puts the clock off |
| A battery that is not asked too early | "Low Battery", then "Critical Battery", with the Mac on mains power at 100% | XP's `compbatt.sys` takes a status for current while it is less than 4 s old, and one never read counts as read when the kernel started. We start XP faster than that, so it went by zeros: no charge, no mains. The first `_BIF` now sleeps 4.1 s (`src/acpi.c`), tested by `check_aml`. The start takes no longer |
| ACPI's 32-bit table list (RSDT) | "Enable the local advanced programmable interrupt controller (APIC)" | `acpi_rsdt` in `src/acpi.c` |
| The BIOS's memory map (E820) for more than 2 GB | 2 GB of 4 GB seen. mingw aligns 64-bit members to 8 bytes, which made SeaBIOS's entries 24 bytes long, so it refused XP's 20 | `-mno-align-double` in `tools/seabios/i386-elf-gcc`: XP sees 4 GB |
| 32-bit paging | read in the source; XP's loader uses it | `walk32` in `src/mmu.c`, tested by `check_paging32` |

## What blocks now

Nothing blocks the installation or everyday use of the system.

## The full job, in order

1. Unattended setup, with the Mac's time zone, and the checks every system gets.
2. Suspend: the VGA planes and the IDE channels are not in snapshots yet, so `-b` machines refuse it.
3. `setup.cmd` for the guest tools and the display driver.
4. 3D: a display driver of our own in place of `framebuf.dll`, a separate design (XPDM) and not a build of ours.
