# The emulator

`superfast` is the emulator inside Essplode: a full-system x86-64 emulator for Apple silicon, written in C and ARM64
assembly. The translator runs 64-bit code and flat 32-bit user code as ARM64 inside Hypervisor.framework. Each guest core
has its own thread, vCPU, translator and local APIC. Systems start from UEFI firmware, or from SeaBIOS for Windows XP x64.

This page covers its design, its command line and its measurements. [ARCHITECTURE.md](ARCHITECTURE.md) goes through the
source part by part, and [DEVELOPMENT.md](DEVELOPMENT.md) covers building and testing.

The overall design follows [Ptolemy](https://github.com/dadanobel/ptolemy) (GPL-2.0). No Ptolemy code is used.

## Design

- **No software TLB.** The guest's x86 page tables are mirrored lazily into ARM stage-1 tables, so a guest load is one
  ARM load. A missing translation is filled by a handler inside the VM, with no exit, which also sets the guest's accessed
  and dirty bits.
- **Address spaces.** Each PCID has its own tree and ASID for the lower half; the upper half is shared and keeps global
  pages across CR3 writes. CPL 0 code runs at EL1 and CPL 3 code at EL0, so the hardware checks user/supervisor.
- **System calls** (SYSCALL, SYSRET, IRETQ, SWAPGS, CLI, STI, PUSHFQ, POPFQ) and RDTSC normally run without leaving the VM.
- **Guest RAM** is mapped by stage 2. An access outside it is a stage-2 fault, which becomes device I/O.
- **Memory order** comes from the hardware's TSO mode (ACTLR_EL1).
- **Registers** are pinned: x0-x15 and v0-v15 are the guest's. SF, ZF, CF and OF live in NZCV; PF and AF are kept lazily.
- **Blocks** are linked by patching branches. Returns use a shadow stack and the ARM return predictor. Other indirect
  jumps use a 64K-entry table.
- **Self-modifying code** is found by write-protecting code pages in stage 2.
- **Faults are precise.** The translator falls back to the interpreter for rare instructions (about 1 us each).

In `src/`, `decode.c`, `interp.c` and `fpu.h` are the reference, `jit.c` the translator, `mmu.c` the page tables and
`hv.c`, `vm.S` and `vmfault.c` the VM. Both sides use `link.h` to link blocks. `main.c` loads the guest and starts the cores.
`pc.c` has the interrupt controllers, timers and serial port. `q35.c` adds PCI, firmware flash, fw_cfg, ACPI, AHCI disk
and CD drives, a Bochs-compatible display and a PS/2 keyboard and mouse.

## Use

    make build/superfast
    build/superfast [-w] -f firmware [-v variables] [-d disk.img] [-c cd.iso]
    build/superfast -k bzImage [-r initrd] [-a "console=ttyS0"]   # Linux; Ctrl-A x quits
    build/superfast image.x86                                    # bare metal

`-p N` sets the core count (1 to 8, default 1), `-i` uses the interpreter, `-s` prints statistics and `-t` turns off TSO.
`-2` and `-3` attach extra disk images (or `DISK2=` / `DISK3=`), and `CD2=`–`CD4=` attach extra CD/DVD drives (up to
four). `-b VGA-BIOS` boots a legacy BIOS (SeaBIOS, experimental, used for Windows XP x64). `-R` (`SF_RETINA=1`) turns
on Retina resolution and `-F N` (`SF_FULLSCREEN=N`) starts full screen on screen N.
With firmware, `-a` adds sound (HD Audio, 16-bit stereo; `sh windows.sh -a` for Windows); `--mic` adds a microphone input alongside `-a` (except with `-b`). Sound is off otherwise.
`-m MiB` sets RAM (default 768, 64 to 32768 with firmware, 64 to 3072 with Linux, fixed at 768 for bare metal).

Linux here was Alpine 3.25.1's `vmlinuz-virt` with an initramfs made from its minirootfs (`tools/linux-image.sh`,
files in `linux/`, which is not tracked). For a firmware-booted installer ISO instead,
`sh tools/linux/make-disk.sh path/to/installer.iso` makes an Essplode machine (blank sparse disk,
writable firmware vars and `machine.json`); see
[tools/linux/README.md](../tools/linux/README.md).
The vars file is a copy of Homebrew's `edk2-i386-vars.fd` when there is one (`tools/make-vars.sh DEST` makes it, for any machine folder), else a blank 540672-byte store of 0xff that edk2 formats on first boot; the emulator also makes that store itself when its `-v` file is missing or empty.

`TRACE=1|2` prints the blocks. `tools/dis.sh` disassembles them. `BIGPAGES=1` uses 2 MiB pages throughout on bare metal.
`NO32=1` interprets 32-bit code.
`PROF=N` samples what every core does, starting after N seconds.

### Essplode app

    make app          # build/Essplode.app (SwiftUI front end with build/superfast)
    make dmg          # the same app in a disk image, build/Essplode.dmg

`make app` builds and signs `build/Essplode.app` (ad hoc without `SIGN_ID`) with the firmware, the guest-tools disc
`build/driver.iso` (built by `drv/cd.sh`) and the files new machines are made from (`Contents/Resources/setup`), so it
needs nothing from the repository. When present, it also bundles SeaBIOS (`build/seabios`, for Windows XP x64) and the
Sparkle updater framework (`build/sparkle`). Without `build/driver.iso` it still builds, but then makes new machines
only from a source tree in `~/Documents/Superfast`. `make dmg` requires the disc, also bundles `edk2-i386-vars.fd` from `FIRMWARE`
(default `/opt/homebrew/share/qemu`) or a blank 540672-byte store when it is not there, and wraps the app in a
compressed disk image with a link to `/Applications`. The app looks for firmware in its own bundle `Contents/Resources` first, then in
`/opt/homebrew/share/qemu`; only the code file is required — a new machine's vars are copied from the template
when there is one and made blank otherwise (`Paths.makeVars`), and the emulator makes the same blank store from a
missing or empty `-v` file.

### Q35 networking

Pass `-n` with `-f` (or use `sh windows.sh -n [CD image]`) to attach an Intel 82574L at 00:03.0. Networking is
off by default. DHCP assigns 10.0.2.15/24 with gateway 10.0.2.2 and DNS 10.0.2.3. On the 82574L, the router also
advertises IPv6 SLAAC on `fd53:4600::/64` (router `fe80::2` / `fd53:4600::2`, RDNSS `fd53:4600::3`) whenever the Mac
has a working IPv6 route, and advertises router lifetime 0 when it does not (`SF_IPV6=0` disables IPv6; legacy `-b`
stays IPv4 only). The gateway does not forward connections to the Mac's loopback services. Outbound TCP and UDP use
host sockets, so the guest can reach networks available to the Mac. `FWD=tcp:HOSTPORT:GUESTPORT,udp:HOSTPORT:GUESTPORT`
forwards up to 16 `127.0.0.1` host ports to the guest. DNS goes to the Mac's system resolvers. External ping needs
unprivileged ICMP sockets.

Run `make build/check_net && build/check_net` for the standalone device and socket tests. They use local echo
servers and fall back to socket pairs when the sandbox denies localhost binds.

## Checks

    make test          # interpreter and x87 against Rosetta, JIT against interpreter
    make build/sys.x86 build/kern.x86 build/smp.x86
    build/superfast build/sys.x86
    build/superfast build/kern.x86
    build/superfast -p 4 build/smp.x86
    make build/modes.flat build/rom.bin
    sh tests/modes.sh  # 16- and 32-bit compatibility mode and MMX against QEMU
    make bench
    sh tools/bench/run.sh  # every bare-metal guest, median of 3; numbers in BENCH.md

`guest/smp.c` stresses core startup, memory order, locked operations, interprocessor interrupts and changes to
code and page tables across cores.

| | size | mismatches |
|---|---|---|
| interpreter against Rosetta 2 | 4,096,000 instructions | 0 |
| x87 against Rosetta 2 | 2,000,000 cases | 3 |
| JIT against interpreter | 2,000,000 sequences, 25,000,651 instructions | 0 |
| system tests (paging, PCID, exceptions, user mode, self-modifying code) | 34, in both engines | 0 |
| tiny preemptive kernel (`guest/kern.c`) | JIT, interpreter, QEMU | same output |
| Linux workloads | JIT, QEMU | same output |

The 3 x87 differences are all FPREM1 with an exponent difference of 63, where Rosetta returns more than half the divisor.
Another 12,714 cases differ only in status flags. The x87 transcendentals are not checked; they go through the host's
doubles, so they have about 53 good bits. QEMU passes the 33 system tests it can run; the last needs our test device. The
instruction comparison with Rosetta leaves out known Rosetta deviations: cmpxchg flags and 32-bit cmpxchg's RAX, movsxd
without REX.W, and the register form of 0F 1F.

## Windows

    sh windows.sh /path/to/Windows10.iso   # install
    sh windows.sh                          # boot from disk

The script looks in `/opt/homebrew/share/qemu` (override with `FIRMWARE`) for `edk2-x86_64-code.fd`. For the
variables it copies `edk2-i386-vars.fd` from there when present, else makes a blank 540672-byte store
(`tools/make-vars.sh`); only the code file is required. It keeps a writable copy of the variables and a sparse
64 GiB disk in `win/`. Defaults are `P=4` cores and `M=4096` MiB. Click in the window (`-w`, `src/window.m`) to
capture the mouse, Control-Option to release it.

Windows programs and games that were tried, with their status, are listed in [COMPAT.md](COMPAT.md).

With firmware, `src/control.c` reads one command per line on stdin, even without a window. The script connects it
to `build/ctl`. From another shell:

    echo 'shot desktop.ppm' > build/ctl
    printf 'type hello\nwait 1\nkey 1c\n' > build/ctl   # Enter (set 1, hex)

## Linux

M4 Max, seconds, median of 3 runs, with one CPU.

| | Essplode |
|---|---|
| boot to init | 0.29 |
| shell loop, 100,000 turns | 0.12 |
| 500 x fork and exec | 0.59 |
| awk, floating point | 0.30 |
| sha256sum of 64 MB | 0.28 |
| find, sort, md5sum, tar, gzip | 0.24 |
| seq, sort, uniq, sed, md5sum | 1.13 |
| dd, cp, cmp of 80 MB | 0.36 |
| 20,000 lines through a pipe | 0.12 |

## Benchmark

M4 Max, times in ms. Best of 5. The same C source, SSE2 baseline.

| | native | Rosetta 2 | Essplode | without TSO |
|---|---|---|---|---|
| calls (fib) | 72.9 | 70.6 | 104.6 | 106.2 |
| sieve | 35.1 | 66.0 | 69.8 | 55.7 |
| sha256 | 309.7 | 515.9 | 522.6 | 519.6 |
| crc32 | 287.3 | 341.0 | 340.0 | 343.9 |
| sort, callbacks | 204.9 | 354.5 | 353.1 | 352.1 |
| matrix, SSE2 | 48.1 | 48.2 | 51.9 | 52.0 |
| n-body, scalar FP | 91.8 | 103.8 | 103.4 | 99.3 |
| random walk 64 MB | 403.6 | 456.4 | 453.4 | 488.2 |
| bytecode, jumps | 89.2 | 192.4 | 148.3 | 148.7 |
| word count | 99.4 | 108.3 | 120.0 | 121.3 |
| memcpy | 44.4 | 97.1 | 75.6 | 61.7 |
| geometric mean | 111.4 | 156.1 | 157.7 | 152.6 |

- memcpy is `rep movsb` in the emulator and libc's elsewhere.
- The random walk varies by a third from run to run in every column.

### Page sizes

The M4 is much slower when a call alternates between two stacks mapped with different page sizes (fib: 100 ms against
about 175 ms). The shadow return stack uses 4 KiB pages, as operating systems do for stacks, and the runner maps the
guest's first 4 MiB that way. A guest whose stack is in a 2 MiB page pays the penalty.

## Not there yet

- Bridged networking
- 16-bit code, 32-bit kernels and non-flat 32-bit programs still go through the interpreter, as do some x87 and MMX
- SSE alignment faults and MXCSR exception flags in the JIT, debug breakpoints and the interrupt shadow after a load of SS
