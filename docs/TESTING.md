# Testing

Essplode has two layers of tests:

- **Host tests** (`make test`, ~60 s, no window, no Windows image): compiled C/Objective-C
  harnesses that link one real device or subsystem against a fake `CPU`, RAM and Q35 hooks.
  They run on the Mac and can use ASan/UBSan or the hypervisor directly.
- **Windows test-copy checks** (`tools/check/`): scripts that boot a disposable copy of
  Windows through the control fifo and inspect COM1 output, the emulator log and PPM
  screenshots. They are slow (minutes) and need the test folder `~/Library/Caches/superfast-test` with the
  `keep/*.img` copies; see [tools/check/README.md](../tools/check/README.md).

`make` builds the emulator and the three test drivers (`build/check_jit`,
`build/check_interp`, `build/oracle`). `make test` builds and runs the host tests, including
`make app` and `check_app.sh`; it must finish with every test printing its `... OK` line and
no `FAIL`/`WRONG` lines. On a clean tree `make` takes about 6 s and `make test` about 60 s on
an M-series Mac; the timings below are from 2026-12-19 after `make`.

Never run the `tools/check/` scripts while a machine you use is running: they start test VMs
that compete for the Mac. Every script refuses to start if
`pgrep -qf "^win(11)?/superfast |Essplode.app/Contents/MacOS/superfast"` matches. They also
run every VM with `HDA_MUTE=1`, so test VMs never use the Mac's speakers. Use disposable
copies only; never point `IMG`/`VARS` at `win/disk.img` or `win/vars.fd`.

## Makefile test targets

Run one target directly by naming it (`make check_sm3`) or by building the binary once and
running it without `make`; the build rules use the target path as the output name.

| Target | Time | What it builds and checks | Run one alone |
|---|---:|---|---|
| `make` / `make all` | ~6 s clean | `build/superfast`, `build/check_jit`, `build/check_interp`, `build/oracle`. No tests run. | `make` |
| `make test` | ~59 s warm | Everything below: `test` prerequisites and the recipe's individual checks. | `make test` |
| `make test-gpu` | see note | GPU host tests: `build/check_gpu_device`, `build/check_gpu_pci` in `off`, `audio`, `gpu` and default modes, `MTL_DEBUG_LAYER=1 build/check_gpu`, and `build/tri.x86`. **Current state:** `build/check_gpu_pci` does not link, because its recipe links only `q35.o gpu.o snap.o` while `src/q35.c` now references `guest_pos*`, `host_ns`, `render_*` and `tick_thread`; build/run the other pieces individually. | `make test-gpu` |
| `make check_sm3` | ~0.25 s | SM3 shader compiler (`src/sm3.c`): arithmetic, legacy/modern DCL, results, fixed, bad and 100000 random mutations; compiles translated MSL with Metal. Exits 77 (skipped) when no Metal device. | `make check_sm3` (`build/check_sm3`) |
| `make check_geo` | ~0.17 s | Geometry and tessellation expansion (`src/geo.h`, `tess.h`, `render.m`): ten scenes, indexed/indirect draws, limit and binding checks, pixel comparisons against fixtures in `tests/geo/`. Exit 77 without Metal. | `make check_geo` (`build/check_geo`) |
| `make check_nine` | ~0.11 s | D3D9-flavoured renderer tests (`tests/check_nine.m`): 18 groups covering shader/state translation, samplers, formats, render targets, fences, occlusion and snapshot of 9xx state. Exit 77 without Metal. | `make check_nine` (`build/check_nine`) |
| `make check_fences` | ~0.01 s | Renderer fence ordering and wait/completion accounting (`tests/check_fences.m`). Part of `make test`. | `make check_fences` |
| `make check_fmt` | ~0.21 s | Texture format mapping, views, copies and snapshot of allocation formats (`tests/check_fmt.m`). Exit 77 without Metal (the recipe accepts it in `make test`). | `make check_fmt` |
| `make bench_dav` | ~1 s | Builds `build/bench_dav` and runs a 50 MiB GET and PUT through `net.c`/`dav.c` from a fake guest, prints throughput counters and verifies the PUT file. Not a pass/fail test; optional size argument in MiB (`build/bench_dav 10`). Env tunables: `BENCH_WINDOW`, `BENCH_MSS`, `BENCH_BATCH`, `BENCH_ACK`. | `make bench_dav` |
| `make bench` | depends on `bench/run.py` | Native, Rosetta 2, the emulator (normal and `-t` no TSO) and QEMU (if available) benchmark table. Not part of `make test`. | `make bench` |
| `make app` / `make dmg` | build only | Builds `build/Essplode.app` (and DMG). `make test` depends on `app` and then runs `tests/check_app.sh`. | `make app` |
| `make clean` | instant | Removes `build/`. | `make clean` |

Metal tests return 77 when `MTLCreateSystemDefaultDevice()` is nil; `make check_geo`,
`check_sm3`, `check_nine`, `check_fmt` and the `test-gpu` recipe translate that to a skip
with `|| test $? -eq 77`. `check_fences` has no Metal dependency and always runs.

## Tests run by `make test`

The first group is compiled into standalone binaries by targets in the Makefile; their
sources are under `tests/`. Each exits nonzero on failure and prints a summary.

| Check / source | Time | What it covers | Run one alone |
|---|---:|---|---|
| `tests/check_snap.c` -> `build/check_snap` | 0.01 s | Snapshot file format (`src/snap.c`): typed records, embedded structs, large record read/size, list callback, truncation refusal and optional snapshot copy output. | `make build/check_snap && build/check_snap` |
| `build/snapinfo` + `tests/check_snapinfo.sh` | 0.02 s | `snapinfo` record listing against `build/check_snap.snap`: every record, per-prefix totals and machine header (`version`, RAM, cores, disk). | `make build/snapinfo build/check_snap && build/check_snap build/check_snap.snap && sh tests/check_snapinfo.sh` |
| `tests/check_resume.py` | 4.1 s | Real emulator suspend/resume: JIT checkpoint in two Hypervisor VM processes (`running`, `suspend PATH`, exit 5, `-r` resume, CPU-count refusal), trivial firmware restore, failed save leaves disk, bad restore reasons, high-RAM page injection, truncated commit marker. Runs headless. | `python3 tests/check_resume.py` (needs `build/superfast` and `build/resume.x86`) |
| `tests/check_hda.c` -> `build/check_hda` | 0.04 s | HD Audio controller (`hda.c`): MMIO registers, command/response rings, BDL/DMA, streams, playback/capture, interrupts, register/stream suspend state, hostile stream parameters. | `make build/check_hda && build/check_hda` |
| `tests/check_audio.c` -> `build/check_audio` | 0.01 s | Audio output path (`audio.c` included so the static callback is called directly): startup silence, 48 kHz ring, late writes/poll gaps, stop/restart, rate changes, sample rates, BDL wrap (64 and 300 entries), 32 kHz rate, and drop/hole counters. Unsets `HDA_TAP`. | `make build/check_audio && build/check_audio` |
| `tests/check_net.c` -> `build/check_net` | 0.25 s | 82574L NIC (`net.c`) with local echo servers/socketpairs: PCI/MMIO, EEPROM, DHCP, ARP, ICMP, DNS, UDP, TCP echo, MSI/IRQ, snapshot restore/hostile guest, receive ring limits. Uses `-DNET_TEST`. | `make build/check_net && build/check_net` |
| `tests/check_dav.c` -> `build/check_dav` | 3.9 s | WebDAV server (`dav.c`) over real socket pairs: OPTIONS, PROPFIND, PUT, GET, Range, MOVE, COPY, DELETE, MKCOL, LOCK/PROPPATCH, path/escape containment, symlink handling, deep trees, many files, malformed requests and large headers. | `make build/check_dav && build/check_dav` |
| `tests/check_dev.c` -> `build/check_dev` | 0.16 s | Q35 device integration with a fake guest: PCI config/BARs, fw_cfg, ACPI tables/AML, CD swap, AHCI/ATAPI and MSI, PS/2 mouse/keyboard and steering, HPET, Hyper-V MSRs, APIC timer, I/O APIC, PIT/PIC, RTC/PM/serial, and machine snapshot save/restore plus hostile snapshot inputs. `known()` marks spec gaps (`KNOWN` lines) and fixed ones (`KNOWN-FIXED`). 1856 checks, 7 known, 4 known fixed currently. | `make build/check_dev && build/check_dev` |
| `tests/check_guest.c` -> `build/check_guest` | 0.03 s | Guest clipboard/share/drop channel (`guest.c`, built with `-DGUEST_TEST -Drealloc=sf_realloc_fail` using `tests/fake_realloc.h`): framing, backpressure, queue caps, allocation-failure handling, held/dropped frames, snapshot round-trip. | `make build/check_guest && build/check_guest` |
| `tests/check_drop.c` -> `build/check_drop` | 0.04 s | Host drag-and-drop copies (`drop.c`): recursive files/dirs, clash renaming, symlink/escape protection, newline filtering, queue state and cleanup. | `make build/check_drop && build/check_drop` |
| `tests/check_help.sh` | 0.12 s | `src/control.c`: every dispatcher command (`strcmp(l, "...")`) appears in `ctl_help[]` and vice versa. No compiled binary needed. | `sh tests/check_help.sh` |
| `tests/check_keys.c` -> `build/check_keys` | <0.01 s | macOS key codes (`src/keys.h`) against a 128-entry reference table, including extended `1xx` and unmapped keys. | `make build/check_keys && build/check_keys` |
| `tests/x87.c` -> `build/x87.ros`, `build/x87.arm` | 16.9 s | x87 interpreter against Rosetta 2: runs 1,000,000 random x87 cases on the x86_64 oracle (`x87.ros`) and compares the ARM interpreter pipeline (`x87.arm`). Reports hard mismatches and tolerated status-flag differences; fails on any hard mismatch. | `make build/x87.ros build/x87.arm && build/x87.ros 1000000 \| build/x87.arm 1000000` |
| `tests/check_interp.c` + `tests/oracle.c` -> `build/check_interp`, `build/oracle` | 7.1 s | Random x86-64 instruction sequences and paging: interpreter against the Rosetta 2 oracle (`oracle` built as x86_64), comparing registers, XMM state, memory hash and defined flags. `make test` runs 200 rounds (409600 instructions). Optional args: round count, seed. | `make build/check_interp build/oracle && build/check_interp build/oracle 200` |
| `tests/check_jit.c` -> `build/check_jit` | 1.6 s (normal), 4.5 s (`BATCH=1`) | JIT against interpreter on random x86 sequences under guest paging, branches and self-modifying code. `make test` runs 20000 sequences normally and again with `BATCH=1` (published batches). `M32=1` tests 32-bit mode; `NO_BATCH=1` disables batch translation. Args: `[rounds] [seed] [maxlen]`. | `build/check_jit 20000 [--seed N]`, `BATCH=1 build/check_jit 20000`, `M32=1 build/check_jit 20000` |
| `tests/check_setup.sh` | 0.02 s | `drv/cd/setup.cmd`: CRLF-only file, unconditional `HiberbootEnabled=0` before every `powercfg`, and sleep button mapped to hibernate (2) on all stock schemes, AC and DC. | `sh tests/check_setup.sh` |
| `tests/check_app.sh` | 0.12 s | `Essplode --print-command` versus `windows.sh` for the same machine settings (`cores`, memory, sound, network, refresh, shared folder), plus environment/argv comparison. Needs `build/Essplode.app` (built by `make app` in `make test`). | `sh tests/check_app.sh` |

`build/check_jit` is linked against the full emulator objects and Hypervisor framework and
is codesigned by the Makefile; it must be run from the repository root (relative guest paths
and `build/` are assumed). Other host tests use temporary files under `build/` or `$TMPDIR`
and clean up after themselves.

### Other test-helper targets in the Makefile

These are not run by `make test` but are built for manual or benchmark tests:

| Target | Purpose |
|---|---|
| `build/resume.x86` | Guest used by `tests/check_resume.py`; built by `test` prerequisite and runnable as `build/superfast -p 2 build/resume.x86`. |
| `build/smp.x86` | 4-core guest smoke test, not in `make test`: `make build/smp.x86 && build/superfast -p 4 build/smp.x86` (also try `CODE1_MB=4`). |
| `build/tri.x86` | Small triangle guest used by GPU tests/experiments. |
| `build/check_gpu_device` | `tests/check_gpu.c` + `src/gpu.c` under `-DGPU_TEST -fsanitize=address,undefined`; GPU protocol queues, all 30 commands and 150000 random/mutated batches. ~0.36 s including build. |
| `build/check_gpu_pci` | `tests/check_gpu_pci.c`: real Q35 config ports/BARs/poll hooks with `off`, `audio`, `gpu` or default mode. Currently fails to link as noted under `test-gpu`. |
| `build/check_gpu` | `tests/check_gpu.m`: offscreen Metal replay of SF3D frames; exits 77 without Metal. |
| `build/check_sm4` | `tests/check_sm4.m`: translates every `.dxbc` shader argument or directory entry and has Metal compile the resulting MSL; run `build/check_sm4 [path...]`. |
| `build/dav_serve` | Manual WebDAV server: `build/dav_serve PORT ROOT` for curl/client tests against `src/dav.c`. |
| `build/bench_dav` | Host network benchmark binary behind `make bench_dav`. |
| `build/bench.arm`, `build/bench.ros`, `build/bench.x86`, `build/bench.flat`, `build/rom.bin` | Benchmark guests used by `make bench`/`tools/perf/bench.sh`. |
| `build/kern.x86`, `build/sys.x86`, `build/modes.x86`, `build/tri.x86` | Bare guest programs for manual kernel/system/mode/GPU experiments (`tests/modes.sh`, `tools/qemu.sh`, etc.). |
| `make app` / `make dmg` | Builds the Essplode Mac app from `app/build.sh`; `tests/check_app.sh` tests its `--print-command` path without starting a VM. |

`sh tools/perf/bench.sh` is the Mac-side benchmark runner (builds the bench/test binaries,
runs each benchmark three times by default, appends to `perf/history.csv`); it is a
performance history tool, not a pass/fail check. `python3 tests/perf/test_prof.py` tests
`tools/perf/prof.py` against `tests/perf/prof.log`, and `tests/install/` plus `tools/win/`
hold Windows-side manual test programs, not Makefile targets.

## Windows test-copy scripts (`tools/check/`)

All of these are described in detail in [tools/check/README.md](../tools/check/README.md).
They default to `SF=${SF:-$HOME/Library/Caches/superfast-test}`, clone `keep/*.img`/`.fd` into `$SF/win/NAME.*`,
write logs and PPMs to `$SF/build/NAME.*`, and need an existing test image (currently
`keep/w11s.img`/`.fd` for Windows 11 + driver 2.0.0.6, or `keep/g12.img`/`.fd` for Lil
Gator). They are long because Windows boot waits are baked in.

| Script | Time | What it does / covers | How to run |
|---|---:|---|---|
| `tools/check/run.sh NAME BINARY...` | VM lifetime | Building block: clones `IMG`/`VARS` into `$SF/win/NAME.{img,fd}` (unless `REUSE=1`, which requires the copy to exist), creates fifo `build/NAME.ctl`, runs a muted VM (`HDA_MUTE=1 Q35_LOG=1 SF_LOG=1`) with stderr to `build/NAME.txt`, COM1 to `build/NAME.raw` (through `stamp.py` to `.marks`), and writes exit status to `build/NAME.exit`. `BINARY` may include flags (`build/superfast -n`). | `sh tools/check/run.sh NAME build/superfast`; drive with `echo 'shot build/x.ppm' > $SF/build/NAME.ctl` |
| `tools/check/check.sh BINARY` | ~5–7 min (default) | Boots a disposable Windows 11 copy (`-n`, 8192 MB), then reports PASS/FAIL per step: boot desktop screenshot ~95 s; keyboard `cmd /c echo kbok>COM1`; network 20 curl fetches (interactive cmd.exe workaround); mouse point/where at three coordinates (±2 px); pointer-following sweep 120 targets at ~60 Hz (mean error, ≥90% within 4 px); resize `size` 1600x900/1000x700/1280x800 screenshot dimensions; sound `AudioEndpoint` status OK; 3D Solitaire dark-window sample; then `gload.sh` Lil Gator title. Prints `ALL PASS` or `SOMETHING FAILED`. | `sh tools/check/check.sh build/superfast` |
| `check.sh --cd BINARY` | +~15–30 s | Optional CD swap inside the normal run: builds a tiny `SFCD` ISO with `second.txt`, sends `cd insert`, checks label/contents over COM1, `cd eject`. | `sh tools/check/check.sh --cd build/superfast` |
| `check.sh --suspend BINARY` | +~3–5 min | Optional Windows guest sleep/hibernate check: reads `net statistics workstation` `Statistics since`, sends `sleep`, requires exit 4, restarts the same disk copy with `REUSE=1`, checks the timestamp matches after resume. | `sh tools/check/check.sh --suspend build/superfast` |
| `check.sh --suspend3d BINARY` | ~4–5 min | Runs only the 3D suspend step: boots Windows, launches Solitaire, sends `suspend FILE`, restores with `-r FILE` (not `run.sh`), verifies Solitaire pixels change and Win+R opens a window. | `sh tools/check/check.sh --suspend3d build/superfast` |
| `tools/check/gload.sh NAME BINARY` | ~2–4 min | Boots the Lil Gator copy (`g12`, 8192 MB, `game.iso`), waits 50 s, launches the game from Run, screenshots once a second up to 120 s until a dark loading screen (<40 mean) is followed by a bright title screen (>120); prints `NAME title after X.X s`. Cleans up the test VM. | `sh tools/check/gload.sh g1 build/superfast` |
| `tools/check/snd.sh NAME BINARY` | ~2.5–3 min | Boots the Windows 11 copy with sound (`-a`, 8192 MB), plays `C:\Windows\Media\Ring05.wav` in a hidden PowerShell loop, counts `holes`/`dropouts` lines in the emulator log at idle, launches Solitaire for 30 s, counts again and prints the last trouble lines. Uses `NAME` logs; no PASS/FAIL line. | `sh tools/check/snd.sh s1 build/superfast` |
| `tools/check/README.md` | — | Full variable table (`SF`, `IMG`, `VARS`, `CD`, `FIRMWARE`, `P`, `M`, `W`, `BRIGHT`, `STAMP`), log file layout, network step history and the rules above. | read it before changing scripts |

`check.sh` uses fixed fifo/log names `ck`, so two runs at once collide; use one at a time or
run `gload.sh`/`snd.sh` with different `NAME`s. `run.sh` refuses `NAME` containing `/` or
leading `.`. Logs are in `$SF/build/NAME.{raw,txt,marks,ppm,exit}`; `shot` paths are relative
to `$SF`.

## Adding a new device test

Host device tests are the fast gate that `make test` runs before any Windows test copy is
touched. Follow the existing tests (`check_hda.c`, `check_net.c`, `check_snap.c`,
`check_dev.c`) rather than starting a VM:

1. **Pick the narrowest harness.**
   - Pure device logic with a fake core: `tests/check_NAME.c` including `../src/name.h`,
     with a static RAM buffer and `CPU` like `tests/check_hda.c` or `tests/check_audio.c`.
     Provide the few external hooks the real object references (for example `pc_lock`/
     `pc_unlock`, `pc_kick`, `pc_irq`, `host_ns`, `mmu_on_write`/`mmu_written`, or
     weak/no-op stubs as in `tests/check_net.c`/`tests/check_gpu_pci.c`).
   - Real Q35 register/ACPI/PCI integration: add `static void test_name(void)` to
     `tests/check_dev.c` and call it from `main` after `q35_init`. Use `check(name, cond)`,
     `eq(...)`, `must(name, spec, cond)` for required behavior, and
     `known(name, spec, cond)` for a documented hardware-spec gap (print the spec/datasheet
     section; a future fix prints `KNOWN-FIXED`). Keep existing test order and cleanup.
   - State/snapshot format: add cases to `tests/check_snap.c`, or add
     `SNAP_PUT`/`SNAP_GET` checks to `check_dev.c`/the device harness; snapshot tests must
     cover save, restore, truncated/corrupt files and abrupt power-off (no `_save`).
   - Protocol-heavy GPU/network work: extend `tests/check_gpu.c` (`gpu_test.h`,
     `-DGPU_TEST` with ASan/UBSan) or `tests/check_net.c` (`-DNET_TEST`) rather than
     booting Windows.
   - Metal-dependent rendering: add a `tests/check_NAME.m` Objective-C test, return 77
     when `MTLCreateSystemDefaultDevice()` is nil, and use the existing `.m` link line with
     `-fobjc-arc` and `$(METAL)`.

2. **Wire the Makefile.** Add a build rule like the existing ones, linking only the real
   object(s) and stubs needed:
   ```make
   build/check_name: tests/check_name.c build/name.o ... | build
   	$(CC) $(CFLAGS) $^ ... -o $@
   ```
   Add `build/check_name` to the `test:` prerequisite list and add `build/check_name` as a
   recipe line in the right order. If the test runs on Metal and may skip without a device,
   use `build/check_name || test $$? -eq 77` in the recipe. Do not add it to `all` unless it
   is required to build the emulator or a `make test` prerequisite; keep `make test` free of
   VM launches, windows and real audio output.

3. **Keep it deterministic and fast.** Seed random tests, use temporary files under
   `build/` or `$TMPDIR` and remove them (or use `mkstemp` + `unlink`), avoid real network
   interfaces (bind loopback or use socketpairs), avoid actual audio devices (unset
   `HDA_TAP` and call the render/audio callback directly), and print a final
   `NAME OK <checks>` line. Exit nonzero on any unexpected failure; print individual
   failure names so regressions identify the register/command involved.

4. **Test both the feature and hostile input.** Existing device tests exercise bad lengths,
   unaligned/out-of-range DMA, ring wrapping, stopped/reset state, snapshots with missing or
   truncated fields, and repeated save/load. A new device test should include normal
   operation, boundary cases and at least one refusal/reset path.

5. **Add Windows-visible checks only when the host test cannot prove it.** If the change
   affects the Windows guest (desktop, input, audio, CD, GPU output, suspend), add a step
   to `tools/check/check.sh` or a dedicated script following the `run.sh` rules: check
   `pgrep`, use `HDA_MUTE=1`, clone a disposable `IMG`/`VARS` under `$SF/win`, wait for
   COM1/screenshot markers instead of usleep-only timing, clean up with `pkill -9 -f --
   "-d win/$NAME.img"` at exit, and document the new check in `tools/check/README.md` and
   this file. Run the full checklist in a test copy before you use a build with a machine you care about;
   never run it against `win/disk.img`.

Example minimal device harness skeleton:
```c
// tests/check_name.c
#include "../src/name.h"
#include <assert.h>
#include <stdio.h>
static unsigned char ram[1 << 20];
static CPU c = {.ram = ram, .ramsize = sizeof ram};
void pc_lock(void) {}
void pc_unlock(void) {}
void pc_kick(void) {}
void pc_irq(int n, int level) { (void)n, (void)level; }
u64 host_ns(void) { return 0; }
int main(void) {
    name_reset(&c);
    name_mmio_write(0x10, 0x1234);
    assert(name_mmio_read(0x10) == 0x1234);
    puts("NAME OK 1 checks");
    return 0;
}
```
Add it to `Makefile` as `build/check_name: tests/check_name.c src/name.c ...`, then to
`test:` and verify `make build/check_name && build/check_name` alone before running full
`make test`.
