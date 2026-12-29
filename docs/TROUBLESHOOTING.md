# Troubleshooting

Where the messages come from and where they go:

- **Essplode** shows `EssplodeError.message` alerts in the window, or as red text inside the New Machine, Settings
  and Snapshot sheets. `Essplode --print-command` writes its errors to stderr instead.
- **The emulator** writes almost everything to stderr: the Terminal when run by hand or by `windows.sh`, and
  `MACHINE/log.txt` (shown in Essplode's Show Log window) when started by the app. Guest COM1 text goes to
  `MACHINE/serial.txt`. A few Objective-C `NSLog` messages go to the system log and stderr.
- Messages turned on by environment variables (`*LOG`, `PROF`, `TRACE`, ...) are diagnostics, not failures. A
  variable that is not set turns them off. The ones in this file are set by `windows.sh`, `tools/perf/` or by
  hand for investigation.

Exit status of `superfast`: `0` normal stop or guest power-off, `1` load/restore error, `2` bad command line,
`3` halted guest or an emulator/host failure, `4` Windows hibernated (ACPI S4; Essplode marks the machine
`suspended`), `5` emulator suspend saved a snapshot.

## Essplode: finding components and creating a machine

| Message | Meaning | What to do |
|---|---|---|
| `This copy of Essplode is incomplete: <file> is missing. Download Essplode again and replace this copy.` | A file that belongs in the app is not there: the emulator (`Contents/MacOS/superfast`), the guest-tools disc (`driver.iso`), or a file in `Contents/Resources/setup`, which new machines are made from. | Download the app again. In a copy you built: run `sh drv/cd.sh` first (it makes `build/driver.iso`; `drv/cd7.sh` adds Windows 7, with `VISTA=1` Vista), then `make app`. For development, `CUM_PUTE_SUPERFAST=/path/to/superfast` stands in for a missing emulator, and `CUM_PUTE_REPO=/path/to/source` takes the setup files from a source tree. |
| `Image not found: <path>` | A machine with an `image` setting points at a bare image that no longer exists. | Put the image back at that path, or edit the machine's `machine.json` to remove/repair `image`. |
| `Firmware not found in the app bundle or /opt/homebrew/share/qemu.` | Neither `Contents/Resources/edk2-x86_64-code.fd` nor the Homebrew QEMU copy is present. | Install QEMU/edk2 firmware (`brew install qemu`), copy the firmware files into the app's Resources, or build `make dmg` with `FIRMWARE` pointing at them. |
| `Firmware not found in the app bundle or /opt/homebrew/share/qemu.` (New Machine) | The code file `edk2-x86_64-code.fd` is missing. | Same as above. The variables template is not needed: a fresh machine gets a copy of it when there is one, else a blank 540672-byte store the firmware formats on first boot. |
| `Give the machine a name.` | The New Machine name is blank. | Type a non-empty name. |
| `The machine name contains characters that cannot be used in a folder name.` | The name contains `/` or `:`, or is `.` or `..`. | Use a name without those characters; names become folders under `~/Library/Application Support/Cumpute/Machines/`. |
| `A machine named "<name>" already exists.` | That machine folder is already in Application Support. | Choose another name or delete/rename the existing machine in Finder/Essplode. |
| `Choose a Windows ISO.` | No Windows ISO was selected, or the typed path does not exist. | Choose an existing `.iso` file. |
| `mkfifo <path>: <error>` | Creating `MACHINE/ctl` failed (usually permissions, missing folder, read-only disk or full disk). | Check the machine folder exists and is writable; fix disk space/permissions and retry. |
| `mkfile failed: <output>` | Creating the sparse `disk.img` failed; the message includes `mkfile`'s error. | Check free space, folder permissions and whether the disk size (`64g`, `128g`, ...) fits. Remove a broken partial machine folder before retrying. |
| `Could not run <path>: <error>` | A helper tool (`/usr/bin/mkfile`, `/bin/cp`, `/usr/bin/hdiutil`) could not be launched. | Ensure the system tool exists and is executable and that the app is not blocked by security policy; retry. |
| `Could not build the setup disc: <output>` | `hdiutil makehybrid` failed while making `MACHINE/setup.iso`. | Read the `hdiutil` output in the message; usually it is free space, a permissions problem in the machine folder, or an invalid/missing file under `drv/` or `tools/win11/`. Fix and retry. |

## Essplode: starting, stopping, settings and busy machines

| Message | Meaning | What to do |
|---|---|---|
| `<name> is busy. Wait for the current operation to finish.` | A snapshot operation is already in progress for this machine. | Wait for the spinner/operation to finish before starting another action. |
| `<name> is already running.` | Essplode's pid file or its child process says this machine is running. | Use Shut Down or Force Stop, wait for the state to become stopped, then start it. |
| `<name> is already running (its disk image is in use).` | Another `superfast` process (possibly started from Terminal) holds a write lock on the disk image. | Shut down that VM (`power`/Ctrl-C in Terminal, or Force Stop). Check `pgrep -fl superfast` if needed. Do not delete the disk lock. |
| `The disk image <path> is in use by a running machine (perhaps started from Terminal). Shut it down first, then <action>.` | An operation that needs exclusive access to the disk (snapshot, restore, delete, settings) found the disk flock held. | Stop the running `superfast` using that disk, wait until it exits, then retry. |
| `The machine folder no longer exists: <path>` | The machine was removed or moved outside Essplode. | Remove/re-add the machine or restore its folder; create a new machine if its files are gone. |
| `<name> is running. Shut it down first, then <action>.` | A snapshot/restore/delete action was requested while the machine is running. | Shut the machine down (guest power button or Force Stop), wait for it to stop, then retry. |
| `<name> is running. Shut it down first.` | Install Guest Tools was requested while the machine is running. | Shut down the machine first, then install Guest Tools and start it again. |
| `<name>'s disk image is in use by a running machine (perhaps started from Terminal). Shut it down first, then <action>.` | Same as the busy-disk message, with the machine name. | Find and stop the other `superfast`, then retry. |
| `<name> is running. Shut it down to change its settings.` | Settings can only be edited while the machine is off. | Shut down, change settings, save, then start. While a machine is `suspended` (Windows hibernated), hardware/refresh settings stay locked so it can resume unchanged. |
| `Cannot open <path>/ctl: <error>` | The control FIFO could not be opened. | Check the machine folder exists and is writable; if `ctl` is corrupt, remove it (the app recreates it on Start) and ensure enough disk space. |
| `Cannot open serial.txt in <folder>: <error>` | The serial log file could not be opened for writing. | Fix folder permissions/free space or remove a read-only `serial.txt`. |
| `Cannot open <path>/log.txt: <error>` | The emulator log file could not be opened. | Fix folder permissions/free space or remove a read-only `log.txt`. |
| `Could not start the machine: <error>` | The OS refused to launch the emulator binary. | Rebuild/re-sign with `make app`; check that the binary is executable, not quarantined, and matches the host architecture (Apple Silicon, not x86). |
| `Cannot open the control FIFO for <name>.` | Send Control/Shut Down/Power failed because `MACHINE/ctl` could not be opened. | Make sure the machine is running (or start it so the FIFO is created), and that the folder is accessible; Force Stop and restart if the FIFO is stale. |
| `Could not write to <name>'s control channel.` | Writing the control line to the FIFO failed or wrote fewer bytes than requested (no reader, process gone, stale FIFO). | Check whether the machine is still running; Force Stop it and start again. |
| `A CD image path cannot contain a newline.` | The running-machine CD insert or eject command was built from a path containing a newline. | Choose/rename the ISO path without newlines. |
| `Only machines in Application Support can be deleted.` | Delete was requested for a repository machine (`win`/`win11`) or a path outside `~/Library/Application Support/Cumpute/Machines/`. | Essplode only deletes its own machines. Leave repository machines alone or manage their files manually; do not use this to delete files outside Application Support. |
| `<name> is running. Shut it down first, then delete it.` | Delete was requested while the machine is running. | Shut down/Force Stop the machine, then delete it. |

## Essplode: snapshots

| Message | Meaning | What to do |
|---|---|---|
| `Give the snapshot a name.` | The snapshot name is empty or whitespace. | Enter a name. |
| `The snapshot name contains characters that cannot be used in a folder name.` | The name contains `/` or NUL, or is `.`/`..`. | Use a simple name without path separators. |
| `The snapshot name is too long.` | The name is longer than 200 UTF-8 bytes. | Shorten it. |
| `A snapshot named "<name>" already exists.` | A snapshot folder with that exact name is already in `MACHINE/snapshots/`. | Choose a different name, or delete the old snapshot first. |
| `The snapshots folder is a symbolic link.` | `MACHINE/snapshots` is a symlink; Essplode refuses to follow it. | Replace it with a real directory (or remove the symlink) inside the machine folder. |
| `That snapshot folder is a symbolic link.` | The selected snapshot directory is a symlink. | Remove the symlink; snapshots must be ordinary folders inside `snapshots/`. |
| `That snapshot is not in <folder>/snapshots.` | The snapshot path escapes the machine's snapshots folder (via path text or symlinks). | Refresh the machine/snapshot list; if the folder was tampered with, move stray folders out manually. |
| `The machine is running. Shut it down first, then take a snapshot.` | Taking a snapshot of a running machine is not allowed. | Shut it down first. |
| `The machine is running. Shut it down first, then restore a snapshot.` | Restoring over a running machine is not allowed. | Shut it down first. |
| `The machine is running. Shut it down first, then delete a snapshot.` | Deleting a snapshot of a running machine is not allowed. | Shut it down first. |
| `Could not clone <file> as an APFS clone (<error>): <cp output>` | Both `clonefile` and `cp -c` failed while copying `disk.img` or `vars.fd`. | Check free space, APFS filesystem and permissions; the message carries the underlying errno and `cp` error. The half-made snapshot is removed automatically. |
| `No disk image (disk.img) to snapshot in <path>.` | The machine folder has no `disk.img`. | Create/prepare the disk first, or this machine cannot be snapshotted. |
| `Snapshot "<name>" has no disk.img.` | The selected snapshot is incomplete/corrupt (its `disk.img` is missing). | Delete that snapshot and take a new one. |
| `Could not put the snapshot disk in place: <error>` | The atomic rename of the cloned disk over `disk.img` failed. The old disk is still in place and an automatic "Before restoring …" snapshot may exist. | Check permissions/free space and that `disk.img` is not read-only or locked, then retry restore. |
| `The disk was restored, but vars.fd could not be put in place: <error>` | The disk was replaced successfully, but replacing `vars.fd` failed, so disk and firmware variables may not match. | Fix the folder permissions/space, copy the snapshot's `vars.fd` over `MACHINE/vars.fd` (or restore the automatic "Before restoring …" snapshot to undo). Do not boot the mismatched pair. |
| `Snapshot "<name>" no longer exists.` | The snapshot folder was deleted/moved while selected. | Refresh the machine view and use the current snapshot list. |
| `The disk image <path> is in use by a running machine ...` | Snapshot/restore/delete found the disk locked by another process. | Stop that `superfast`, then retry. |

## Essplode CLI and build scripts

| Message | Meaning | What to do |
|---|---|---|
| `Essplode: no machine folder at <path>` | `--print-command` was given a path that is not an existing directory. | Pass an existing machine folder. |
| `Essplode: <error>` | `--print-command` failed while building the launch plan; `<error>` is one of the machine/firmware/image errors above. | Fix the reported setting/firmware/ISO and retry. |
| `usage: Essplode --print-command <machine folder>` | `--print-command` was given no folder argument. | Pass exactly one machine folder, or use `--print-command=<folder>`. |
| `missing firmware: <folder>/edk2-x86_64-code.fd` | `make dmg` could not find the code file to bundle. | Set `FIRMWARE=/path` to a directory containing `edk2-x86_64-code.fd`, or install the QEMU firmware. `edk2-i386-vars.fd` is optional: without it a blank 540672-byte store is bundled. |
| `no build/driver.iso (see drv/cd.sh): this app makes new machines only from a source tree in ~/Documents/Superfast` | The app was built without the guest-tools disc, so it has no drivers and setup files of its own. `make dmg` stops here; `make app` goes on. | Run `sh drv/cd.sh`, then build again. |
| `build/driver.iso has no <file> (see drv/cd.sh)` | The disc lacks the driver for one Windows version, so the app cannot make machines for it. `make dmg` stops here. | Build that driver (`drv/build.sh`, `drv/cd7.sh`, or `VISTA=1 drv/cd7.sh`), run `sh drv/cd.sh`, then build again. |

## The emulator: command line and guest loading

| Message | Meaning | What to do |
|---|---|---|
| `usage: superfast ...` | No guest was given, or required arguments are missing. | Supply a positional bare image, `-k bzImage` for Linux, or `-f firmware` for the Q35/UEFI machine. Check `-a` placement: with firmware it is the audio flag unless followed by a non-option argument (then it is the Linux command line). |
| `1 to 8 processors` | `-p` is outside 1..8 (`MAXCPU`). | Use `-p 1` through `-p 8` (the host may also limit performance cores). |
| `64 to 3072 MiB of memory` / `64 to 32768 MiB of memory` | `-m` is outside the allowed range: Linux/bare-metal mode allows 64..3072 MiB; firmware mode allows 64..32768 MiB. | Adjust `-m`; remember the host must have enough memory. Essplode clamps bare-image machines to 3072 MiB. |
| `bare GPU needs a single-core Mach-O guest` | `-g` (bare SF3D device) was used with Linux or with more than one core. | Use `-g` only without `-k`/`-f`, with a Mach-O x86-64 guest and `-p 1`. |
| `<path>: not a 64-bit Linux kernel` | `-k` file is not a 64-bit bzImage (bad magic or not marked 64-bit). | Pass a 64-bit Linux `bzImage`/`vmlinuz`; check that the path is the kernel and not an ISO/initrd. |
| `<path>: needs more memory` | The Linux kernel's load address/size does not fit in `-m` RAM. | Increase `-m` (up to 3072 for `-k`). |
| `<path>: not a 64-bit Mach-O image` | The positional image is not an x86-64 Mach-O executable. | Build the bare guest as x86-64 Mach-O (see the Makefile's `GCC` target), not ELF/script/PE. |
| `bad segment` | A Mach-O segment lies outside guest RAM or beyond the end of the file. | Rebuild the image for the bare-memory layout (small, page-zero-free image as produced by the Makefile's `-pagezero_size 0 -image_base ...` flags); check that the file was not truncated. |
| `<path>: <strerror>` (from loading a Linux kernel, initrd or Mach-O) | `fopen`/`fread` failed on a guest file. | Check the path, permissions and disk; make sure the file is complete and readable. |
| `halted at rip <addr>` | The guest stopped with no exit code (for example an endless `hlt` or a crashed/halted bare guest). Exit status is 3. | If it is a test guest, it may just be missing a stop port (`0x501`). Otherwise inspect with `code`/`regs`/`EXC_LOG=1`/`TRACE=1`; boot a clean copy to tell guest corruption from an emulator bug. |
| `invalid option -- '<c>'` (from libc `getopt`) | An unknown command-line option was given. | Fix the option; valid ones are listed in `usage`. |
| `src/hv.c:<line>: <call>(...): <code>` | A Hypervisor.framework call failed (`CK`), returning a non-zero `hv_return_t`. | The binary is probably missing its hypervisor entitlement/signature: run `make app` or codesign with `src/hv.entitlements`. Also close other hypervisor VMs, check available memory/cores, and reboot if the framework is in a bad state. Exit status 3. |
| `mmap: <strerror>` | `mmap` failed for shared memory, guest RAM or an engine area. | Free memory/address space (close apps, lower `-m`), check `ulimit -v`; if using very high `-m`, reduce it. Exit 1. |
| `the __vmrt section is not laid out as expected` | The `__vmrt` linker section does not match the runtime layout expected by `hv.c`. | This is a build/link problem, not a guest problem: clean and rebuild (`make build/superfast`, ensure `vm.o` is first in the object list). |
| `unexpected exit: ec ... esr ... pc ... ipa ... va ...; ESR_EL1 ... ELR_EL1 ... FAR_EL1 ...; rip ...` | Hypervisor.framework exited the VM with a syndrome the emulator does not handle. Exit status 3. | Save the log; try `-i` (interpreter) to see if it is JIT-specific, try `-p 1`, and test on a disposable copy. Report with the full line. |
| `fault outside translated code: ELR <a> ESR <b> FAR <c>` | A host fault occurred at an address the JIT cannot attribute to a translated block. Exit status 3. | Unrecoverable emulator/JIT bug: keep the log and reproducer; try `-i` and a clean test copy. Do not keep using a disk that was mid-write. |
| `PROF ...`, `PROF second ...`, `PROFPC ...` (`PROF=N`) | Sampling profile starting after `N` seconds: per-core time in the VM/asleep/host exits, awake-core percentages, wakes, and top pages. | Diagnostic only; used with `tools/perf/prof.py`. Not an error. |
| `core <n>: ... exceptions, ... instructions interpreted` / `<sec> s, core 0: ...` / `jit: ...` (`-s` statistics) | Normal end-of-run statistics from `-s`. | Diagnostic only; high interpreted/flush counts are performance clues, not crashes. |

## The emulator: firmware, disks, CDs and snapshots

| Message | Meaning | What to do |
|---|---|---|
| `<path>: <strerror>` (firmware code, variables, disk or CD open/fstat at startup) | `map_file`/`map_vars` could not open/stat a configured file. | Check the path and permissions: firmware code read-only is fine; `disk.img` and CDs as before. A missing or empty `vars.fd` is not an error — the emulator makes it a blank 540672-byte store (its folder must be writable). |
| `<path> is in use by another running machine` | `flock` on a writable disk/variables file failed; another `superfast` has it open. | Stop the other emulator/Essplode machine using that disk or `vars.fd`. Do not try to remove the lock; it is held by the running process. |
| `<path>: an odd size` | The firmware code file is not a multiple of 16 KiB, which Hypervisor mapping requires. | Use an intact `edk2-x86_64-code.fd` (from QEMU/Homebrew or the app bundle); recopy/download it. |
| `disk image: <strerror>` | A guest disk write (`pwrite`) failed; the emulated ATA command gets an error status. | Check Mac disk space, image permissions/read-only status, removable storage, and filesystem health. The guest sees an I/O error; run Windows disk repair if it persists. |
| `q35: cannot reopen CD <path>: <error>` | Restoring a snapshot could not reopen the saved CD image; the drive is left empty. | Put the ISO back at the saved path and send `cd insert <path>` (or restore it before resuming and restart with `-r`). The machine continues without that CD. |
| `q35: firmware variables are <n> bytes, snapshot needs <m>; not restoring flash` | The current `vars.fd` size differs from the snapshot's; firmware flash state is left at reset instead of restored. | Use the exact original `vars.fd` file the snapshot was taken with (same path and size); otherwise expect firmware/NVRAM mismatches and do not rely on the resume. |
| `q35: disk is <n> bytes, snapshot needs <m>; not restoring AHCI` | The current disk image size differs from the snapshot's; AHCI/disk state is left reset. | Restore the original disk image (same file and size) and do not resize it between suspend and resume. |
| `suspend: ...` / `restore: ...` timing lines (`SF_LOG=1`) | Per-phase timing in ms (freeze, drain, RAM, CPU state, devices, fsync, total/filesize). | Diagnostic only. |
| `the display is off` (`shot FILE.ppm`) | There is no framebuffer/3D snapshot to capture (guest display disabled or not initialized yet). | Boot/enable the guest display (or our display driver), wait for a frame, then retry. No file is written. |
| `<path>: <strerror>` (`shot FILE.ppm`) | `fopen` of the output PPM failed. | Use a path in an existing writable directory with free space; don't point at a directory. |
| `screen <w>x<h>` | `shot` succeeded and wrote a PPM of that size. | Not an error. |
| `usage: cd insert PATH or cd eject` | The `cd` control command had another subcommand (or `insert` without a path). | Use exactly `cd insert /absolute/path.iso` or `cd eject`. |
| `cd <args>: <error>` | `cd insert` failed: missing file (`No such file or directory`), permission denied, not a regular file or smaller than 2048 bytes (`Invalid argument`), or the drive is not ready yet (`No such device`). | Check the path is an absolute, readable `.iso` file of at least 2048 bytes, and wait until the emulator has finished initializing; the previous disc remains in place. |

## The emulator: suspend and resume (`src/suspend.c`)

| Message | Meaning | What to do |
|---|---|---|
| `suspend: machine busy` | Suspend was requested before initialization finished or while another suspend request is running. | Wait for the guest to be running, and send only one suspend at a time; retry. |
| `suspend: specify a file` | Control command `suspend` without a path (the window's Suspend uses `DISK.suspend` itself). | Give an absolute or relative path: `suspend /path/session.snap`. |
| `suspend: refusing to replace <path>` | The destination is not a regular file (directory, symlink, device, FIFO), or is one of the machine's own disk/vars/firmware/CD/CD2 files, or is an existing file that is not a valid snapshot. | Choose a new/other path ending in `.snap`; never overwrite `disk.img`, `vars.fd`, the firmware or a CD. To overwrite an existing checkpoint it must be a valid snapshot file. |
| `suspend: guest serial transfer still busy` | The COM2 guest channel (clipboard/drop/share) did not become idle within about 5 seconds. | Wait and retry; if a guest agent is stuck sending a frame, restart guest tools/Windows. |
| `suspend: CPUs did not stop` | The vCPUs did not reach a safe park point within about 10 seconds; the machine is thawed and keeps running. | Try again when the guest is less busy; if persistent, force stop/cold boot the test copy and report with the log. |
| `suspended to <path>` | Success: all state was flushed and saved; `superfast` exits with status 5. | Start a new `superfast` with the **same** original arguments plus `-r <path>` (before the positional image). Essplode's hidden checkpoint Suspend is not wired; its visible Suspend uses `sleep`/ACPI S4 instead. |
| `suspend failed: <path> (check path, disk and free space)` | Saving/flushing failed (destination write, disk/vars flush, describe, allocation, or snapshot close/rename); the machine is thawed and continues running. | Check free space on the destination volume and the disk, folder permissions, and disk health; remove a stale `.part.*` file if needed; retry. |
| `resume refused: <reason> differs` | The snapshot does not match the current machine. `<reason>` is one of: `format version`, `RAM size`, `CPU count`, `disk path, size, identity or modification time`, `firmware variables path`, `machine configuration or device support`. | Resume with the original `-p`, `-m`, `-a`, `-n`, `-g`, `-f`/`-v`/`-d`/`-c` and the exact same disk and vars files. Do not boot, touch, copy, resize or move the disk/vars between suspend and resume. Put back the original files and retry; if the machine shape changed, cold boot instead. |
| `cannot restore machine from <path>` | The snapshot could not be opened, parsed, read or completed: missing/unreadable file, wrong magic, truncated/corrupt records, missing `complete` marker, incompatible machine, or a device/RAM restore failure. Exit 1. | Check the path and file; if the preceding line says `resume refused`, fix the mismatch. Otherwise the snapshot is damaged/incomplete: resume from a newer checkpoint or cold boot; never trust a file missing its final marker. |
| `sleep: ... timed sleeps ...` (`SLEEPLOG=1`) | Wakeup lateness statistics every 2 seconds: average/worst late wake, count over 1 ms. | Diagnostic only; large lateness with lag points to host load or OS scheduling. |

## The emulator: control channel output

These are lines printed by commands defined in `src/control.c` and `src/audio.c`. Most successful output is
informational; only the first rows are failures.

| Message | Meaning | What to do |
|---|---|---|
| `the display is off` | `shot` found neither a Metal snapshot nor a VBE framebuffer. | Wait for the guest/display driver to turn on the display, or run the 3D driver; the command writes nothing. |
| `<path>: <strerror>` (from `shot`) | The PPM file could not be opened for writing. | Choose an existing writable directory with free space; PATH is relative to the emulator's working folder. |
| `usage: cd insert PATH or cd eject` | Malformed `cd` command. | Use one of those two forms; PATH is the rest of the line and may contain spaces. |
| `cd <args>: <error>` | Inserting the CD failed (for reasons listed in the firmware/CD table). | Fix path/permissions/size; the previous disc stays mounted. |
| `screen <w>x<h>` | `shot` wrote a PPM of that size. | Normal result. |
| `sound: saved the last <n> s to <file>` | `sound FILE` wrote a WAV of the last 60 s (or less since start). | Normal result. If no such line appears, `fopen` failed (bad directory/permission); fix the path. |
| `help` then the command list | Normal response to `help`. | Not an error. |
| `LAT <name> <n> pictures, at ms: ...` | `watch`/`lat` latency measurement result. | Not an error; see `docs/CONTROL.md`. |
| `pointer <x> <y>` | `where` result; `-1` means no separate guest pointer picture. | Not an error. |
| `rip ...` / `r0 ...` / `pin ...` / `pic masks ...` | `regs` and `code` dumps of CPUs and interrupt controllers. | Not errors; `code` output includes `pin`/`pic` lines. |
| `mem` dump (hex addresses, bytes, ` ??` for unmapped/not RAM) | `mem VA [N]` dump through the current page tables. | `??` just means that address did not translate or is not in RAM; check the address/page tables. |

## The emulator: sound (`src/audio.c`, `src/hda.c`)

| Message | Meaning | What to do |
|---|---|---|
| `sound: <n> holes in what Windows sent, last second` | Windows' HD Audio stream contained silence gaps of roughly 2–200 ms (the emulator saw exact zeros where an audible sound was playing). This is a guest-side gap, not a late Mac callback. | If audible, check guest CPU load/audio apps and the Windows HDA driver; save a WAV with `sound file.wav` to confirm. Update guest tools/driver in a test copy. |
| `sound: <n> repeated 5 ms blocks, last second` | The same non-silent 5 ms block was sent twice in a row: Windows' sound engine repeated a buffer. | Usually a guest audio/driver or CPU starvation glitch; check guest load and update/reinstall the audio guest driver (Guest Tools). Audible stutter/repeat confirms it. |
| `sound: the Mac asked for more after <n> ms` | The Mac's audio callback was late (more than 25 ms on the AudioQueue path or 40 ms on the AudioUnit path). | The host was overloaded or the audio device stalled. Close heavy apps, check output device/Bluetooth, ensure the VM is not competing with another VM; the guest may hear gaps. Try `AQ=1` (AudioQueue) or `HDA_DUMP=file` to compare. |
| `sound: the Mac would not take 5 ms buffers` | CoreAudio rejected the requested 5 ms hardware buffer size; playback continues with the device's default size. | Usually harmless and can be ignored. If sound is choppy, check the output device/sample rate or try `AQ=1`. |
| `sound: the output unit failed (<code>), using AudioQueue` | The default-output AudioUnit failed to initialize/start (CoreAudio error code) and the emulator fell back to AudioQueue. | Check the Mac's output device (disconnected headphones/Bluetooth, sample rate, permissions) and restart the machine. The fallback may still produce sound; the number is the CoreAudio `OSStatus`. |
| `AudioQueue: <code>` | The AudioQueue fallback also failed; the guest runs but plays no sound to the Mac. | Check the default output device/volume/availability and CoreAudio state; restart the emulator, try without `AQ=1` (AudioUnit), or use `HDA_DUMP=file` to verify the guest is producing audio. |
| `sound: <n> dropouts of 5 ms in the last second; core 0 was at most <m> ms late` | The emulated HDA ring had blocks played late/missing while the stream was active; core 0 did not keep up. | Host load/scheduling problem: close other apps/VMs, check CPU frequency/thermal state, try fewer guest cores if heavily loaded, and compare with `PROF`/`JIT_HIST`. |
| `pc: the guest crashed: stop code <c> (<p1>, <p2>, <p3>, <p4>) on core <n>` | Windows stopped with a blue screen; these are the code and parameters it shows in its own crash reports. | Look the code up in Microsoft's bug check list. To examine it, run with `SF_CRASHDUMP=FILE`: `FILE.ram` is the guest's memory by physical address (as large as its RAM, and private), `FILE.txt` the registers. |
| `stall at <t> s: rip ... cpl ... halted ... exit ... irq ... interp ... flushes?` | Core 0 has not returned to the audio path for about 60 ms; prints CPU state to help find where it was stuck. | If transient at boot/suspend/resume it is harmless. If repeated with lag, collect the log (and `PROF`/`JIT_HIST`) and report; inspect the rip with `code`. |
| `sound at <t> s: played ... late ... empty ... worst wait ...` (`HDA_STAT=1`) | Periodic HDA counters every 2 s. | Diagnostic only; `late`/`empty` increasing or `worst wait` high indicates dropouts. |
| `hda: stream <n>: descriptor error, entry ... offset ... position ... of ...` (`HDA_LOG=1`) | The guest's HDA DMA descriptor was malformed/out of range. | Guest audio driver bug or corruption; if sound fails, update guest tools/driver and reboot. Diagnostic otherwise. |
| `hda: verb ...` / `hda: stream ...` (`HDA_LOG=1`) | HD Audio codec verbs and register writes. | Diagnostic only. |

## The emulator: display, window and 3D GPU

| Message | Meaning | What to do |
|---|---|---|
| `SF3D: no Metal device visible` | `-g`/bare SF3D tried to create a Metal device and found none. | 3D is unavailable on this Mac/session (unsupported GPU, headless/remote session or Metal disabled). Use a supported Apple Silicon Mac; the rest of the emulator can still run without `-g`. |
| `SF3D Metal: <error>` (`NSLog`) | Metal queue/library creation failed in the bare SF3D prototype. | 3D is disabled for this run; check Console/GPU availability, restart the VM. |
| `SF3D pipeline: <error>` (`NSLog`) | Metal pipeline-state creation failed for a shader/blend/depth combination. | That draw pipeline is missing (draws skipped). Report with the log and the guest program; check macOS/GPU state. |
| `SF3D render: <error>` (`NSLog`) | A Metal command buffer finished with an error (device removal, timeout, allocation failure). | The frame is dropped and the guest sees an incomplete frame. Restart the machine; if repeated, check Console for GPU restarts/timeouts, reduce workload, and report. |
| `screen: Windows made <a> frames/s, the window showed <b> of them; longest wait for a new one <c> ms` | Every 10 s while presenting at ≥5 fps: how many frames the guest produced versus how many reached the window, and the worst wait between new frames. | Diagnostic only. If the window shows far fewer frames or the wait is long, check host load and GPU logs; this measures presentation, not guest rendering speed. |
| `GPU: submission <n>: <Metal error>` | A Metal command buffer for a Windows-driver submission failed. | The submission is lost; check Console for GPU timeout/reset, restart the VM, and report the Metal error. |
| `GPU: Metal does not take shader <n>: <error>` followed by the MSL text | The host shader translator produced MSL that Metal rejected. | That shader cannot draw. Rebuild/reinstall matching `build/driver.iso` and `superfast` together (protocol/translator mismatch), and report with the printed shader text. |
| `GPU: shader <n>: <error>` | DXBC shader translation failed (unsupported/invalid instruction or signature). | Shader creation fails and affected draws are skipped. Update both driver and emulator; report the game/app and shader number. |
| `GPU: shader <n>, stage <u>: <error>` or `... another stage's` | Shader stage mismatch or translation error when creating a shader. | The shader is marked bad; update matching driver/emulator and report with log. |
| `GPU: no pipeline from shaders <a> and <b>: <error>` | Metal failed to build the pipeline state for a vertex/pixel shader pair (format/sample/state combination). | Draws using that pipeline fail. Check for driver/emulator version mismatch, restart, and report with the log. |
| `GPU: shader9: <error>` / `GPU: shader9 <n>: <error>` | D3D9 SM3 shader translation failed. | D3D9 shader creation fails; update matching `driver.iso`/emulator, report the app and log. |
| `GPU: quad9: <error>` / `GPU: quad9 pipeline: <error>` | The D3D9 2D fill/copy/MS pipeline library or pipeline state failed to compile. | D3D9 output will be missing or broken; restart/report with log. |
| `GPU: <kernel>: <error>` / `GPU: stage <n>: <error>` | A compute expansion (geometry/tessellation/stream output) shader or pipeline failed to compile/build. | The affected draw/stage fails; report with log, update matching components. |
| `GPU: command <op> of <n> words is wrong` / `GPU: command <op> has wrong values` | The guest submitted a malformed SF3D command (bad word count/opcode/arguments) and it was skipped/refused. | Usually a driver/emulator protocol mismatch or guest memory corruption. Reinstall matching Guest Tools driver, restart; report if it repeats. |
| `GPU: a submission took <n> ms on the host, <m> ms of it waiting for Metal's compiler, <d> draws` | A submission took over 250 ms (Windows' TdrDelay is 60 s with Guest Tools; normally the driver is declared hung after 2 s). | First use of a shader can compile for seconds (`m` large); that is expected with new shaders (and `GPU_COLD=1`). If it repeats on known shaders with high `m`, Metal's cache is not helping; reduce load and report. |
| `GPU: nothing at aperture <addr>` (`GPU_LOG=1`) | Guest touched a LINEAR aperture address with no mapped page. | Reads return zero; guest driver attempted an unmapped resource. Check driver version/corruption; report if it breaks rendering. |
| `GPU: a texture of format <n>, <w>x<u>` (`GPU_LOG=1`) | Unsupported format/dimensions (0 or >16384) for a texture. | Resource creation failed; guest driver/emulator mismatch or bad input. Report. |
| `GPU: an odd write to a busy buffer` (`GPU_LOG=1`) | A sub-4-byte-aligned write to a buffer still in use by the GPU. | The write is handled with a copy but can be slow/incorrect; guest driver bug. Report if visuals break. |
| `GPU: a buffer view at <off> needs <align>` (`GPU_LOG=1`) | Buffer texture view offset does not meet Metal alignment. | The view is dropped; guest driver should align it. Report with app. |
| `GPU: a shader wants dimension <d> of a texture of another kind` (`GPU_LOG=1`) | Shader view dimension mismatches the created texture type. | View creation fails; guest driver bug/unsupported case. Report. |
| `GPU: a copy from format <a> to <b>` (`GPU_LOG=1`) | Copy between incompatible formats/sample counts. | Copy is refused; visuals may be wrong. Report with app. |
| `GPU: an update of <w>x<h>xd with too little data` (`GPU_LOG=1`) | Upload box/pitches exceed the provided data or size limits. | Upload is refused; guest driver bug/corrupted stream. Report. |
| `GPU: vertex format <f>` / `GPU: <n> vertex elements` / `GPU: allocation <a> of <n> is not there` / `GPU: a buffer without a head at <off> of <size>` / `GPU: commands at <addr>` (`GPU_LOG=1`) | Guest sent an unsupported vertex format, too many elements, a missing allocation reference, a malformed submission buffer head, or (re)configured the ring address. | Usually safe to ignore once; repeated lines mean a driver/emulator mismatch or corrupt submission. Update both sides; report. |
| `GPU: a texture ...`, `GPU: context ...`, `GPU: allocation ...`, `GPU: pipeline ...`, raw `GPU:   <op>: <words>` (`GPU_LOG=2` or `3`), `shader9 ...` MSL (`GPU_LOG=4`) | Verbose tracing of allocations, submissions, pipelines, commands and generated MSL. | Diagnostic only. |
| `GPU: <n> submits, <n> draws, <x> host encode ns/draw, ...` (`GPU_STATS=1`) | Renderer throughput every second. | Diagnostic only. High encode time means the host renderer is the limit. |
| `GPU: <n> submissions, ...` / `disk and CD: <n> MiB read, ...` (`q35_stats`, test/statistics builds) | End-of-run q35/renderer statistics. | Diagnostic only. |

## The emulator: networking

| Message | Meaning | What to do |
|---|---|---|
| `network socketpair: <strerror>` | Creating the internal wake/socket pair failed (usually too many open files or memory exhaustion). | Raise `ulimit -n`, close other apps, and restart; use the machine without `-n` if network is not needed. Exit 1. |
| `network poll thread: <strerror>` | Starting the network polling thread failed (thread/resource limit). | Close other apps/VMs, reduce cores, and restart. Exit 1. |

## The emulator: CPU faults, exceptions and JIT diagnostics

| Message | Meaning | What to do |
|---|---|---|
| `exc <vec> (<err>) rip ...` (`EXC_LOG=1`, `2` or `3`) | Trace of guest exceptions: `1` all except page faults, `2` all, `3` only 32-bit user-mode ones. Includes registers and instruction bytes. | Diagnostic only; useful for guest crashes/driver bugs. |
| `exception <vec> (<err>) while delivering <v> at rip ...` (`SF_LOG=1`) | A fault occurred while delivering another exception (double-fault path). | Check preceding guest exception logs; usually guest memory/corruption or unsupported hardware. |
| `triple fault: vector ..., rip ..., cr2 ...` followed by instruction/registers | The guest faulted while delivering a fault and cannot recover; CPU halts. | Guest crashed/reboot loop (bad driver, corrupt disk, unsupported CPU feature). Reboot a test copy, use boot repair; if reproducible with a specific program/driver, report the preceding `exc` log. |
| `rdmsr <msr> at <rip>` / `wrmsr <msr> <v> at <rip>` (`SF_LOG=1`) | Guest accessed an MSR the emulator does not implement; it gets #GP. | Mostly harmless probing (e.g. firmware/Windows checking unsupported MSRs). If a driver fails, report the MSR and rip. |
| `int <n> at rip ...` (`EXC_LOG=1`, `2` or `3`) | Trace of a software interrupt with registers and stack words. | Diagnostic only. |
| `port <p> <count>, ...` (`PORTS=1`) | In interpreter runs, the six most-used I/O ports every 2^20 port accesses. | Diagnostic only. |
| `32-bit paging is not there yet (rip ...)` | Guest set CR0.PG without long mode (32-bit/compatibility kernel paging); the write is refused with #GP. | Only 64-bit kernels and flat 32-bit user code in a 64-bit kernel are supported. Use a 64-bit guest; 32-bit kernels/bootloaders will not boot. |
| `flush: blocks ... links ... maps ... code ... MB` / `flush took ... ms (... pages unprotected)` (`JIT_HIST=1`) | The shared translated-code cache filled and was flushed; second line is how long it took and how many pages needed write-unprotecting lazily. | Diagnostic only; frequent flushes mean code churn/translation pressure (performance issue, not corruption). |
| `TBLOCK <va> ...` / `X86 ...` / `ARM ...` (`TRACEPAGE=<hex>` or `TRACEPROC=<name>`) | Bytes and ARM code of translated blocks in that guest page or process. | Diagnostic only. |
| `block <id>: rip ... pa ... insns ... ARM at ...` and optional ARM words (`TRACE=1` or `2`) | Trace of translated blocks (`TRACE=2` includes ARM words). | Diagnostic only. |
| `odd <opcode> ... rip ...` (`JIT_HIST=1`) | Periodic sample of an instruction that was interpreted instead of translated. | Diagnostic only; points at missing translations (performance). |
| `== core <n> at <sec> s` followed by stats (`JIT_HIST=1`) | Periodic (20 s) JIT statistics dump. | Diagnostic only; see `jit_stats` lines below. |
| `exit ... rip ... elr ... esr ... far ... rax ...` (`TRACE=3`) | Trace of VM exits. | Diagnostic only. |
| `links: new ... linked ...; target ... cr3 ... cpl ... far ...` (`JIT_HIST=1`) | Periodic count of new/linked block exits. | Diagnostic only. |
| `cross rip ... pa ...` / `stale ...: rip ... pa ... cr3 ...` (`JIT_HIST=1`) | Periodic samples of interpreter exits crossing pages and stale blocks found. | Diagnostic only; high counts are performance clues. |
| `interpreted: <opcode> <count>` (`JIT_HIST=1`) | Top interpreted instruction in the last 20 s. | Diagnostic only. |
| `jit: <n> blocks, ... flushes, ... renumberings, ... blocks lost to writes, ... found stale` and the following `vm_miss gave up`, `vm_invlpg gave up`, `find`, `translation churn`, `sh_lock`, `EX_LINK exits by reason`, `links made in the VM`, `guest #PF`, `exits` lines (`-s` and periodic `JIT_HIST`) | Full translator statistics: block translations, flushes, churn, lock contention, link failures, page faults delivered in the VM, and exit reasons. | Diagnostic only; use with `tools/perf/` to find performance regressions. Large `translation churn`/flush counts and low VM-link counts hurt speed but are not fatal. |

## The emulator: device and firmware debug messages

These are normal only when their environment variable is set (except `[reset]`, which is printed on every guest reset).

| Message | Meaning | What to do |
|---|---|---|
| `[reset]` | The guest reset the machine (keyboard controller reset, port 0xCF9, or firmware/OS reboot). | Normal during reboots. Repeated lines with no boot means a guest crash/reset loop. |
| `sleep: ...` (`SLEEPLOG=1`) | Wakeup lateness statistics (see Suspend section). | Diagnostic only. |
| `hv core <n> <rd or wr> <msr> <value>` (`HVLOG=1`) | Hyper-V MSR accesses handled by `pc.c`. | Diagnostic only. |
| `io <in or out> <port>/<n> <value>` / `apic <read or write> <reg> <value>` (`PC_LOG=2`) | Every port I/O or local-APIC MMIO access. | Diagnostic only. |
| `interrupt <vec> at rip ...` (`PC_LOG=1`) | Delivered interrupt trace. | Diagnostic only. |
| `pin <n>: ... line ...` / `pic masks ...` | Part of the `code` control command's interrupt-controller dump. | Diagnostic only. |
| `rtc A=.. B=..: ...` (`RTCLOG=1`) | CMOS index access histogram every 2^18 RTC accesses. | Diagnostic only. |
| `ECAM at <addr>`, `cd <cmd bytes>` / `cd: command <op> is not there` / `port <n> slot <n> command ...` / `port <n>: ATA command <op> refused ...` / `display memory at ...` / `display <w>x<h>x<bits> [off]` / `display: the window asks for <w>x<h> ...` / `ps2 ...` / `nothing at <pa> ...` / `port <p> <read or write> <value>` (`Q35_LOG=1`, `2` or `3`) | Q35 device tracing: PCI ECAM, ATAPI/SCSI commands, AHCI commands, ATA refusals, VGA/VBE display changes, PS/2, unmapped MMIO accesses, and port I/O. `cd: command ...` and `ATA command ... refused` mean the guest issued an unsupported/out-of-range device command (drive returns an error); `nothing at ...` means the guest touched an unmapped MMIO address (reads as ones). | Diagnostic only unless the guest reports disk/CD/display failures; repeated ATA/CD refusals or unmapped accesses with broken devices point to a guest driver bug or emulator gap. |
| Raw firmware text (`FW_LOG=1`, port 0x402 writes) | Debug output written by UEFI firmware through its debug port. | Diagnostic only. |
| `disk: <n> reads, <n> MB, <n> ms waiting in the last <t> s` (`DISKLOG=1`) | AHCI read throughput/latency every 2 s. | Diagnostic only. |
| `hda: ...` (`HDA_LOG=1`) | HDA register/verb/descriptor trace. | Diagnostic only. |
| `PROF ...` / `PROFPC ...` (`PROF=N`) | Sampling profile output (see command-line section). | Diagnostic only. |
| `GPU: ...` (`GPU_LOG=0..4`, `GPU_STATS=1`) | Renderer errors/tracing/statistics (see display/3D section). | Set `GPU_LOG=0` (default) to keep only always-on `LOG(0)` errors; `GPU_LOG=1` adds warnings, `2` submissions, `3` commands, `4` generated shaders. |
| `TBLOCK ...`, `block ...`, `exit ...`, `odd ...`, `links ...`, `cross ...`, `stale ...`, `interpreted ...`, `jit: ...` (`TRACE`, `TRACEPAGE`, `TRACEPROC`, `JIT_HIST`, `-s`) | Translator diagnostics (see JIT section). | Diagnostic only. |
