# Control commands

For firmware and bare Mach-O guests, `superfast` reads commands on stdin, one per line (`src/control.c`,
`control_loop`); with `-k` (a Linux kernel) stdin is guest serial instead, so this channel is unavailable there.
`windows.sh` connects stdin to the fifo `build/ctl` (or `build/ctl-<VM>` for another machine), and the Essplode
app connects `MACHINE/ctl`. From another shell:

    echo 'shot desktop.ppm' > build/ctl
    printf 'type hello\nwait 1\nkey 1c\n' > build/ctl   # type, wait a second, press Enter

    printf 'cd insert /Users/Shared/My Disc.iso\n' > build/ctl
    echo 'cd eject' > build/ctl
    echo 'cd2 eject' > build/ctl

COM1 serial output goes to `MACHINE/serial.txt` under the app, never into `ctl`: guest serial output must not be
fed back as commands.

Most commands print nothing; what they report goes to stderr, which is the emulator log (`build/windows.log`
under `windows.sh`, `MACHINE/log.txt` under the app). Sending `help` prints the one-line list in `src/control.c`
to stderr. `tests/check_help.sh` keeps this page, that list and the dispatcher in sync.

The command word is separated from its arguments by the first space, and commands are case-sensitive. Lines are
newline-terminated and at most 2047 bytes are kept (the rest of a longer line is dropped). Unknown and empty
lines are silently ignored. Arguments are parsed loosely: missing or invalid numbers usually count as 0, except
where an entry below notes a default or an error. Path arguments (`suspend`, `cd insert`, `drop`, `sound`,
`shot`) are the rest of the line, including spaces, taken relative to the emulator's working directory unless
absolute; no quoting is needed or removed. In the examples the fifo is `build/ctl`; substitute `build/ctl-<VM>`
or `MACHINE/ctl` as appropriate.


## Commands

In the order the `help` text prints them. Each entry gives the arguments, the output (to stderr, the log, unless
it says a file or nothing), and an example.

### `suspend FILE`
- **Arguments:** `FILE`, the rest of the line (it may contain spaces), is required. It must be a new path or an existing snapshot; an unrelated existing file, and the disk, variables, firmware and CD images themselves, are refused. The machine is frozen and (for a firmware guest) the disk and variables flushed before the snapshot is saved.
- **Output:** On success, prints `suspended to FILE` to stderr and the process exits with status 5. On failure it prints `suspend: ...` (machine busy, no file given, refusing to replace `FILE`, guest serial transfer busy, or CPUs did not stop) or `suspend failed: FILE (check path, disk and free space)` to stderr, and the machine keeps running.
- **Example:** `echo 'suspend /absolute/path/session.snap' > build/ctl`

### `help`
- **Arguments:** None. Any trailing text is ignored.
- **Output:** Prints the command list (one line per command, two for each optical drive) to stderr.
- **Example:** `echo help > build/ctl`

### `watch NAME MS`
- **Arguments:** `NAME` is a one-word label of at most 31 characters; `MS` is the watch length in milliseconds, default 1000 if omitted or invalid.
- **Output:** Nothing immediately. It starts the watcher thread, which snapshots the display and, from just after the `watch` line is read (after a short baseline snapshot), records the time of every changed picture for `MS` ms. Send `watch` before the input being timed, and `lat` after it. `lat` is what prints the report.
- **Example:** `printf 'watch k 1000\nkey 25\nlat\n' > build/ctl`

### `lat`
- **Arguments:** None.
- **Output:** Waits for the `watch` watcher to finish, then the watcher prints one line to stderr, `LAT NAME n pictures, at ms: t t ...`: the watch name, how many pictures changed, and their times as whole milliseconds since the watch started. Only meaningful after a `watch`.
- **Example:** `printf 'watch k 1000\nkey 25\nlat\n' > build/ctl`

### `drag DX DY N`
- **Arguments:** `DX`, `DY` and `N`, integers defaulting to 0. `DY` positive is down.
- **Output:** Nothing. On its own thread it holds the left mouse button, makes `N` relative moves of `DX,DY` 8 ms apart (negating both every 30 moves, so it drags back and forth rather than to a point), then releases the button. Later commands run while it is still going.
- **Example:** `echo 'drag 5 0 60' > build/ctl`

### `sound FILE`
- **Arguments:** `FILE`, the rest of the line, relative to the emulator's working directory unless absolute.
- **Output:** Writes the last 60 s sent to the Mac's sound output (or less if less has played: just a WAV header if nothing has played yet) to `FILE` as a WAV file (48 kHz, 16-bit stereo), and prints `sound: saved the last N s to FILE` to stderr. If `FILE` cannot be opened, nothing is written and no message is printed.
- **Example:** `echo 'sound last-minute.wav' > build/ctl`

### `front`
- **Arguments:** None. Puts the machine's window in front of other apps' windows without taking the keyboard. A minimized or full-screen window stays as it is. Essplode sends it to every running machine when it is opened again.
- **Output:** Nothing.
- **Example:** `echo front > build/ctl`

### `show`
- **Arguments:** None. Opens the machine's window if it has not opened yet, else brings it forward (out of the Dock too), and gives it the keyboard. With `SF_INSIDE=1` a machine starts without opening its window; Essplode does that while a system is being installed, and shows the screen in its own window. A click on the machine's Dock icon and switching to it with Command-Tab open it as well.
- **Output:** Nothing.
- **Example:** `echo show > build/ctl`

### `capture on|off`
- **Arguments:** `on` locks the Mac's mouse and keyboard to the machine's window, as a click there does while the machine has no pointer of its own. If no guest tools run then, the window lets go by itself once they do. `off` lets go.
- **Output:** Nothing.
- **Example:** `echo capture off > build/ctl`

### `mute on|off`
- **Arguments:** `on` silences the Mac's sound output and `off` restores it. The flag is the same as the Devices > Mute Sound menu item; `HDA_MUTE=1` starts muted.
- **Output:** Nothing. Other arguments print `usage: mute on|off` to stderr. The guest's DMA, timing and the samples saved by `sound` are unchanged; only what reaches the Mac's output is zeroed.
- **Example:** `echo 'mute on' > build/ctl`

### `shot FILE.ppm`
- **Arguments:** `FILE`, the rest of the line, relative to the emulator's working directory unless absolute.
- **Output:** Writes the display to `FILE` as a binary PPM (`P6`, RGB bytes, top row first), preferring the Metal snapshot (the 3D driver's picture, at GPU size) and falling back to the framebuffer. On success it prints `screen WxH` to stderr. If the display is off it prints `the display is off` to stderr and writes nothing; a file-open error is reported with `perror`-style `FILE: ...` on stderr.
- **Example:** `echo 'shot desktop.ppm' > build/ctl`

### `key CODE...`
- **Arguments:** Zero or more PS/2 set-1 scan codes in hex, separated by spaces (`1c` is Enter, `39` is space). A plain `CODE` is a tap: down for 20 ms, up, then 20 ms more. `+CODE` holds the key down and `-CODE` releases it (20 ms after each), so chords are possible. A code with the `0x100` bit (`1xx`, for example `148`, the up arrow) is sent with the E0 prefix.
- **Output:** Nothing to stderr. The keys are sent to the guest and the control thread is busy for about 40 ms per plain code (20 ms per signed one), so later commands wait.
- **Example:** `printf 'key +2a 1e -2a\n' > build/ctl`  # Shift-a

### `type TEXT`
- **Arguments:** `TEXT`, the rest of the line, typed as keystrokes on a US keyboard layout: letters, digits, common punctuation and space, with the left Shift held around shifted characters. Characters with no mapping are skipped; `?` comes out as a shifted `/`.
- **Output:** Nothing to stderr. Each keystroke takes about 40 ms, like a `key` tap, and the control thread is busy until the text is sent.
- **Example:** `echo 'type hello' > build/ctl`

### `mouse DX DY BUTTONS`
- **Arguments:** `DX`, `DY` and `BUTTONS`, integers defaulting to 0. The move is relative in PS/2 counts (guest acceleration affects pixel travel); `DY` positive is down (towards the bottom of the screen). `BUTTONS` is a bitmask sent to the PS/2 mouse as it stands: 1 is the left button, 2 the right, 4 the middle. There is no wheel control command; for an absolute target use `point` instead.
- **Output:** Nothing.
- **Example:** `echo 'mouse 10 5 1' > build/ctl`  # right and down, left button held

### `wait SECONDS`
- **Arguments:** `SECONDS`, a number of seconds, fractions allowed (`0.25`); missing or invalid counts as 0.
- **Output:** Nothing. The control thread sleeps, so the next command is not read until the wait is over.
- **Example:** `echo 'wait 0.25' > build/ctl`

### `regs`
- **Arguments:** None. Any trailing text is ignored.
- **Output:** Prints one line per CPU to stderr: `rip <hex> cpl <n> mode <n> rflags <hex> cr3 <hex> halted <0|1>, <n> interpreted, <n> exceptions`.
- **Example:** `echo regs > build/ctl`

### `mem VA [N]`
- **Arguments:** `VA`, a hex virtual address, and `N`, an optional byte count **in hex**, default 64 (0 also means 64).
- **Output:** Dumps the bytes to stderr through the first CPU's current page tables, 16 bytes per line prefixed with the address. A byte that does not translate, or is not in RAM, prints as `??`. The guest keeps running while this reads, so a busy guest may move under it.
- **Example:** `echo 'mem 1000 40' > build/ctl`  # 0x40 = 64 bytes at hex VA 1000

### `code`
- **Arguments:** None. Any trailing text is ignored.
- **Output:** Prints to stderr: the first CPU's registers `r0`–`r15`, then 128 bytes starting at `rip-64` and 2048 bytes starting at `rsp` (in the `mem` dump format), then the interrupt controllers (the I/O APIC pins and the PIC masks).
- **Example:** `echo code > build/ctl`

### `size W H [PERCENT]`
- **Arguments:** `W` and `H`, integers defaulting to 0. `W` is rounded down to a multiple of 8 and `H` down to an even number, then both are clamped to 800x600..4096x2304. With our Windows driver they are also made to fit its screen memory, keeping the shape: 3840x2160 pixels in all from driver 2.0.0.7, about 3.4 million before. `PERCENT` (100) is 200 for a window on a Retina screen; Windows takes its scale from it.
- **Output:** Nothing normally (a change at verbose level 2 logs `display: the window asks for WxH ...`). It acts as if the Mac window had that size: our Windows driver is told a monitor of that size and replugs it, so Windows takes it as a new monitor. It does not resize the actual window, and without our driver loaded the change has no visible effect in the guest. Asking for the size already in effect is a no-op.
- **Example:** `echo 'size 1600 900' > build/ctl`

### `point X Y`
- **Arguments:** `X`, `Y` in screen pixels (integers; `Y` defaults to 0, and no arguments at all counts as `point -1`).
- **Output:** Nothing. Targets `X,Y` in screen pixels. Guest tools take priority: `SetCursorPos` over COM2 places the hotspot there (add the hotspot offset to the picture origin reported by `where` when comparing). Otherwise, when xHCI is enabled with the virtual tablet (default on with `XHCI=1`; `SF_TABLET=0` turns it off) and the guest has configured its HID interrupt endpoint, sends an absolute USB HID report scaled to the current scanout. Otherwise each frame nudges the picture origin by counts sized from the gain learned from the last nudges (0.85 of the gap at that gain, at most 200 counts), stopping when it is within 1 px of the target or stuck (three waits with no movement). Any negative `X` (for example `point -1`) stops steering.
- **Example:** `echo 'point 100 200' > build/ctl`

### `share list`
- **Arguments:** None.
- **Output:** One stderr line per active folder, `share: NAME` followed by a tab and the resolved Mac path, or `share: none`. Names include any suffix for collisions. A single folder has a name here even though its contents appear directly at Z:\.
- **Example:** `echo 'share list' > build/ctl`

### `share add PATH`
- **Arguments:** An existing Mac directory. The rest of the line is the path, including spaces. Symlinks are resolved. Duplicate paths, /, drop staging and its ancestors and descendants, colons and additions beyond eight active shares are refused.
- **Output:** Errors on stderr. The next DAV request sees the change, including on a reused connection. With multiple shares, Z:\ lists one folder per name. Essplode sets `SF_SETTINGS` to machine.json so successful edits persist. A missing or unreadable settings file produces a warning and the change lasts for this run only.
- **Example:** `echo 'share add /Users/Shared/My Docs' > build/ctl`

### `share remove NAME`
- **Arguments:** The name from `share list`, case-insensitive, including spaces. Check the list again after removal as suffixes can change.
- **Output:** Errors on stderr. Revokes access on subsequent requests without deleting Mac files. Requests already in progress can finish. Persistence follows `share add`.
- **Example:** `echo 'share remove My Docs' > build/ctl`

### `drop X Y PATH`
- **Arguments:** `X`, `Y`, integers from 0 to 65535 across the window, and `PATH`, a single host path (the rest of the line, so it may contain spaces). At least `X`, `Y` and a non-empty `PATH` are required; anything less is silently ignored.
- **Output:** Nothing. The emulator stages a copy of `PATH` and hands it to the guest tools as if it had been dropped on the window at `X,Y`; Windows copies it to the Explorer folder there, else the Desktop. If the file cannot be staged nothing is sent and no message is printed. The command is ignored entirely when drag and drop is turned off (`SF_DROP=0` / `--no-drop`).
- **Example:** `echo 'drop 32768 32768 /Users/Shared/hello.txt' > build/ctl`  # center of the window

### `dragout X Y DIR`
- **Arguments:** `X`, `Y` in screen pixels, on a file in the guest, and `DIR`, an existing Mac folder (the rest of the line).
- **Output:** One line on stderr, `control: dragout: N items: RESULT`, where `RESULT` is `copied`, `the guest did not answer`, `the guest gave up`, `timed out` or `cannot copy`. For tests: it does what a drag with the Mac's mouse from there to the Finder does to the guest (press, move to the right edge, wait for the guest tools to name the files, release), then puts the files in `DIR`. It needs a window (`-w`), drag and drop on, and absolute pointer placement (guest tools or the USB tablet).
- **Example:** `echo 'dragout 40 60 /Users/Shared/out' > build/ctl`

### `where`
- **Arguments:** None. Any trailing text is ignored.
- **Output:** Prints two lines to stderr: `pointer X Y` (where `X,Y` is the pointer's tip when the display driver tells where it is in the picture (virtio-gpu, Windows 7), else the top-left of the guest's pointer picture, or `-1 0` when none or guest-drawn) and `route tools|tablet|relative` (the active pointer routing mode). `hotspot HX HY` at the end of the route line is how far the tip is from that corner, from the guest tools, or 0 0: under a text pointer Windows gives the tip until the mouse moves again, then the corner.
- **Example:** `echo where > build/ctl`

### `status`
- **Arguments:** None. Any trailing text is ignored.
- **Output:** Prints exactly one JSON line to stderr, for example `{"cpus": 4, "memory_mib": 8192, "uptime_s": 12, "display": "1920x1080", "cd": "/path/disc.iso", "disk_read_bytes": 1048576, "disk_write_bytes": 512, "audio": "on", "net": "on", "trim_mb": 0.0, "suspended": null}`. Paths are JSON-escaped strings or `null`. `cpus` is `-p`, `memory_mib` is the guest RAM in MiB (low plus high, `-m`), and `uptime_s` is whole seconds since the machine started. `display` is the guest display size as `WxH` (`null` when off or absent), `cd` is the first CD drive's image path (`null` when empty; other optical paths are omitted), `audio` and `net` are `"on"` when the device is present (`-a`/`-n` on a firmware machine) else `"off"` (`HDA_MUTE=1` only turns host volume down), `trim_mb` is how many MB the guest's TRIM commands have punched out of the disk images since start, and `suspended` is the file resumed from (`-r FILE`) or `null` on a fresh boot.
- **Example:** `echo status > build/ctl`

The integer totals `disk_read_bytes` and `disk_write_bytes` count completed guest data transfers across all disks and optical drives. They survive suspend/resume and exclude metadata, flushes, failed commands and TRIM. They are available even with the light off. Set `SF_DISKLIGHT=1` for a title-bar dot with blue reads and orange writes (writes take precedence). Hover for decimal MB/s.

### `usb list | usb attac`
- **Arguments:** The subcommand `list`; `attach VID:PID` or `attach LOCATION` (hexadecimal); `detach ID` (the hexadecimal location printed on attach). Requires `XHCI=1` for `list`, which shows Mac USB locations and VID:PID pairs; attach takes one uniquely selected device and gives the guest raw write access; detach disconnects it, so eject guest storage first. See [USB ownership and risks](USB.md).
- **Output:** Device selections, the list and errors on stderr.
- **Example:** `echo 'usb list' > build/ctl`

### `pad 1-4 off | pad 1-`
- **Arguments:** The controller's number, then `off` (unplug it) or the buttons held, joined with `+` (`a b x y lb rb l3 r3 up down left right start back guide`, or `none`), then optionally the sticks `LX LY RX RY` (-32768 to 32767, up is positive) and the triggers `LT RT` (0 to 255). Requires `XHCI=1` or `UHCI=1`. The state stays until the next command; a real controller in that place overrides it.
- **Output:** Whether the guest has a driver on that controller, on stderr.
- **Example:** `echo 'pad 1 a+up 0 32767' > build/ctl`

The primary drive on AHCI port 1 takes `-c PATH` or `CD=PATH` (`-c` wins). Set nonempty `CD2`, `CD3` and `CD4` paths independently at launch to attach drives on ports 2, 5 and 6. Disk ports remain 0, 3 and 4. An absent drive returns a device error on insert or eject. Eject leaves the drive connected. Essplode reads `cd3` and `cd4` from machine.json, resolving relative paths from the machine folder.

### `cd insert PATH`
- **Arguments:** The subcommand `insert`, then `PATH`, the rest of the line including spaces (use an absolute host path without quotes). `PATH` must be a regular file of at least 2048 bytes; it is opened read-only and replaces the first CD drive's image. Other drives are unaffected.
- **Output:** Nothing on success. On an open or validation error it prints `cd insert PATH: <error>` to stderr and leaves the current disc in place.
- **Example:** `echo 'cd insert /Users/Shared/My Disc.iso' > build/ctl`

### `cd eject`
- **Arguments:** The subcommand `eject`, exactly, with nothing after it. Empties the first CD drive; the drive stays connected.
- **Output:** Nothing on success (including when the drive is already empty). A device error prints `cd eject: <error>` to stderr. Any other `cd` form (`cd`, `cd foo`, `cd insert` with no path, `cd eject extra`) prints `usage: cd insert PATH or cd eject` to stderr and changes nothing.
- **Example:** `echo 'cd eject' > build/ctl`

### `net on | net off`
- **Arguments:** `on` plugs in the network cable and `off` unplugs it (also toggled by the Devices menu's Network Connected item). This clears or sets the NIC's link status (`STATUS.LU`) and raises the link-status-change interrupt (`ICR.LSC`).
- **Output:** Nothing. While down, transmitted frames are dropped and none are delivered.
- **Example:** `echo 'net off' > build/ctl`
### `cd2 insert PATH`
- **Arguments:** The subcommand `insert`, then `PATH`, the rest of the line including spaces (use an absolute host path without quotes). `PATH` must be a regular file of at least 2048 bytes; it is opened read-only and replaces the second CD drive's image (the controller's third AHCI port, present when the machine starts with `CD2` set). The first CD drive is not touched.
- **Output:** Nothing on success. On an open or validation error it prints `cd2 insert PATH: <error>` to stderr and leaves the current disc in place.
- **Example:** `echo 'cd2 insert /Users/Shared/My Disc.iso' > build/ctl`

### `cd2 eject`
- **Arguments:** The subcommand `eject`, exactly, with nothing after it. Empties the second CD drive; the drive stays connected.
- **Output:** Nothing on success (including when the drive is already empty). A device error prints `cd2 eject: <error>` to stderr. Any other `cd2` form (`cd2`, `cd2 foo`, `cd2 insert` with no path, `cd2 eject extra`) prints `usage: cd2 insert PATH or cd2 eject` to stderr and changes nothing.
- **Example:** `echo 'cd2 eject' > build/ctl`

### `cd3 insert PATH`
- **Arguments:** Insert a read-only image in the third drive configured by `CD3`. Give an unquoted path to a regular file of at least 2048 bytes. Spaces are allowed.
- **Output:** Silent on success. An error prints `cd3 insert PATH: <error>` and keeps the current disc.
- **Example:** `echo 'cd3 insert /Users/Shared/Disc 3.iso' > build/ctl`

### `cd3 eject`
- **Arguments:** Eject the third disc with no further arguments.
- **Output:** Silent on success, including an empty tray. Errors print `cd3 eject: <error>`. Invalid syntax prints `usage: cd3 insert PATH or cd3 eject`.
- **Example:** `echo 'cd3 eject' > build/ctl`

### `cd4 insert PATH`
- **Arguments:** Insert a read-only image in the fourth drive configured by `CD4`. Give an unquoted path to a regular file of at least 2048 bytes. Spaces are allowed.
- **Output:** Silent on success. An error prints `cd4 insert PATH: <error>` and keeps the current disc.
- **Example:** `echo 'cd4 insert /Users/Shared/Disc 4.iso' > build/ctl`

### `cd4 eject`
- **Arguments:** Eject the fourth disc with no further arguments.
- **Output:** Silent on success, including an empty tray. Errors print `cd4 eject: <error>`. Invalid syntax prints `usage: cd4 insert PATH or cd4 eject`.
- **Example:** `echo 'cd4 eject' > build/ctl`

### `sleep`
- **Arguments:** None. Any trailing text is ignored.
- **Output:** Nothing. Presses the ACPI sleep button (the PM1 sleep-button bit raises the SCI); the guest decides what to do, which with our driver's setup is to hibernate. This is not `suspend`, which saves a snapshot (see below).
- **Example:** `echo sleep > build/ctl`

### `power`
- **Arguments:** None. Any trailing text is ignored.
- **Output:** Nothing. Presses the ACPI power button (the PM1 power-button bit raises the SCI); the guest decides what to do, which for Windows is to shut down as if from its Start menu. The emulator keeps running until the guest powers off.
- **Example:** `echo power > build/ctl`

### `quit`
- **Arguments:** None. Any trailing text is ignored.
- **Output:** Nothing. Stops the emulator now (`pc_stop(0)`): every CPU halts and the process exits with status 0 and its state unsaved (no snapshot). It does not ask the guest to shut down; use `power` for a clean shutdown.
- **Example:** `echo quit > build/ctl`

## Suspending and resuming

Send `echo 'suspend /absolute/path/session.snap' > build/ctl` and wait for exit status 5.
The standalone guest window uses the disk path with `.suspend` appended. Essplode sets
`CUMPUTE_SUSPEND_FILE` to the machine's `suspend.sfs` so both Suspend buttons target the same file.
Only a successful restore of that exact managed path consumes it. Standalone `-r` keeps the input file.
A failed save reports the error on stderr and leaves the machine running.
Start a fresh `build/superfast` process with the original options and `-r /absolute/path/session.snap`
before any positional image. Resume is explicit. Keep the disk, variables, firmware, CDs and options
unchanged. Booting the disk normally can invalidate the checkpoint. Protect the file like the guest's
memory, and only load trusted files.

This is emulator suspend. The separate `sleep` command still presses the ACPI sleep button, and `power` and
`quit` are the other two ways to end a machine: `power` asks the guest to shut down, `sleep` asks it to sleep
or hibernate, and `quit` stops the emulator at once without asking.
See [SUSPEND.md](SUSPEND.md) for the snapshot format, clock rebasing, restore refusals and tests.

## Timing and live state

Most commands run on the control thread, so anything that takes time there (`key`, `type`, `wait`, `lat`, and the
`regs`/`mem`/`code` dumps) delays later commands. `drag` and the `watch` watcher run on their own threads, so
later commands are read while they are still going. `regs`, `mem` and `code` read guest state while the CPUs keep
running, so a busy guest may move under them.
