# Suspend and resume

Essplode has two different suspend paths, and they should not be confused:

- **Emulator suspend** (`src/suspend.c`, `src/snap.c`) freezes the machine, writes the whole
  emulated machine to a snapshot file and exits with status 5. A new process restores it with
  `-r FILE` and continues in the guest without rebooting. This is described below.
- **Guest sleep / ACPI S4** is Windows' own hibernation: the `sleep` control command presses the
  ACPI sleep button (with Guest Tools configured, Windows hibernates), Windows writes its memory
  to its own hiberfile on the disk, and the emulator exits with status 4. The next normal start of
  that disk resumes Windows from its hiberfile. No snapshot file or `-r` is involved. Essplode's Suspend action
  uses emulator checkpoints in `MACHINE/suspend.sfs` and tracks exit status 5.

See [CONTROL.md](CONTROL.md) for the FIFO commands and `suspend FILE` syntax.

## How emulator suspend works

### Trigger, checks and freeze

`machine_suspend(path)` is called from the control command `suspend FILE` or from the window's
Suspend item (`machine_suspend(NULL)`, which uses the disk path with `.suspend` appended). It first
refuses if suspend is not available yet or another request is running (`suspend: machine busy`),
then checks the destination and pauses the COM2 guest channel (`guest_pause_tx(1)`, waiting up to
5 seconds for a frame in flight to finish). It then freezes the virtual CPUs:

- `pc_freeze()` sets the `freezing` flag and wakes every core. Cores leave translated and
  interpreted execution only at a safe `pc_run()` boundary, after JIT exit, fault handling and
  lazy flag conversion, and park on `freeze_mu`/`thaw`. The caller retries kicks for up to about
  10 seconds until all `ncpu` cores are parked. Failure calls `pc_thaw()` and reports
  `suspend: CPUs did not stop`.
- With every vCPU parked, no guest instruction or MMIO exit can start new device work.

The destination check is deliberately narrow. It refuses a non-regular file, the disk, the
firmware variables, the firmware image, either CD path (matching device and inode), or any
existing file that is not a readable snapshot (`snap_open` must parse it). A nonexistent path, or
an existing snapshot file, is allowed; save uses a temporary file and rename, so a failed save
does not replace the old snapshot.

### Quieting devices and draining the renderer

`quiet(1)` stops every host-side device thread before state is captured, in this order:

1. `window_pause_display(1)` holds the display lock so the Mac window cannot read a torn frame.
2. `render_drain()` calls `render_idle()`: with the CPUs stopped no new commands arrive, so every
   queued renderer command finishes, including its writes back into guest memory and its fence
   publication. This must happen before RAM is read, otherwise the snapshot would contain a
   half-applied command buffer.
3. `pc_lock()` excludes the network and HDA DMA threads and makes AHCI access synchronous for the
   save.
4. `hda_pause_output(1)` locks the audio output path (`hda_render` then outputs silence instead of
   consuming the ring); `q35_pause(1)` holds the keyboard and tick locks; `pc_serial_pause(1)`
   locks both UART mutexes; `render_pause(1)` waits for an in-progress encode and for the ordered
   serial/write/fence work to finish.
5. `gpu_drain()` polls the three SF3D job slots until they are all unused (`gpu_wait` does the
   same for the suspend hook itself).

The freeze instant is recorded as both `snap_clock = host_ns()` and
`pm_ticks = mach_absolute_time()`. For firmware machines `q35_flush()` does an `F_FULLFSYNC`
(or `fsync` fallback) of the disk image and firmware variables before any state is saved. The save
then writes `describe()` (the machine identity and compatibility fields), the CPU/RAM/device
records and the final `complete` marker. `snap_close` flushes the snapshot itself with
`F_FULLFSYNC`/`fsync`, closes it and renames the `.part.XXXXXX` file into place. Only then does the
process print `suspended to PATH` and call `exit(5)`.

On any failure before that point (bad path, flush error, allocation or write error, failed
`describe`, bad `snap_close`) the process prints `suspend failed: PATH (check path, disk and free
space)`, calls `quiet(0)`, `pc_thaw()` and `guest_pause_tx(0)`, and the running machine continues.
A failure after `snap_create` marks the file bad with `snap_fail()` so `snap_close` unlinks the
temporary file and does not publish it.

## Snapshot file format

`src/snap.c` defines format `SFSNAP1`

- 8-byte header: `SFSNAP1\n`.
- Then records, back to back, until end of file:
  - a NUL-terminated tag, at most 63 bytes (`char tag[64]`);
  - a little-endian `u64` payload length;
  - exactly that many payload bytes.

There is no separate index or footer in the file; `snap_open()` reads the whole record index and
validates every tag terminator, length and file bound before any device sees data. A truncated or
malformed file is refused whole (`snap_open` returns NULL). Duplicate tags are resolved to the
first record found. `snap_get()` requires an exact payload size and leaves the destination
untouched on mismatch; `snap_size()` returns 0 when absent and `snap_read()` reads a slice of a
large record (used for RAM and renderer blobs). `snap_list()` visits every indexed record
in file order, including duplicates. Run `build/snapinfo FILE` after `make build/snapinfo`
to list tags, byte totals by prefix and machine details.

Save writes sequentially to `PATH.part.XXXXXX`, then `F_FULLFSYNC`/`fsync`, close and atomic
rename. Load never writes the snapshot.

### Common records

| Tag | Payload and purpose |
|---|---|
| `machine` | Fixed `Machine` struct: format version (1), low/high RAM sizes, core count, machine `config` bits (firmware vs Linux, audio, network, GPU, Hyper-V), device-support bitmask, real paths of disk and firmware variables, disk size, inode and modification time (`st_mtim` seconds + nanoseconds), freeze instant `frozen` (`host_ns`), host tick base `pm_ticks` (`mach_absolute_time`), and the Hyper-V partition state. |
| `ram.low.bitmap` | One bit per 4 KiB page of low RAM (pages above 0). A set bit means the page is nonzero and follows in a payload record. |
| `ram.high.bitmap` | Same for RAM above 4 GiB, only when `hi_size` is nonzero. |
| `ram.0.N`, `ram.1.N`, `ramz.0.N`, `ramz.1.N` | Sparse RAM payloads. `N` is the first page index divided by 4096, so each record covers at most 4096 pages (16 MiB). Up to eight workers pack chunks, which are written in order. A `ramz` payload contains an eight-byte original length and an LZ4 stream. The writer keeps raw `ram` records when compression would not save space. Only nonzero pages are concatenated; the record is omitted when the chunk has none. On load, pages whose bitmap bit is clear are zeroed even if a normal boot populated them. |
| `cpu.0` ... `cpu.N-1` | One `Arch` record per vCPU: general and segment registers, RIP/RFLAGS/CPL/mode, FS/GS/KGS bases, CR0/CR2/CR3/CR4/CR8, EFER, DR, STAR/LSTAR/CSTAR/SFMASK, syscall mode/selectors, PAT, APIC base, SYSENTER, MTRR, LDT/TR/GDT/IDT, x87/SSE state (MXCSR, ST, FCW/FSW/FTW, FIP/FDP), PM timer offset, interrupt wait state, shadow/halted state, TSC adjustment, and `VpState` (local APIC and SynIC state). Engine addresses, translation caches, host pointers and temporary exit state are deliberately excluded. |
| `test.mmio` | 4096 bytes of the bare Mach-O test device's MMIO page. |
| `ram.fb` | Optional display memory in the PCI hole (`cpu->ram + fb_pa`, `fb_size` bytes), written after the q35 device hook and restored only when the saved size matches. |
| `complete` | Final `u32` equal to 1. Load requires this marker; a clean cut that loses it is refused. |

### Device records and tags

Device save/load is called through the weak hooks `pc`, `q35`, `hda`, `net`, `guest`, `gpu` and
`render` in `suspend.c`, and only for devices the machine was started with:

| Hook | Present when | Tags |
|---|---|---|
| `pc` | Always | `pc.pic` (two PICs, h7/h8 layout), `pc.pic2` (optional rotation low/ar/poll; absent means low=7, ar=0, poll=0), `pc.ioapic` (selector, levels, 24 redirection entries, h7/h8 layout), `pc.ioapic.id` (optional ID; absent means 0), `pc.apic` (all local APICs plus save time), `pc.pit` (three channels, port 0x61, save time/tick base), `pc.rtc` (128 bytes CMOS, index, register C, alarm/periodic bases and save time), `pc.pm` (PM1 status/enable/control and PM timer reading), `pc.uart` (COM1/COM2 registers, FIFOs, ring indices, line state), `pc.hv` (Hyper-V partition boot/OS/call/TSC/SynIC and save time). |
| `q35` | Always in the full binary (state is only initialized on firmware machines) | `q35.pci` (config space, BARs, IRQ state), `q35.flash` (firmware variables size/mode), `q35.vars` (variables contents), `q35.fwcfg` (fw_cfg selector/offset/DMA), `q35.fwfiles` (fw_cfg files), `q35.ahci` (controller and three ports, CD-R sense/attention, sizes), `q35.cd1`, `q35.cd2` (NUL-terminated CD paths), `q35.vga` (VBE and VGA MMIO), `q35.disp` (display timings/size/follow state/tick), `q35.ps2` (keyboard/mouse queues and state). |
| `hda` | `-a` audio | `hda.regs` (register file), `hda.codec` (format/amp/pin/tag/power), `hda.stream` (two DMA streams), `hda.ring` (queued audio blocks), `hda.state` (WALCLK elapsed, ticks, done/generation/head/tail, responses/status counters). |
| `net` | `-n` network | `net.regs` (82574 registers/Table/IRQ state), `net.nvm` (NVM words), `net.phy` (PHY and page registers), `net.tx` (two TX descriptors), `net.irqtime` (relative interrupt deadlines), `net.link` (network cable link state; absent in old files means up), `net.rst` (established/retrying guest TCP flows for RST on resume). |
| `guest` | Always | No records: `guest_save` is a no-op and `guest_load` calls `guest_reset()`. The COM2 guest channel (clipboard/drop/share protocol) is host-thread state, not saved; `guest_pause_tx` ensures no frame is in flight. |
| `gpu` | `-g` GPU device | `gpu.regs` (PCI/MMIO registers, ring head/status/error/pending/enable/base/generation). |
| `render` | Firmware machines (the Windows display driver's renderer) | `gpu.render` (renderer globals: fence/ring/screen/flip/IRQ/objects summary), `gpu.ctx.list` and `gpu.ctx.<num>` with `.handles`, `.imports`, `.queries`, `.stats`, `.blob`, `gpu.alloc.list` and `gpu.alloc.<id>`, `gpu.res.<id>` (resource, view, state/query, shader or D3D9 shader, with texture/buffer data), `gpu.vis` (32 KiB hidden counter/query store), and `gpu.gart` (CPU-visible GART). Metal objects, pipelines and host pointers are not saved; load recreates them from these records. |

Most device hooks follow the same tolerance rule: `snap_get` returning 0 because a record is absent
or has a different fixed size leaves that part of the device as reset left it, so older files can
still load. Required top-level records (`machine`, RAM bitmaps/payloads, every `cpu.<i>`,
`test.mmio`, and `complete`) are all checked and fail the restore if absent or malformed. The
renderer loader also clamps or rejects hostile counts, lengths, indices and offsets, but the file
is still trusted input (see Limits).

## Clock rebasing (`snap_clock`)

All guest-visible clocks use one shared shift for a save/load pair. `snap_clock` (an
`unsigned long long` in `snap.c`, declared in `snap.h`) is:

- the freeze instant (`host_ns()`) while saving, after CPUs and device threads are quiet; and
- the restore instant (`host_ns()`) while loading, before devices are put back.

Device save functions that have deadlines store `snap_clock` (or an elapsed value derived from
it) in their record. On load each shifts its deadlines, epochs or phase by
`load snap_clock - saved snap_clock`:

- `pc_load`: local APIC `start` and `due` deadlines, PIT channel bases/next edges, port 0x61 tick
  base, CMOS periodic phase (`rtc_t0`/`rtc_next`), Hyper-V reference-clock `boot`. The PM timer
  continues through `CPU.pm_offset`; the local APIC/Hyper-V state is set with `pc_vp_set` before
  device loaders run so restored MSRs are visible before IRQs are reasserted. The restored CR8 is
  kept; `pc_load` does not overwrite it from the APIC TPR latch because `MOV CR8` bypasses that
  latch.
- `net_load`: `next_irq[]` deadlines become `now + remaining`.
- `hda_load`: `start = snap_clock - saved_wal`, so WALCLK continues without jumping by the gap.
- `gpu_load`/`render_load`: state is put back, timers and fences are reconstructed relative to
  the restored machine.
- `suspend_init` itself adjusts every CPU's TSC and PM timer:
  `elapsed = resumed - saved.frozen`, `ticks = resumed_ticks - saved.pm_ticks`, then
  `cpu->tscadj -= elapsed` and `cpu->pm_offset -= ticks`. Thus the guest sees only the time spent
  in the suspend/restore process, not hours of wall time while the file sat on disk.
- If a test build has no `pc_load` hook (weak symbol), `suspend_init` calls `pc_vp_rebase(elapsed)`
  as a fallback for APIC/Hyper-V timers. In the full build `pc_load` rebases those itself with
  `snap_clock`.

The RTC's time-of-day registers are the deliberate exception: they read the Mac wall clock
directly (`time()`), so time-of-day advances while suspended; only the CMOS RAM and periodic
interrupt phase are saved/rebased. The guest's monotonic clocks (TSC, PM timer, PIT, APIC timers,
Hyper-V reference clock) continue from the freeze instant. After a successful restore,
the first empty type 8 Guest Tools hello triggers a type 5 host UTC update. The host
also refreshes UTC every ten minutes.

## Restoring with `-r`

Start a new `build/superfast` process with the same startup arguments as the suspended run plus
`-r FILE` (for example `build/superfast -p 4 -m 8192 -a -n -f ... -v ... -d ... -c ... -r
session.snap`; for a bare Mach-O image the positional image argument is still required). Keep the
disk, firmware variables, firmware, CD images and machine options unchanged. For Linux `-k`,
`-r` has the historical meaning of an initrd; `main.c` disambiguates by checking whether the
first 8 bytes are `SFSNAP1\n`.

`suspend_init(config, linux_guest, test_device, restore)` runs after the process has initialized
its machines and before the vCPUs start executing. With a restore path it:

1. Pauses the COM2 guest channel and calls `quiet(1)` so no host device thread can touch state
   while it is replaced.
2. Records `resumed = snap_clock = host_ns()` and `resumed_ticks = mach_absolute_time()`.
3. Opens and indexes the snapshot (`snap_open`), calls `describe()` on the current machine, reads
   the `machine` record and checks `compatible()`. On refusal it prints
   `resume refused: <reason> differs`, then `cannot restore machine from PATH`, and exits 1.
4. Calls `transfer(s, &saved, 1)` to restore RAM, CPU `Arch`/`VpState` records, `test.mmio`,
   device hooks in dependency order (`pc`, `q35`, `hda`, `net`, `guest`, `gpu`, `render`), then
   `ram.fb`, and finally requires `complete == 1`. It closes the file and checks `snap_close`.
5. Applies the TSC/PM clock shift described above, releases the locks (`quiet(0)`,
   `guest_pause_tx(0)`), kicks the cores (`pc_kick`) and marks suspend available again. `main.c`
   also calls `mmu_reset` for every restored core so no stale host translation survives; the JIT
   cache is cold and code is retranslated as the guest runs.

### Restore refusals

`compatible()` compares the saved `Machine` against the current one and refuses a resume if any of
these differ:

- Format version.
- Low or high RAM size (`RAM size`).
- CPU count (`CPU count`).
- Disk real path, size, device/inode identity, or modification time including nanoseconds (disk
  path, size, identity or modification time). Copying a disk to another path, replacing it with a
  different inode, resizing it, or modifying its mtime between suspend and resume all refuse.
- Firmware variables real path.
- Machine configuration bits (firmware vs Linux boot, audio, network, GPU, Hyper-V) and the
  device-support bitmask (which suspend hooks were linked/present when saved).

Firmware loaders have their own defensive checks as a second line: `q35_load` warns and leaves
flash/AHCI state alone if the variables or disk size differ from the saved values, and
`ahci_load` reopens the saved CD paths if they still exist (a missing CD logs an error and leaves
the drive empty). The disk itself is not stored in the snapshot.

## How to test

### Fast headless checks (`make test`)

`make test` builds and runs the suspend checks without starting a window:

- `build/check_snap` (`tests/check_snap.c`): header/record round trip, exact-size and missing-record
  behavior, listing, partial reads and hostile files, repeated under AddressSanitizer.
  `tests/check_snapinfo.sh` checks the record listing and machine details.
- `build/check_memory` checks raw compatibility and parallel RAM round trips.
- `tests/check_resume.py`: builds/uses `build/resume.x86` and exercises a real JIT checkpoint
  across two separate Hypervisor.framework VMs. It checks:
  - a 4-core guest prints `running` then a deterministic hash; a second process suspends it with
    `suspend PATH`, exits 5, produces a snapshot smaller than 4 MiB, and a 1-core `-r` attempt is
    refused with `CPU count`;
  - after a 25-second host sleep (longer than the guest's 20-second timeout but invisible to
    RDTSC), restoring with the original `-p 4 -r PATH` produces the exact original output;
  - a disposable 16 KiB firmware ROM with a 2049 MiB disk/vars machine exercises `-i` interpreter
    firmware init, sparse high RAM (`ram.high.bitmap`), refusal to overwrite the disk path or
    write to a missing directory (disk unchanged), restore refusals `RAM size` and `disk path`,
    injection of a page above 4 GiB and re-save from the restored VM, and refusal of a file with
    the final `complete` marker removed (`cannot restore`).
- Device round-trip tests in `tests/check_dev.c` (PC/PIC/IOAPIC/PIT/RTC/UART/PM/Hyper-V plus
  q35 PCI/AHCI/VBE/display/PS2/flash/fw_cfg over a simulated 10 s gap, including disk-size refusal),
  `tests/check_hda.c`, `tests/check_audio.c`, `tests/check_net.c` and the renderer round-trip and
  hostile-record tests in `tests/check_fmt.m` (run by `make test` when Metal is available;
  `MTL_DEBUG_LAYER=1` for Apple's validation layer).

Run the Python test directly after `make build/superfast build/resume.x86` with
`python3 tests/check_resume.py`; it sets `HDA_MUTE=1` and times out each VM on failure. None of
these tests opens a window or captures the screen.

### Windows test-copy suspend step (`tools/check/check.sh --suspend`)

The repo's Windows checklist script has an optional `--suspend` step. It is not part of `make
test` because it boots a disposable Windows copy for several minutes:

```sh
make build/superfast
sh tools/check/check.sh --suspend build/superfast
```

It requires the `~/Library/Caches/superfast-test` test folder (or `SF=`, `IMG=`, `VARS=` overrides), refuses to run if
another machine is running, and always starts the VM muted (`HDA_MUTE=1`). `run.sh`
clones `IMG`/`VARS` into `$SF/win/NAME.{img,fd}`, records the emulator's exit status in
`$SF/build/NAME.exit`, and supports `REUSE=1` to start the same disk copy again without cloning or
deleting it.

After the normal Windows 11 checks, `--suspend` runs three snapshot cycles. Each requires
exit 5, a nonempty file, a continuing COM1 counter after `-r` and unchanged Windows
boot time. The separate `--suspend3d` mode checks Solitaire drawing and Win+R after
one restore. See the [checklist](../tools/check/README.md).

The optional `--hibernate` step reads Windows' `net statistics workstation`
`Statistics since` line through COM1, sends `sleep` over the control FIFO, waits up to 150
two-second polls for the process to exit, and requires exit status 4 (guest ACPI S4 hibernation).
It then restarts the same disk copy with `REUSE=1` and the same options, waits 45 seconds, reads
`Statistics since` again and requires it to be unchanged, then quits. This step validates Windows'
own hibernation/resume through the emulator (the disk holds Windows' saved memory); it does not
exercise `src/suspend.c` snapshot files or `-r`. To test emulator suspend on a Windows image, use
`echo 'suspend /absolute/path/session.snap' > build/ctl`, wait for exit 5, and start the same
command line plus `-r /absolute/path/session.snap`; the full test-copy checklist for that flow is
still pending (see Limits).

## Known limits

- **Snapshots are not self-contained.** The disk image and firmware variables are separate and
  must be the same files (same real paths, inode, size and mtime) when restoring. Do not boot or
  modify the disk between suspend and resume; the mtime/inode checks refuse most accidental
  changes, but nothing protects against an external writer restoring the old mtime. The snapshot
  contains guest RAM, which may include secrets; protect it like the disk, and only load trusted
  files (the parser checks structure and the renderer clamps hostile fields, but there is no
  encryption, signature or authentication).
- **Fixed machine shape.** RAM size, CPU count, audio/network/GPU/Hyper-V options, firmware-vs-
  Linux mode, devices and firmware/variables paths cannot change across suspend/resume. Changing
  `-m`, `-p`, `-a`, `-n`, `-g`, or moving/copying/resizing/touching the disk is refused. CD paths
  are saved/reopened, but there is no general hotplug restore; missing CDs are left empty.
- **Host-side resources are not saved.** Open NAT flows and Mac sockets are not preserved; saved
  established/retrying TCP flows are reset with RSTs on resume so the guest can close them.
  Audio output threads/AudioUnits and the host audio ring are recreated (the saved device ring is
  restored, but playback is not continuous), Metal objects/pipelines/compiled-shader cache and
  the window are recreated, and clipboard/drop/COM2 guest-channel queued data is reset. Disk
  descriptors are reopened from paths.
- **Translation state is not saved.** JIT code cache and host page tables are discarded on
  restore (`mmu_reset`), so the first execution after resume translates code again. This is
  correct but slower at resume.
- **Large and sparse.** RAM is stored sparsely (one bit per 4 KiB page, zero pages omitted,
  payloads in at most 16 MiB records), with optional LZ4 compression. Display memory and renderer GPU resources
  can still be large. Saving pauses all vCPUs and device work until the disk/variables flush and
  the snapshot `F_FULLFSYNC`/rename finish; there is no background/live snapshot during the save. The save fails safely if free space or the destination is insufficient.
- **Format compatibility is build-tied.** Records are raw host-endian fixed structs with a format
  version and exact-size checks. Missing or resized optional device records are tolerated by
  leaving that device reset, which helps load older files, but `Machine` and core records must
  match, and changing a struct layout requires bumping the format/version. A cut file (including
  one missing `complete`) is refused whole. Renderer rows only apply to firmware machines;
  bare-Mach-O GPU runs save `gpu.regs` only, not the display driver's renderer.
- **Weak hooks and absent devices.** The suspend core uses weak `pc_*`, `q35_*`, etc. hooks so
  device unit tests can link without them; in the full binary all hooks exist. Machines started
  without audio/network/GPU do not save those devices, and the `devices` mask in `machine`
  prevents restoring a file that needs a device the current build/config lacks.
- **Linux has no emulator suspend support yet.** `docs/LINUX.md` notes no suspend; `-r` is
  shared with the Linux initrd option and disambiguated only by the `SFSNAP1\n` magic.
- **Windows and Essplode integration is incomplete.** Emulator suspend requires the full Windows
  test-copy checklist before you rely on it (historically a malformed ACPI `_S4_`
  experiment caused Automatic Repair in a test copy and was rolled back; the current path leaves
  AML alone). `tests/check_resume.py` covers headless JIT/SMP and firmware attachment, and
  `tools/check/check.sh --suspend` exercises Windows checkpoints. Full Windows guest
  validation remains pending. Essplode consumes a managed checkpoint on successful
  restore before the CPUs run and retains it on failed restore.
- **ACPI S4 is a different mechanism.** `sleep` (exit 4) relies on Windows' hiberfile and its
  own firmware/ACPI support; it does not use `src/suspend.c`. A disk left hibernated must be
  resumed normally, not loaded via an unrelated emulator snapshot, and vice versa. The
  `--hibernate` check verifies the guest hibernation path, not the snapshot path.
