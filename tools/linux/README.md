# Linux installer machines (`tools/linux/`)

`make-disk.sh` makes an Essplode machine for a Linux installer ISO you already have: a blank sparse
disk, a writable copy of the UEFI firmware variables, and a `machine.json` pointing Essplode's CD at
the ISO. It downloads nothing and never overwrites an existing machine. The installer then partitions
the blank disk itself (GPT, for UEFI).

This is the firmware/Q35 boot path (`-f`/`-v`/`-d`/`-c`, `src/q35.c`), **not** the direct kernel boot
(`-k bzImage -r initrd`, `src/main.c`), which has no PCI/AHCI/NIC/display devices. That direct path
is the proven one for the Alpine kernel benchmarks in the top-level `README.md`. The installer path
below was first run with a real ISO on 2026-12-19 (Ubuntu 26.04.1 desktop; see "First real ISO run"
below): the live desktop boots, and a full install has not been completed yet. What the firmware path
already provides, and where the gaps are, is recorded at the end of this file; the longer design notes
are in [`docs/LINUX.md`](../../docs/LINUX.md).

## Make a machine

```sh
sh tools/linux/make-disk.sh path/to/installer.iso
sh tools/linux/make-disk.sh --name debian12 --size 32g --cores 4 --memory 4096 path/to/debian.iso
NAME=arch SIZE=64g sh tools/linux/make-disk.sh ~/Downloads/archlinux-x86_64.iso
sh tools/linux/make-disk.sh --dir ~/VMs/my-linux ~/Downloads/ubuntu.iso   # folder is DIR itself
```

The ISO argument is required and must be an ordinary file of at least 2048 bytes (the same check
the emulator's CD opener makes, `cd_open` in `src/q35.c`). A warning is printed if the ISO 9660 primary
volume descriptor (`CD001` in sector 16) is missing, but the machine is still made. Two positional
arguments are also accepted: `NAME ISO`.

| Option | Environment | Default |
|---|---|---|
| `--name NAME` | `NAME` | ISO file name without its last extension, with anything outside `A-Za-z0-9._-` replaced by `-` (with `--dir`, the folder's name) |
| `--dir DIR` | — | `$CUM_PUTE_SUPPORT/Machines/NAME`, else `~/Library/Application Support/Cumpute/Machines/NAME` |
| `--size SIZE` | `SIZE` | `64g` (passed to `mkfile -n`, which makes a sparse file) |
| `--cores N` | `P` | `4` (1–8) |
| `--memory MB` | `M` | `4096` (2048–32768) |
| `--sound`, `--no-sound` | — | off (the Linux HDA driver is untested; see gaps) |
| `--network`, `--no-network` | — | on (installers usually want it for packages) |
| `-h`, `--help` | — | usage |

`CUM_PUTE_SUPPORT` is read exactly as the Essplode app reads it (`app/Models.swift`, `Paths`),
so a scripted run can use a scratch support folder instead of the real one. A leading `~` in
`--dir`, the ISO path and `CUM_PUTE_SUPPORT` is expanded.

The firmware variables file is made by the shared helper `tools/make-vars.sh` (the same one `windows.sh` and
`make dmg` use): it copies `$FIRMWARE/edk2-i386-vars.fd` if `FIRMWARE` is set (and it is there); otherwise the
first of `/opt/homebrew/share/qemu/edk2-i386-vars.fd`, `/Applications/Essplode.app/Contents/Resources/...`,
`~/Applications/Essplode.app/Contents/Resources/...` that exists — Essplode.app bundles the same pair when built
with `make dmg`, its vars bundled blank when no template was found. With no template anywhere (Homebrew's qemu
no longer ships `edk2-i386-vars.fd`) the helper makes a blank 540672-byte store of `0xff` — erased flash, the
size for the x86_64 code image — instead of failing, and the firmware formats its variable store in it on first
boot (a blank store carries no enrolled Secure Boot keys). The emulator does the same itself when its `-v` file is
missing or empty, so even a plain empty `vars.fd` works. The result is made writable.
If any of `disk.img`, `vars.fd` or `machine.json` already exists in the folder, the script stops
and changes nothing; on any later failure it removes only the files it just made.

## What it writes

In the machine folder, the same three names Essplode and `windows.sh` use:

| File | What |
|---|---|
| `disk.img` | `mkfile -n SIZE`: logical size `SIZE`, near-zero blocks used until the installer writes. Blank means no partition table; the installer creates one. |
| `vars.fd` | Writable copy of the firmware variables template, or a blank 540672-byte store the firmware formats on first boot when there is no template. UEFI boot entries and the installed system's fallback entry live here, so this file is part of the machine — back it up with the disk. |
| `machine.json` | Essplode settings, below. |

Example `machine.json` (values are the defaults, paths resolved):

```json
{
  "cd": "/Users/you/Downloads/ubuntu-24.04.1-desktop-amd64.iso",
  "cores": 4,
  "diskSize": "64g",
  "display": "1280x800",
  "hz": 60,
  "memory": 4096,
  "name": "ubuntu-24.04.1-desktop-amd64",
  "network": true,
  "os": "Linux",
  "sound": false
}
```

The keys are the ones `app/Models.swift` encodes. In particular `cd` is the **primary** CD:
Essplode passes it to the emulator as `-c` (`MachineStore.launchPlan`), so the firmware boots the
installer from it. (`cd2`, passed as the `CD2` environment variable and a third AHCI port, is for a
second disc you need *while* booting from the first, as Windows 11 setup does — not used here.)
`diskSize` is only consulted by Essplode if `disk.img` goes missing and it recreates one.
The `installing` flag the app sets for its unattended Windows flow is deliberately not set: nothing
clears the ISO for you after the first run (see below).

## First real ISO run (2026-12-19)

Ubuntu 26.04.1 desktop amd64 live ISO (`linux/ubuntu/ubuntu-26.04.1-desktop-amd64.iso`, not tracked),
UEFI with `edk2-x86_64-code.fd`, `-n -p 4 -m 8192`:

- Works: firmware, DVD boot, GOP graphics, PS/2 keyboard and mouse, e1000e network with internet.
  GRUB prints on COM1.
- The live desktop appeared 140 s after GRUB on main as of 2026-12-19, with 4 full JIT code-cache
  wipes in 142 s. An experimental build (partial eviction + relocatable user blocks, not merged)
  took 124 s with 0 wipes.
- The graphical installer ran to about two thirds and was then paused (suspended to a snapshot);
  the install has not been completed.
- Gaps seen: the control command `point` does nothing under Linux (no guest tools; a USB HID tablet
  behind `SF_TABLET=1` is in review). Relative mouse moves look about half as far as asked; the PS/2
  emulation is 1:1, and libinput acceleration is the likely cause (unconfirmed).

## Start it and install

In Essplode the machine appears in the list (“Linux”, named after the folder/ISO). Start it, wait
for the installer, and install onto the “Superfast disk” (`/dev/sda` on most Linux installers).
Two things to know:

- **After installing, remove the ISO before the next start.** While the machine is stopped, clear
  its CD image in Essplode's Settings (or edit `machine.json` by hand). Otherwise the firmware
  happily boots the installer/live image again — most distros' boot menus default to the live
  session, not the installed disk. (Ejecting the CD live from the Devices menu works for the
  running session but does not change `machine.json`.)
- Some ISOs stop at a “press any key to boot from CD” prompt — press a key in the window. If the
  firmware drops to a UEFI shell instead of booting the CD, run e.g. `FS0:\efi\boot\bootx64.efi`
  by hand (the `FSn:` number depends on what the firmware enumerated first).

From a terminal, the same machine that Essplode would start is:

```sh
build/superfast -n -w -s -p 4 -m 4096 \
  -f /opt/homebrew/share/qemu/edk2-x86_64-code.fd \
  -v "$DIR/vars.fd" -d "$DIR/disk.img" -c /path/to/installer.iso
```

(`-a` joins `-n` if `sound` is true; `make-disk.sh` prints the exact line it computed, when it can
find the matching firmware code file.) With firmware, the emulator reads control commands on stdin —
`shot`, `key`, `type`, `size`, `power`, `quit`, see [`docs/CONTROL.md`](../../docs/CONTROL.md) —
and COM1 goes to stdout, or to `serial.txt` when started by Essplode. Use `HDA_MUTE=1` for any
headless/test run so a test VM never plays through the Mac's speakers.

First-boot checks worth recording (`dmesg`, `lspci -nn`, `lsblk` in the guest): host bridge
`8086:29c0`, display `1234:1111`, SATA `8086:2922`, NIC `8086:10d3` (with `-n`), audio `8086:293e`
(with `-a`); `/dev/sr0` is the installer ISO; DHCP gives `10.0.2.15/24` via gateway `10.0.2.2`.
`docs/LINUX.md` has the fuller checklist.

## The firmware path: what `src/q35.c` already does

Checked against `src/q35.c`/`src/main.c` for this file. Nothing in the boot path is Windows-specific:
the same firmware-plus-CD machine that boots Windows Setup is what an EFI-bootable Linux ISO needs.

- **Firmware and its variables.** `q35_init` maps the firmware code file read-only at the top of the
  first 4 GiB and the variables file just below it (`vars_pa`), and emulates Intel flash commands
  over it (`flash`: program, 4 KiB erase, status) with writes persisted to `vars.fd`. So edk2 can
  store boot order and entries, and the installed system survives restarts — including the firmware
  pointing back at the disk after the ISO is removed.
- **The CD is a plain ATAPI device.** Port 1 is the `-c` CD (`port[1]`; a `CD2` disc would be
  port 2). `identify` answers PACKET DEVICE for it and `packet()` implements the SCSI commands
  firmware and kernels actually issue: INQUIRY (“Superfast DVD-ROM”), READ CAPACITY, READ TOC,
  READ(10)/READ DVD STRUCTURE, GET CONFIGURATION features, MODE SENSE pages, REQUEST SENSE,
  media-event polling and START STOP UNIT (including eject). The emulator itself does no ISO or
  El Torito parsing — edk2's boot manager reads the disc through these commands and loads the
  ISO's EFI boot image (`\EFI\BOOT\BOOTX64.EFI` on hybrid images). `tests/check_dev.c` exercises
  this packet path.
- **Machine firmware expects.** ACPI tables are handed to edk2 through fw_cfg's table loader
  (`acpi_build`: DSDT, FADT, MADT, MCFG, XSDT, RSDP; `_S5_` poweroff, ISA devices for PS/2, RTC,
  COM1/COM2), and RAM is described to the firmware by the `etc/e820` fw_cfg file — above 4 GiB when
  `-m` exceeds 2048 MiB (the split in `main.c`), so e.g. `-m 4096` gives the guest 2 GiB low +
  2 GiB high. The Bochs display (`1234:1111`, VBE dispi registers in BAR2 and I/O ports) is the
  display edk2's GOP driver draws the boot menus on, as it does for Windows Setup.
- **Devices an installer needs are there:** AHCI SATA disk on port 0 (`Superfast disk`, 48-bit
  DMA/PIO reads and writes, FLUSH CACHE actually fsyncs the image), PS/2 keyboard and mouse,
  RTC/PIT/APIC timers, COM1 serial console. Poweroff should follow `_S5_` (and the control
  channel's `power` presses the ACPI power button).

## Gaps

In roughly the order a first installer boot would meet them:

1. **One real ISO so far.** Ubuntu 26.04.1's live desktop boots (firmware, DVD, GOP, PS/2,
   e1000e; see "First real ISO run" above); a completed install and other distros are untested.
   Record distro, version and outcome for each new run (and a row in `docs/COMPAT.md`); items
   below marked untested are predictions from the device model, not results.
2. **The ISO must have an x86_64 UEFI boot entry.** BIOS-only images, 32-bit-EFI-only images, and
   images whose only EFI loader is a Secure Boot shim are out of scope for different reasons:
   the emulator has no legacy (CSM) boot path of its own (the `-k` direct-kernel path is separate),
   and the emulator does no signature checking of its own — whether a signed shim boots depends on whether the
   `vars.fd` has the keys enrolled and Secure Boot state (a copied template may; a blank store made by
   `tools/make-vars.sh` has none). An unsigned `bootx64.efi`
   (most live/install ISOs ship one alongside any shim) is the fallback.
3. **AHCI is the subset Windows uses.** No NCQ (`CAP.SNCQ` is 0; `PxSACT` writes are stored but
   nothing is queued — see `docs/device-findings.md`), and ATA commands outside the implemented
   list (DMA/PIO/48-bit, flush, IDENTIFY, PACKET, a few no-ops) are refused with an error FIS.
   Linux `ahci` should fall back to plain DMA, but that fallback is untested here, as is any
   installer that probes with NCQ first.
4. **The NIC is an 82574L without a PCIe capability block.** It is presented as conventional PCI
   with MSI/MSI-X (`src/q35.c: pci_init` for `NIC`, `src/net.c` semantics). Whether Linux's
   `e1000e` binds happily without a PCIe cap and NVM quirks is *the* network question; DHCP,
   gateway and DNS at `10.0.2.15`/`.2`/`.3` are the host side (IPv4 only, no port forwarding).
   On Ubuntu 26.04.1 (2026-12-19) `e1000e` bound and the live session reached the internet.
5. **Sound is off by default, and unproven on Linux.** `-a` adds the Intel HDA function, whose
   Linux driver (`snd-hda-intel`) has not been tried against this minimal codec; output only,
   no capture.
6. **Display is fixed-mode for a stock Linux.** edk2/GOP and then `efifb`/`simpledrm` (or possibly
   upstream `bochs-drm`) will show something, but the window-resize registers (`R_NATIVE`/
   `R_CHANGES` at BAR2 `0x60c`/`0x624`) are only read by our Windows driver: `q35_follows()` stays
   false for stock Linux, so the Mac window scales a fixed-resolution framebuffer instead of the
   guest reflowing, the pointer is relative PS/2 (click to capture), and there is no hardware
   cursor. See the options in `docs/LINUX.md`.
7. **No USB, tablet, TPM or HPET; RTC is BCD-only.** Keyboard/mouse are PS/2; an installer that
   waits for USB input works via PS/2 emulation, but anything wanting USB devices does not.
   The CMOS clock ignores binary-mode writes (`docs/device-findings.md`, `rtc-binary-mode`), and
   there is no HPET register block, so Linux timer calibration falls back to PIT/LAPIC/PM timer.
8. **Hyper-V enlightenments are on by default** (`HYPERV` unset; `pc_init` in `src/pc.c`).
   Linux may notice the Hyper-V signature and use its synthetic timers/clock. If guest time or
   boot timing looks wrong, retry with `HYPERV=0` before blaming the ISO.
9. **Suspend/hibernate is advertised but untested on Linux.** The DSDT carries an `_S4_` package
   and `etc/system-states` enables S4 (`src/q35.c`), while `src/pc.c` turns a sleep write with
   SLP_TYP 2 into an emulator stop. What a Linux suspend-to-disk or suspend-to-RAM does against
   that is unknown — shut an installer machine down instead of suspending it.
10. **No Linux guest tools.** Clipboard, shared folders (WebDAV at `10.0.2.2` with `SHARE=` and
   `-n`), drag-and-drop and the COM2 agent are implemented host-side for the Windows tools
   (`src/guest.c`, `tools/guest/sftools.c`); a Linux agent is future work in `docs/LINUX.md`, not
   part of an installer machine. Essplode's “Install Guest Tools” is Windows-only.

## Testing

`make test` runs `tests/check_linux.sh`: it builds a fake ISO (sparse, with a `CD001` descriptor)
and a fake firmware template in a temp folder, runs this script against a scratch
`CUM_PUTE_SUPPORT`, and checks the sparse size, the writable vars copy, the exact `machine.json`,
the refusal to overwrite, and that bad input (a missing ISO) creates nothing. With no template in
`FIRMWARE` it checks the blank 540672-byte vars store instead. `tests/check_vars.sh` covers
`tools/make-vars.sh` itself (template copy, blank store, empty file filled, non-empty file kept),
and `check_dev` covers the emulator making the store from a missing `-v` file.
It starts no VM. A real boot test needs a real ISO, a window to see the installer menus (or a
serial console), and belongs in the checklist in `docs/LINUX.md` — with `HDA_MUTE=1` headless
and never against `win/` or `win11/`.

`sh tools/linux/ubuntu-check.sh BINARY ISO [DISK]` runs a headless desktop boot check (`HDA_MUTE=1 -n -p 4 -m 8192`, no `-w`).
`VARS_TEMPLATE` is an optional override (copied to a writable vars file when set); when it is unset `tools/make-vars.sh` makes the vars file from `FIRMWARE` (a template copy when there is one, else a blank store), `FIRMWARE` overrides the firmware folder, `DISK` reuses an existing disk, else a fresh sparse 40g disk and fifo live in a temp folder; stderr goes to a log, and it refuses to start while another Windows runs.
It waits up to 300 s for GRUB on COM1 (a clear timeout message, and no desktop shots, if none appears), then takes `shot` every 15 s for up to 240 s (PASS on two consecutive shots, each under 50% dark and under 50% within 30 per channel of the Plymouth splash colour `#2C001E` and at least 2% near-white, differing from the GRUB-time shot; the dark/splash/white fractions are printed for each shot pair), prints the `jit: code cache full` count and elapsed seconds, quits via the fifo, and prints the `-s` `jit: translations`/`jit: translation churn` lines from the log.
