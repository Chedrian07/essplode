# Test programs without an operating system

These start directly in the emulator, with no firmware and no system, and each tests one part of it: `kern.c` is a tiny kernel
with interrupts, threads and system calls, `smp.c` uses several processor cores, `modes.c` the older processor modes.
`make test` runs some of them; [docs/TESTING.md](../docs/TESTING.md) says which.
