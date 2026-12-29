# Linux guests on Essplode

## Status

Ubuntu and Fedora Workstation, **amd64 (x86-64)** only, install unattended from the app's New Machine, guest tools included, and
are part of the release checks. Other desktops can be installed by hand through the Q35 firmware path, as below. Booting a
kernel directly (`-k`) is useful for CPU tests but bypasses the PCI devices.

| Feature | Implementation and limits |
| --- | --- |
| Boot and storage | edk2, AHCI disk and ATAPI ISO. Tests follow synthetic El Torito pointers through ATAPI. They do not execute firmware, GRUB or Linux. |
| Network | `-n` enables the 82574L and user-mode IPv4. DHCP offers 10.0.2.15/24 with gateway 10.0.2.2 and DNS 10.0.2.3. |
| Sound | `-a` enables Intel HDA playback. The codec advertises stereo 16-bit 48 kHz. `--mic` adds a microphone. |
| Display | Firmware GOP, then simpledrm or bochs-drm. One output. X11 and compatible wlroots compositors can follow the window. No Linux Metal driver. |
| Desktop tools | Absolute pointer, clipboard with text, pictures and files both ways, drag and drop both ways (files from the Mac land on the Desktop), clock correction, and the Mac's shared folder as "Mac" in the Files sidebar (mounted at `/mnt/Mac` with davfs2, writes reach the Mac about a second after a file closes; without davfs2 through GNOME's own WebDAV, so nothing needs installing). Accelerated 3D remains Windows-only. |

## Installing Ubuntu

The app's New Machine does all of this by itself. These are the steps by hand, from the command line. Keep this guest's disk and writable variables together, separate from other VMs.
For development runs, first stop other machines, as they compete for the Mac, and keep test audio muted (`HDA_MUTE=1`).

1. Have an Ubuntu Desktop **amd64** ISO with a UEFI boot entry, the edk2 x86_64 code file and
   room for a new sparse disk. The paths below use the Homebrew layout. Check the code file
   exists before starting. The vars template is optional — some installations (Homebrew's qemu
   today) ship the code without it: `tools/make-vars.sh` copies
   `/opt/homebrew/share/qemu/edk2-i386-vars.fd` when there is one, else makes a blank 540672-byte
   (528 KiB) store of `0xff` (erased flash, the size for this code image: 3,651,632 + 540,672 is the
   4 MiB flash) that edk2 formats its variable store in on first boot; the emulator also makes that
   store itself when its `-v` file is missing or empty, so passing an empty `vars.fd` works too.
   A blank store has no enrolled Secure Boot keys. Use the template or a blank store, never
   another machine's vars or an ARM template.
2. From the repo root on the Mac, set the ISO path and prepare the new machine once. The subshell
   stops if the directory already exists.

```sh
make
iso="/absolute/path/to/ubuntu-desktop-amd64.iso"
fw=/opt/homebrew/share/qemu
vm="$HOME/VMs/Ubuntu"
(
  set -eu
  test -r "$iso"
  test -r "$fw/edk2-x86_64-code.fd"
  mkdir -p "$HOME/VMs"
  mkdir "$vm"
  FIRMWARE="$fw" sh tools/make-vars.sh "$vm/vars.fd"
  mkfile -n 48g "$vm/disk.img"
  mkdir "$vm/share"
)
```

3. For a manual graphical installation, define this launcher in the same shell and start with the ISO.
   The window flag is for interactive use only. Omit it for headless operation. Firmware-mode stdin
   takes [control commands](CONTROL.md), and COM1 output goes to stdout. A stock Desktop ISO may
   show nothing on serial.

```sh
ubuntu_vm() {
  HDA_MUTE=1 SHARE="$vm/share" build/superfast -w -p 4 -m 8192 -n -a \
    -f "$fw/edk2-x86_64-code.fd" -v "$vm/vars.fd" -d "$vm/disk.img" "$@"
}
ubuntu_vm -c "$iso"
```

4. Choose the UEFI DVD entry in Boot Manager if needed, then **Try or Install Ubuntu**.
   In the installer select only the new 48 GiB virtual disk. For an offline install skip updates
   and optional third-party packages. At the remove-media prompt use Devices → Eject CD or
   `cd eject` on the control channel. After shutdown use `ubuntu_vm` with no ISO argument.
   Keep the same vars file so the firmware remembers the Ubuntu boot entry.
5. Sign in. Before the agent is installed, click for relative mouse control and release with
   Control–Option. For resize, choose an Xorg session if available. GNOME Wayland generally
   lacks the output-management interface that wlr-randr needs.

## Installing the Linux tools

Copy the **whole** `tools/linux` directory into the guest. For example, copy it into the dedicated
Mac share and open `dav://10.0.2.2/` in the guest file manager after DHCP, then copy it locally.
Alternatively, build a data CD on the Mac with
`hdiutil makehybrid -iso -joliet -o "$vm/tools.iso" tools/linux` and start the installed system
with `ubuntu_vm -c "$vm/tools.iso"`. Copy the files off the disc first.

The installer expects systemd, a C compiler and Linux userspace headers (Ubuntu's
`build-essential` and `linux-libc-dev`). Have the desired optional packages installed before
running it. It does not fetch packages.

| Guest packages | Purpose |
| --- | --- |
| `xclip`, `x11-xserver-utils`, `xcvt` | X11 clipboard, xrandr and cvt for new modes |
| `wl-clipboard`, `wlr-randr` | Native Wayland clipboard and resize where supported by the compositor |
| `davfs2` | Anonymous shared mount. No setuid mount helper or davfs2 group membership required. |

Run in the copied directory as the intended desktop user. Run the installer again after adding davfs2.

```sh
sudo sh ./install.sh "$USER"
systemctl status sfagent.service
journalctl -u sfagent.service -b
findmnt /mnt/Mac
```

The installer turns IBus off: GNOME Shell sends every key through `ibus-daemon` and drops keys when the reply comes
late, which in an emulated desktop without a GPU it often does (measured on Ubuntu 26.04: about half the keys right
after login and about 4% later, against 1 in 208 without IBus). Run it as `sudo KEEP_IBUS=1 sh ./install.sh "$USER"`
to keep IBus for Chinese, Japanese, Korean or other input methods (IBus also provides Ctrl+Shift+U and the emoji
picker; plain keyboard layouts work without it). Log out and back in after the installer runs. To turn it back on later:
`sudo dpkg-divert --rename --remove /usr/bin/ibus-daemon`, then log out and back in.

The service reserves **/dev/ttyS1** (COM2, 0x2f8, IRQ3). Keep kernel consoles and gettys on
ttyS0. The supervisor opens the serial port and uinput before the parser drops to the configured
non-root UID. It checks the emulated UTC RTC at startup and every minute, stepping the guest clock
only for errors over two seconds. The host backs this RTC with `time()` in `src/pc.c`.
The supervisor accepts only a fixed mount request from the unprivileged process.

- **Pointer and resize.** The agent polls once per second using type 10, payload `U` for uinput or
  `R` for resize alone. The host returns the requested `width height` in pixels, clamped and aligned
  by `q35_native`. With `U` and an empty type 8 offer, type 8 positions use 0–65535 on each axis,
  scaled against the actual scanout. The original Windows offer retains pixel units. Linux offers
  expire after six seconds without polls. The tablet emits ABS_X, ABS_Y and SYN_REPORT. Buttons
  and wheel use PS/2. If uinput fails, use relative mouse control. The host's `where` command
  cannot read a software cursor. The resize helper tries existing modes before custom modes.
  A fixed framebuffer or compositor can refuse a requested size.
- **Clipboard.** Type 1 is UTF-8 text up to 1 MiB. The agent samples every half second, suppresses
  echoes and skips binary data containing NUL. Its session environment comes from
  `systemctl --user show-environment` every ten seconds. If display variables are missing, run
  `systemctl --user import-environment DISPLAY XAUTHORITY WAYLAND_DISPLAY` from the guest desktop
  for the variables in use. Wayland access depends on compositor policy: GNOME refuses wl-copy and
  wl-paste from a program without a window, so on GNOME the agent uses xclip through GNOME's Xwayland
  (install `xclip`), which GNOME bridges to Wayland apps; other compositors use wl-copy. The host clipboard
  requires the window. Enable the tools only in a trusted guest.
- **Exact resize.** The display's register BAR starts with an EDID 1.4 block whose one detailed timing is the
  window's size (Linux's bochs driver rereads it on every probe; sizes over 4095 give no EDID). On a resize the agent
  asks its root supervisor to write a synthetic `change` uevent to each `/sys/class/drm/cardN/uevent`; a udev rule
  from install.sh (`71-superfast-display.rules`) turns its `SYNTH_ARG_HOTPLUG=1` into `HOTPLUG=1`, which mutter and
  Xorg treat as a monitor replug. sfresize-gnome then waits up to 2 s for the exact mode. Measured in Ubuntu: odd
  sizes such as 1000x700, 1912x1006 and 2400x1300 match exactly in 1–3 s, also right after a reboot.
- **Pointer latency.** On the Bochs display GNOME draws its pointer in software (no cursor plane): about 45 ms from
  a move to the screen, gnome-shell near 30% of a core while moving. With `VGPU=1` (src/vgpu.c, virtio-gpu 1af4:1050
  at 00:04.0, 2D only) mutter uses the cursor plane: measured median 12 ms, worst 21 ms over 32 moves, resize 0.5 s
  (Ubuntu 26.04, 2026-12-20). The firmware and boot splash still use Bochs; the tools' udev rule hides the Bochs card
  from mutter only when the virtio device is there.
- **Images.** The agent announces IMGSHARE (type 17, empty) with its hellos when it can put an image on the
  clipboard. The Mac then stages a copied image as `image.png` and `image.bmp` and sends `bXXXXXX\nimage.png`; the
  paste worker (image mode) fetches only the PNG into `~/.cache/superfast-paste/<ID>` and pipes it to
  `xclip -t image/png` (wl-copy `--type image/png` elsewhere), then answers DONE. Once a second the agent reads the
  clipboard's TARGETS; image/png with no text type is read whole (32 MiB cap) and sent as CLIPIMG (type 11, PNG),
  once per image, never the Mac's own cached image back (checked under the paste lock; a busy worker means wait).
  The Mac checks the PNG's IHDR by hand (16384 a side, 32 Mi pixels) before ImageIO and re-encodes it, so only pixels
  reach the pasteboard. COM2 carries about 400 KB/s, so a 3 MB image takes ~8 s and a screenshot (~300 KB) under 1 s;
  the host keeps the tools' leases alive while a long frame arrives.
- **Files to the Mac.** Once a second the agent looks at what the clipboard offers. Copied files (`x-special/gnome-copied-files`,
  else `text/uri-list`) are uploaded at once by a worker to the emulator's private WebDAV, `/_out/<ID>/`, and then offered to the
  Mac by name (type 13). A newer copy, on either side, stops an upload. A selection with a link, a device, or a name the Mac
  cannot hold is not sent. Tried with GNOME Files in Ubuntu; KDE has not been.
- **Files from the Mac.** A drop (type 2) or a Finder file copy (type 12) arrives as a staged batch. The agent
  fetches it from `http://10.0.2.2/_drop/<ID>/` (read-only WebDAV, served even with no shared folder; needs the
  network) with its own HTTP client, folders included. Drops go to the Desktop (`xdg-user-dir DESKTOP`, else
  Downloads, else home; a taken name gets " 2") with a notification. A file copy goes to
  `~/.cache/superfast-paste/<ID>` (only the newest is kept) and onto the clipboard as
  `x-special/gnome-copied-files` through xclip, or `text/uri-list` through wl-copy. The agent answers type 3 once
  the files are local, and never sends a file list back to the Mac as text.
- **Shared folder.** With `-n` and a valid `SHARE`, the host answers an empty type 4 request with
  `1`. The service asks systemd to mount `http://10.0.2.2/` at `/mnt/Mac` using davfs2.
  It retries every 30 seconds. Check `journalctl -u mnt-Mac.mount -b` on failure. The
  installer adds a mount-specific anonymous, lock-free section to `/etc/davfs2/davfs2.conf`
  when absent. The guest can change or delete files in the exported directory. Use a dedicated
  share and let cached writes finish before shutdown.

Tools installed before 2026-12-21 used /mnt/superfast; running install.sh again moves the share to /mnt/Mac.

To stop the integration, run `sudo systemctl disable --now sfagent.service` and, if mounted,
`sudo systemctl stop mnt-Mac.mount`.

## Device verification and remaining guest checks

`make test` includes `check_dev --linux` with NIC and HDA enabled using test backends,
`check_net`, `check_hda`, `check_audio`, `check_dav`, `check_guest` and `check_sfagent`.
The latter connects the real agent framing and handlers to `src/guest.c` with simulated desktop
helpers. The macOS tests exclude Linux device ioctls, clock setting and the systemd service.

| PCI function | Driver | What the host tests exercise |
| --- | --- | --- |
| 00:1f.2 8086:2922 | ahci | BAR5, disk DMA, ATAPI READ(10/12), 2048-byte sectors, media changes. Boot record at LBA 17 → EFI catalog → no-emulation image signature. |
| 00:03.0 8086:10d3 | e1000e | BAR0 128 KiB, BAR2 I/O, BAR3 MSI-X, EERD checksum 0xbaba, MDIC PHY 0141:0cbx, link, interrupts, descriptor rings and IPv4 traffic. |
| 00:1b.0 8086:293e | snd-hda-intel | 16 KiB BAR0, reset, CORB/RIRB, codec 1af4:0001, function group 1, DAC 2, line-out pin 3, power verbs and playback DMA. |
| 00:01.0 1234:1111 rev 2 | bochs-drm | 64 MiB BAR0, 4 KiB BAR2, DISPI ID 0xb0c5 at +0x500, memory in 64 KiB units at +0x514, 32-bpp enable, padded pitch and panning. +0x600 is Essplode magic, outside the valid QEXT size range. |
| HPET (HPET=1 only) | hpet | Off by default: with `HPET=1` the ACPI `HPET` table and register block at 0xFED00000 appear (100 MHz counter, three comparators, level/edge routing to GSIs 2/8/10 and suspend save/load); the PM timer remains the default clock. |

The host path is `src/main.c` → `q35_init` → reset vector. Firmware code is mapped below 4 GiB,
writable flash immediately below it. fw_cfg supplies e820 and ACPI tables. Port 0 is the disk,
port 1 the read-only ISO. The firmware must find the EFI boot image and load EFI/BOOT/BOOTX64.EFI.
The synthetic test stops at reading the image signature. No PCIe capability is exposed on the NIC.
The display has no dynamic EDID or DRM hotplug event. Confirm the actual driver choices in Ubuntu.

```sh
test -d /sys/firmware/efi && echo UEFI
lspci -nnk
lsblk
ip -4 addr
ip route
aplay -l
ls /sys/class/drm/
sudo dmesg | grep -Ei 'ahci|e1000e|snd.hda|bochs|simpledrm|ttyS1'
```

Check DHCP, DNS, playback with the host muted, a clean shutdown and disk-only reboot.
Test `size 1600 900`, `size 1000 700` and `size 1280 800` on the control channel. Verify
the desktop mode, edge clicks, bidirectional Unicode clipboard, clock after host sleep and
a read/write/rename round trip using disposable shared files. Check fallback after stopping
the agent. Record kernel version, compositor and driver names with the result.

### Direct kernel boot (`-k bzImage -r initrd -a "cmdline"`)

- Loads a 64-bit bzImage through the x86 boot protocol, builds minimal ACPI tables in low RAM (`_S5_`, FADT, MADT, XSDT),
  an e820 map for low RAM only, and starts one or more cores (`-p`) running bare PC code.
- The README and benchmarks use Alpine 3.25.1 `vmlinuz-virt` with an initramfs made from `alpine-minirootfs-3.25.1`
  (`tools/linux-image.sh`); `console=ttyS0` prints on COM1. This path does not call `q35_init()`, so there is no PCI
  bus, no AHCI, no NIC, no HDA, no Bochs VGA and no PS/2 controller/keyboard/mouse. Only the devices in `pc.c`
  (PIC/IO-APIC/LAPIC, PIT, RTC, COM1/COM2, ACPI PM/power button, Hyper-V clock MSRs if enabled), plus whatever a bare
  kernel does with legacy x86, are present. Memory without firmware is capped at 3072 MiB (`-m`).
- This path is good for fast regression tests of kernel + userland, timers, serial and CPU translation, not for any
  feature that needs the Q35 devices.

## 3D

The current Windows 3D stack is not the old 30-command SF3D prototype; it is the ring protocol in `drv/sfgpu.h`:

- PCI binding: the Windows WDDM driver (2.0.0.6) binds VGA 1234:1111 and uses its BAR2 registers 0x640–0x650 for
  3D plus the VGA MSI for completion/vsync. `SFR_RING_LO`/`SFR_RING_HI` point at `SfShared` (256 × 128-byte
  `SfEntry` ring entries); writing HI starts/stops. `SFR_DOORBELL` wakes the renderer, `SFR_FLIP` selects the
  allocation to show, `SFR_VERSION` must read 1.
- Ring entries are `SFE_SUBMIT` (physical address + size + fence), `SFE_PREEMPT`, `SFE_ALLOC`/`SFE_FREE`
  (`SfAlloc`: `SF_MAGIC 0x31464153`, kind TEXTURE/LINEAR, flags PRIMARY/SHARED/CPU/STD, D3D11 `SfDesc`, pitch, size)
  and `SFE_CONTEXT_END`.
- A submission is a guest-physical buffer holding `SfHead` (`magic=0x31464153`, context, refs, bytes), a table of
  `SfRef` (`id`, write, 64-bit address) and a word stream of `SF_OP(op, words)` commands: resource/view/blob/shader/
  layout/blend/depth/raster/sampler/query/destroy creation; update/copy/copy-all/resolve/mips/clear/counters;
  state bindings, viewport/scissor; draw/draw-indexed/draw-indirect/dispatch; queries, reset, rotate, stream-output;
  and D3D9-specific shadow state/SM3/fill/blit. Formats are D3D11/DXGI numeric enums (`sf_bytes`/`sf_layout`).
  Shaders are tokenized D3D10/11 DXBC SM4/SM5 token streams translated on the host by `src/sm4.c` to Metal Shading
  Language (and SM3 for the D3D9 path in `src/sm3.c`/`drv/sfum9.c`); signatures/layouts come from the DDI.
  LINEAR resources are CPU-visible through the aperture, mapped by `SFC_MAP` page frames; other allocations live in
  host-side segments. The renderer keeps per-context Metal encoders, validates/snapshots submissions, signals fences
  and preemption back through `SfShared`, raises the VGA MSI via `pc_msi`, and implements presentation by blitting
  the flipped allocation into the Bochs framebuffer (`show()` in `src/render.m`), which `window.m` then shows.
- Host-side facts that matter for a new guest: shader compilation is in-process (`newLibraryWithSource`) and can take
  seconds on first use (Windows gets `TdrDelay=60` from `setup.cmd`); the renderer is Metal-specific and currently
  D3D-semantic (D3D formats, D3D state, D3D token shaders), with Windows-tested validation and a single ring/context
  model. GPU protocol v2 experiments (compact constants, etc.) were not merged. The separate 5346:3344 device/`-g`
  path (`src/gpu.c`, `src/metal.m`, `docs/3d.md`) is a 30-command prototype with a tiny fixed Metal shader, not a
  general Linux graphics API.

### Linux options, honest effort

1. **Software rendering first (no host work).** With KMS/fbdev (simpledrm/bochs-drm), Mesa's `llvmpipe`/`softpipe`
   and `kms_swrast` give OpenGL/GLES/EGL and a compositor that works. It runs on the emulated CPU, which is roughly
   1.4× native on plain code, so 3D is slow but functional for simple desktop effects and demos. This is the right
   baseline and also proves the display/window path before investing in acceleration.
2. **Mesa Gallium driver talking our protocol.** Guest work: a Linux DRM/GEM/scheduler kernel driver for the VGA
   device (buffer objects in shmem/contiguous pages, command submission via the ring, fences/MSI IRQ, GEM PRIME/
   dma-buf, dumb buffers, KMS/cursor), plus a Mesa `sfgpu` Gallium `pipe_screen`/`pipe_context` that maps Gallium
   resources, transfers, samplers, render state, draws, clears, queries and presentation onto our `SFC_*` stream.
   Host/protocol work is the hard part:
   - Gallium produces NIR/TGSI, not DXBC. Either write a NIR/TGSI → SM4/SM5 token-stream backend matching what
     `src/sm4.c` and the renderer's signature model accept (large, subtle; SM4 coverage in `sm4.c` is driven by D3D
     tests and is not a complete compiler backend), or add a new shader format to the host protocol (for example
     SPIR-V) and translate it to MSL in `render.m` (a fresh SPIR-V decoder/validator to MSL is a multi-month project
     on its own; Metal Shader Converter licensing/redistribution is not established in `docs/3d.md`).
   - Resource formats/state semantics are D3D-shaped; GL needs its own format mapping, sRGB/typed views, clip/point/
     line rules, MSAA, texture layouts, buffer views/UAVs and potentially new protocol commands or a version 2.
     The renderer already has a lot of D3D11/D3D9 machinery, so much state maps, but every difference must be tested.
   - Synchronization/presentation: our ring is single-context, GPU work returns fences via shared memory; Linux
     needs per-context submission, dma-buf import/export, page flips and explicit fence handling. Cross-process
     sharing is the difference between "Mesa renders offscreen" and "a compositor shows an accelerated app".
   - Effort estimate (rough, to be re-scoped after a spike): 1–2 weeks for a kernel DRM/GEM skeleton + buffer
     create/map/submit spike that draws one triangle through a new or reused command; 6–12+ weeks for a usable
     Mesa Gallium GL/GLES stack on simple apps (kernel driver, Mesa plumbing, format/state mapping, shader path,
     presentation, fences, tests); 6–12+ months toward broad desktop/game compatibility and performance, especially
     if the shader path has to be written fresh or the protocol extended. This is the most promising route because
     it reuses the existing Metal renderer and the existing Windows-tested protocol concepts, but the shader
     boundary is the largest unknown **[?]**.
3. **Venus or virgl-style alternatives.** These give Linux standard guest drivers (Mesa's virtio-gpu virgl/venus)
   but require implementing a `virtio-gpu` PCI device in `q35.c` from the OASIS spec (control/cursor queues,
   feature negotiation, resource create/attach/transfer/flush, scanout/EDID/hotplug, blob resources for Venus),
   a separate display integration alongside the Bochs VGA, and a host renderer:
   - virgl: host must implement the virglrenderer command stream/resource protocol and a Gallium host driver on
     Metal. We cannot copy virglrenderer (GPL); writing it fresh from protocol docs plus a Metal Gallium driver is
     comparable to or larger than option 2, with no shortcut to Metal.
   - Venus: host must decode the Vulkan/Venus protocol and implement Vulkan on Metal. MoltenVK exists but is not in
     the tree, would be a new dependency, and still leaves the Venus protocol/serialization
     renderer (large; cannot copy virglrenderer's GPL code). Also needed: shared memory/blob resources and Vulkan
     synchronization. Expect many months to years for a fresh implementation; not pragmatic as a first step.
   - 2D-only virtio-gpu would simplify standard Linux KMS/hotplug/cursor versus writing our own DRM driver, but
     duplicates the existing display and does not deliver 3D; it could be considered only if standard-driver KMS
     support is valued over reusing 1234:1111.
4. **Exposing the old 30-command SF3D prototype to Linux** (`-g`, 5346:3344) is small in host terms but gives a
   nonstandard, fixed-shader command interface, not Mesa/GL/Vulkan; useful for a demo, not a desktop 3D feature.

Recommendation for 3D: ship llvmpipe/desktop software rendering first, then do a small protocol/kernel/DRM spike and
decide on the shader path (extend protocol with a neutral shader bytecode vs NIR→DXBC) before promising a Mesa
driver. Avoid starting with virgl/Venus under the fresh-code/no-copy rule unless a much larger budget is accepted.

## Hardware cursor via `VGPU=1`

Set `VGPU=1` in the environment to attach an optional 2D-only virtio-gpu PCI device (`1af4:1050`, slot `00:04.0`).
It is off by default; with `VGPU` unset, the PCI bus layout and Windows guests are completely unchanged.

- **What it gives:** Linux uses its in-kernel `virtio_gpu` DRM driver, exposing a hardware cursor plane so GNOME/mutter
  and other Wayland compositors no longer composite the pointer in software on the Bochs display. The host receives
  `UPDATE_CURSOR` and `MOVE_CURSOR` on `cursorq` and presents the cursor through `q35_pointer()`. It also reports the
  window size via `GET_DISPLAY_INFO`, `GET_EDID` (EDID 1.4 from `edid_make()`), and `VIRTIO_GPU_EVENT_DISPLAY` on window
  resize, with MSI-X (4 vectors) and INTx fallback.
- **Bochs display:** Remains present for OVMF firmware and boot splash. Running `tools/linux/install.sh` installs
  `/etc/udev/rules.d/72-superfast-vgpu.rules` so mutter ignores `bochs-drm` when the virtio-gpu device is present
  (`0000:00:04.0/virtio0`), letting GNOME use `virtio_gpu` with its hardware cursor. Older installs'
  `/etc/modprobe.d/superfast-display.conf` blacklist file is removed because blacklisting `bochs` can leave GNOME
  without a usable display path.
- **Limits:** 2D only (no virgl, no blob resources, no context init, no 3D acceleration), single scanout (`num_scanouts = 1`),
  and machine suspend/snapshot is refused while `VGPU=1`.
