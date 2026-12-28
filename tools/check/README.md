# Windows test checklist (`tools/check/`)

The scripts a build must pass before a release. Their images are in a test folder (`~/Library/Caches/superfast-test`). They boot a disposable copy of Windows, drive it over
the control fifo (`src/control.c`: `shot`, `key`, `type`, `point`, `where`, `size`, `quit`),
and read the results from the guest's COM1 output and from screenshots.

## Every system with one command

```sh
make build/superfast
sh tools/check/all.sh build/superfast                       # Windows 10, 11 and 7, Ubuntu, Fedora, Haiku
sh tools/check/all.sh --only "ubuntu haiku" build/superfast # some of them
sh tools/check/all.sh --gfx build/superfast                 # with the 3D steps on Windows
sh tools/check/all.sh --more build/superfast                # what the checklists leave out (extra.sh)
sh tools/check/suspend-disk.sh build/superfast                # Ubuntu, suspended while it writes to a second disk
```

In a git worktree, first copy `build/ovmf-x86_64-code.fd`, `build/edk2-x86_64-code-cumpute.fd` and `build/driver.iso` from the
main checkout. Without them `make` takes QEMU's firmware, which stops Windows 7 with `BlInitializeLibrary failed 0xc0000225`.

It runs two machines at a time and ends with a table: the system, PASS, FAIL or NOT CHECKED, the time, and the steps that
failed. The exit status is 0 only when everything asked for passed (1: something failed, 3: something was not checked).
The images are `$SF/keep/{w10d6,w11s,w7base,ubuntu,fedora,haiku}.{img,fd}`; a missing one is reported as NOT CHECKED.
Logs: `$SF/build/all/SYSTEM.log`. The copies are deleted afterwards (`KEEP=1` keeps them).

`desk.sh ubuntu|fedora|haiku BINARY` is the checklist for one Linux (GNOME) or Haiku image. The image must sign in by itself
and have the current guest tools. It checks: boot and the guest tools, typing in a terminal, ten web fetches, 20 MB each way
through the shared folder with checksums (Linux), failed services (Linux), text pasted from the Mac and copied to it, a file
dropped on the window, three window sizes, the pointer's position, a tone played in the guest and looked for in the emulator's
output, and a clean shutdown. `desk-guest.sh` is the part that runs inside.

`extra.sh win10|win11|win7|ubuntu|fedora|haiku BINARY` checks what those leave out, in about five minutes: pictures, files and
folders on the clipboard both ways, a file dragged out of the window, 30 reads of the shared folder and an
open folder window following it (Windows and Linux), a sound Windows plays, and suspend and resume, with the clipboard and network
working afterwards. It uses the guest tools of this tree: `build/driver.iso` on Windows, `tools/linux` on Linux, but on Haiku
those in the image. Run it after changes to the guest tools, `src/dav.c`, `src/net.c`, `src/window.m` or `src/suspend.c`.
Its parts that run inside are `extra.ps1`, `extra-guest.sh` and `extra-haiku.cpp`. Still not checked by any script: USB
devices, and Windows XP.

## Rules (in every script)

- **Never run these while a machine you use is running.** Every script refuses to start if this matches:

  ```sh
  pgrep -qf "^win(11)?/superfast |Cumpute.app/Contents/MacOS/superfast"
  ```

  Check it yourself before running anything: test VMs compete with it for the Mac.
- **Always muted.** `run.sh` starts the VM with `HDA_MUTE=1`, so a test VM never plays through
  the Mac's speakers.
- **Disposable copies only.** `run.sh` clones `IMG` to `$SF/win/NAME.img` and `VARS` to
  `$SF/win/NAME.fd`, and deletes those two files the next time it runs with the same `NAME`.
  Never point `IMG`/`VARS` at a disk you care about.
  `REUSE=1` starts an existing `win/NAME.{img,fd}` copy again without cloning or deleting it
  (used by all three resume checks to resume the same disk).
- Do not boot Windows just to test these scripts casually; they are long (boot waits are baked in).

## Variables: every path comes from these

| Variable | Default | Meaning |
|----------|---------|---------|
| `SF` | `~/Library/Caches/superfast-test` | Test folder holding `keep/` images and CDs; `run.sh` creates `win/` and `build/` inside it if missing. |
| `IMG` | per script, below | Disk image to clone. Relative paths are relative to `$SF`. |
| `VARS` | per script, below | Firmware variables file to clone. Relative paths are relative to `$SF`. |
| `CD` | `$SF/bench.iso` (`run.sh`), `$SF/game.iso` (`gload.sh`) | CD image attached with `-c`. |
| `FIRMWARE` | `/opt/homebrew/share/qemu` | Firmware folder; `run.sh` uses `$FIRMWARE/edk2-x86_64-code.fd` (as in `windows.sh`). |
| `P`, `M`, `W` | `4`, `4096` (`run.sh` defaults) | Extra VM args, as before: cores, MB, and flags such as `-n` (network) or `-a` (sound). Callers set `M=8192` and `W`. |
| `EXTRA` | unset | `VAR=VALUE ...` words (space-separated, unquoted expansion) added to the emulator's environment by `run.sh`, e.g. `EXTRA='HPET=1'`. `check.sh` passes it to every VM it starts (initial boot, suspend/hibernate resumes, and the `gload.sh` step) and prints it at the top of its output and in the summary line. Unset/empty leaves the defaults unchanged; `run.sh`'s fixed `HDA_MUTE=1 Q35_LOG=1 SF_LOG=1` are set after it, so they still win. |
| `BRIGHT` | unset | Optional external brightness helper for `gload.sh` (`python3 $BRIGHT FILE.ppm` prints one number). Without it, `gload.sh` computes the mean pixel byte itself. |
| `STAMP` | `$SF/stamp.py`, else `tools/perf/stamp.py` | `run.sh` pipes COM1 output through this to make `build/NAME.marks`. |

Defaults for `IMG`/`VARS`: `check.sh` and `snd.sh` use `$SF/keep/w11s.img` + `$SF/keep/w11s.fd`
(Windows 11 with the 3D driver); `gload.sh` uses `$SF/keep/g12.img` + `$SF/keep/g12.fd`;
`run.sh` on its own uses `$SF/keep/audit.img` + `$SF/keep/audit.fd`. Override any of them, e.g.:

```sh
SF=$HOME/Library/Caches/superfast-test IMG=$HOME/Library/Caches/superfast-test/keep/my.img VARS=$HOME/Library/Caches/superfast-test/keep/my.fd sh tools/check/check.sh build/superfast
```

A relative `BINARY` is resolved against the directory you run the script from, before it
`cd`s to `$SF`, so `sh tools/check/check.sh build/superfast` works from the repo root.

## How to run

```sh
make build/superfast
sh tools/check/check.sh build/superfast     # the whole checklist, then Lil Gator via gload.sh
EXTRA='HPET=1' sh tools/check/check.sh build/superfast  # same whole checklist, with HPET=1 in every VM's environment
sh tools/check/check.sh --cd --suspend build/superfast  # also the optional CD swap and suspend/resume steps
sh tools/check/check.sh --hibernate build/superfast   # ACPI S4 on the test copy
sh tools/check/check.sh --suspend3d build/superfast   # standalone 3D restore check
sh tools/check/snd.sh s1 build/superfast    # sound-only run, NAME=s1
sh tools/check/gload.sh g1 build/superfast  # Lil Gator title timing only, NAME=g1
sh tools/check/run.sh NAME build/superfast  # just boot a copy; drive it via $SF/build/NAME.ctl
```

Logs and screenshots land in `$SF/build/NAME.{raw,txt,marks,ppm,exit}` (`raw` is COM1 output,
notably `netok200`/`sndok`; `txt` is the emulator log, e.g. mouse `pointer` lines and
sound trouble lines; `exit` is the emulator's exit status, written when it exits). Drive a `run.sh` VM by writing one control line at a time to
`$SF/build/NAME.ctl`, e.g. `echo 'shot build/x.ppm' > $SF/build/NAME.ctl` (`shot` paths
are relative to `$SF`, the VM's working directory).

## What each check does

`check.sh [--cd] [--suspend | --hibernate] BINARY` (boots the Windows 11 copy with `-n`, 8192 MB, then prints one
`PASS`/`FAIL` line per check and `ALL PASS` or `SOMETHING FAILED`):

1. **boot** — desktop screenshot is non-empty 95 s after start.
2. **keyboard** — Win+R, `cmd /c echo kbok>COM1`; passes when `kbok` appears in COM1 output.
3. **network** — 20 `curl` fetches of `http://www.msftconnecttest.com/connecttest.txt`;
   passes when `netok200` appears 20 times. See the fix note below.
4. **mouse** — `point X Y` then `where` at (500,300), (100,600), (900,50); the reported
   pointer must be within 2 px each time.
5. **pointer** — pointer following at frame rate: a priming `point 188 295`, then 120 targets
   (`point X Y`, `where` after each) paced at ~60 Hz (`sleep 0.016` between frames) along
   (200,300)…(908,595), twice. Windows reports the previous frame's position, so each
   `pointer X Y` reply is compared with the target one frame earlier (the priming reply is
   not scored, but gives the first sweep reply a previous target). The step waits up to 5 s
   for all 121 replies, then prints the mean error and how many replies were within 4 px
   (Manhattan error |dx|+|dy| ≤ 4). PASS needs all 120 scored replies and at least 90%
   (108) of them within 4 px, e.g. `pointer (mean error 0.4 px, 118 of 120 within 4 px of
   previous target): PASS`.
6. **resize** — `size` 1600x900, 1000x700, 1280x800; each screenshot header must match.
7. **sound** — PowerShell lists an `AudioEndpoint` with status OK and writes `sndok` to COM1.
8. **3D: Solitaire** — launches Solitaire, waits 45 s, and requires the sampled window area
   to be dark (mean < 120; it is white while loading), i.e. the 3D driver is drawing.
9. **3D (Lil Gator)** — `gload.sh ckg BINARY` must print a `title after … s` line.

Optional steps (not run by default):

- `--cd` — **CD swap**: builds a small ISO with `hdiutil makehybrid` containing
  `second.txt` (label `SFCD`, contents `cd-swap-ok`), sends `cd insert PATH`, runs
  `vol d:` and `type d:\second.txt` to COM1 through Run, requires the label and
  contents in `.raw`, then sends `cd eject`.
- `--suspend` — reads `net statistics workstation`'s `Statistics since` line to COM1,
  starts a `cmd` loop that writes `sftickN` and `time /t` to COM1 every second, then
  repeats three times: sends `suspend FILE` to the FIFO, requires exit status 5 and
  a non-empty `FILE`, restarts the same disk copy (`REUSE=1`) with the same options
  plus `-r FILE`, requires at least two new `sftick` lines whose counter continues
  above the last one before suspending, and requires `Statistics since` to match the
  value from before the first suspend.
- `--hibernate` — reads the same boot time, then
  writes `sleep` to the FIFO and waits for the emulator to exit 4 (hibernated), restarts
  the same disk copy (`REUSE=1`), then requires `Statistics since` after resume to match
  the one from before the suspend.

`check.sh --suspend3d BINARY` runs separately. It starts Solitaire, requires a nonempty
snapshot and exit 5, then restores the same disk with `-r`. Screenshots must show
continued drawing and a visible change when Win+R opens the Run dialog.

`gload.sh NAME BINARY` — boots the Lil Gator copy (8192 MB), types the game exe path from
Run, then screenshots once a second (up to 120): once it has seen a dark loading screen
(mean < 40) followed by a bright one (mean > 120) it prints `NAME title after X.X s` and quits.

`snd.sh NAME BINARY` — boots with `-a` (sound), loops `C:\Windows\Media\Ring05.wav` from a
hidden PowerShell, counts `holes`/`dropouts` lines in the emulator log, launches Solitaire
for 30 s, counts again, and prints both counts plus the last trouble lines.

`run.sh NAME BINARY...` — the building block the others use. Clones `IMG`/`VARS` into
`$SF/win/NAME.{img,fd}` (unless `REUSE=1`, which reuses the existing copy and errors if
it is missing), makes the fifo `$SF/build/NAME.ctl`, and runs the VM muted
(`HDA_MUTE=1 Q35_LOG=1 SF_LOG=1`) with stderr to `build/NAME.txt` and COM1 output
tee'd to `build/NAME.raw` (and through `stamp.py` to `build/NAME.marks`). The VM's exit
status goes to `build/NAME.exit` and is also `run.sh`'s exit status.
`BINARY` may carry flags (`run.sh NAME "build/superfast -n"` also works).
`EXTRA='VAR=VALUE ...'` adds those words to the VM's environment (before the fixed
assignments above, so `HDA_MUTE=1` and friends still win).

## Network step fix

The old step typed one long `cmd /c "echo netgo>COM1&(for /l %i … curl …)>COM1&echo
netdone>COM1"` line into Win+R, waited, and counted `netok200`. In a fresh copy it
reported 0 of 20 on every build even though the same loop typed by hand at a Windows
command prompt printed 20 of 20, so the loop and the network were fine and the
delivery was not. (The previous attempt at a fix here blamed timing — settling
delays, markers, retries — but the markers never arrived either, which timing
cannot explain: retries of a line cmd rejects never help.)

The cause is cmd's percent expansion in a `cmd /c "..."` command line: the `%` of
the FOR variable `%i` pairs with the `%` of curl's `%{http_code}` as one
environment variable name, `i in (1,1,20) do @curl … netok`, and expansion of an
undefined name deletes everything between the two `%`s. What remains is a FOR
syntax error, so the loop never runs — not even the `netgo`/`netdone` markers
reach COM1. At an interactive prompt the parser instead treats `%i` as the FOR
variable, which is why the hand-typed loop works.

`check.sh` now:

- opens an interactive `cmd.exe` from the Run box (Win+R, `cmd.exe`, Enter,
  settle; spelled out so the Run box's history cannot autocomplete it back into
  the keyboard step's `cmd /c …` line), and types the loop there with no `cmd /c`
  wrapper and no outer quotes, exactly as typed by hand; the loop itself is
  unchanged and still brackets the curl loop with `echo netgo>COM1` /
  `echo netdone>COM1` markers;
- retries (Esc, reopen `cmd.exe`, retype) up to 3 times when no new `netgo` (or
  `netok200`) arrives within 30 s, polling every 2 s as the sound step does;
- once the loop is known to be running, waits up to 180 s, polling every 2 s, until
  20 `netok200` arrive or `netdone` says the loop finished, then closes the prompt
  with `exit`. A finished loop with fewer than 20 (`netdone` seen) is reported as
  `FAIL` with the count — it is not retried into a pass.

## avx.sh

`sh tools/check/avx.sh BINARY` runs `avxwin.c` in test copies of Windows 11, without `SF_AVX`, with 1 and with 2. It needs
`x86_64-w64-mingw32-gcc`. Run it after changes to AVX.

## Programs that use AVX2 by themselves

`sh tools/check/avxapps.sh "win11 win10 ubuntu fedora" build/superfast` starts two test copies of each system side by side, one
without AVX and one with `SF_AVX=2`, and compares what programs answer and how long they take: Firefox and Edge (JavaScript,
WebAssembly, pictures, sound, and AV1, VP9 and H.264 video, frame by frame), OpenSSL, compression, text tools and the C library.
`avxapps/compare.py` prints a line for each. `same` is byte for byte; `near` is a rounding apart, which programs may be, as they use
other formulas with AVX2; `WRONG` needs a look. `HIST=1` also logs the most frequent
interpreted instructions; its counters slow Linux down, so do not compare times with it. The clips are made with ffmpeg the first time.
