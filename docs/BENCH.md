# Bare-metal guest benchmarks

`sh tools/bench/run.sh` builds `build/superfast` and every bare-metal guest the Makefile produces, runs each one
headless three times, and prints the median wall time in seconds (set `RUNS=n` to change the count). It never passes
`-w`.

The guests are `bench.x86` (the JIT, plus a `-t` no-TSO run), `smp.x86` on four cores, `tri.x86` on the offscreen
Metal GPU, and the `sys.x86`, `kern.x86`, `modes.x86` and `resume.x86` tests. `tri.x86` is paced at 60 Hz and runs
forever, so its time stops at the first `SF3D first 30 packets OK` line and the guest is terminated. `resume.x86`
contains a deliberate 0.5 s wait, so its number is mostly that wait.

## 2026-12-19

Apple M4 Max, macOS 27.3, Essplode 62f987d:

| guest | median (s) | run 1 | run 2 | run 3 |
| --- | ---: | ---: | ---: | ---: |
| bench.x86 | 2.745 | 2.745 | 2.806 | 2.714 |
| bench.x86 no-TSO | 2.758 | 2.709 | 2.763 | 2.758 |
| smp.x86 -p 4 | 14.951 | 14.951 | 14.972 | 14.908 |
| tri.x86 -g | 0.121 | 0.121 | 0.121 | 0.123 |
| sys.x86 | 0.021 | 0.021 | 0.021 | 0.019 |
| kern.x86 | 0.425 | 0.422 | 0.425 | 0.428 |
| modes.x86 | 0.756 | 0.755 | 0.756 | 0.757 |
| resume.x86 | 0.508 | 0.508 | 0.509 | 0.508 |

# Numbers for the website

`sh tools/perf/web.sh [ROUNDS]` (default 3, about six minutes each) times what a user notices, in fresh copies of the
Windows 11 test machine: power on to desktop, opening programs, and fixed work with files, windows and program starts. It adds
the processor test against native code and Rosetta 2, and writes a table with medians and ranges to `build/web-bench.md`. It
waits until the Mac is quiet and stops after about half an hour if it never is (`WAIT=n` changes that). `FORCE=1` runs on a busy Mac to
try the script, and the table then says that it is not for publishing.

## Against QEMU

`python3 tools/perf/vs.py 3` times the same Windows 11 disk in Essplode and in QEMU's translator (TCG): the start, common programs
and the steps of `work.sh`, with the same firmware, cores, memory and disk type, without a network, in turns. It writes
`build/vs.md`. Windows times its own steps; the script prints its clock beside the Mac's. The head of the script says what the
disk needs. Things to say beside the numbers: QEMU runs a copy that has started there twice before, and without a UEFI variables
file, because this firmware stops at ours in QEMU. `-cpu max` and `-cpu Nehalem` came out about the same. A round takes about
half an hour, nearly all of it QEMU's. `python3 bench/run.py 3` is the processor on its own.
