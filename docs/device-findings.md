# Device findings

These are suspected deviations from the public device specifications found while writing `tests/check_dev.c`.
Each one has a check in that test that asserts the specification-conforming behavior. `check_dev` prints the
check as `KNOWN` when the current device code reproduces the problem and as `KNOWN-FIXED` if it later passes.

| Check | Specification | Finding |
| --- | --- | --- |
| `hpet-missing` | Intel IA-PC HPET Specification 1.0a §2.2.2 (HPET register space at `0xFED00000`) | Fixed behind `HPET=1`: `pc_mmio` decodes the block (100 MHz counter, three comparators, I/O APIC GSIs 2/8/10, suspend save/load) and `q35` adds the `HPET` table. Off by default, so Windows 10/11 keep the PM-timer machine; with `HPET=1` the check passes (`KNOWN-FIXED`). FSB routing delivers nothing. |
| `ahci-sact-without-ncq` | AHCI 1.3.1 §3.3 (Port Registers), PxSACT offset 34h, gated by CAP.SNCQ (CAP bit 30) | `CAP.SNCQ` is zero, but PxSACT still stores writes instead of reading as zero with writes ignored. |
| `pit-ch2-gate` | Intel 8254 Programmable Interval Timer datasheet, Gate input (channel 2 gate via port 61h bit 0) | The channel 2 gate is ignored by the counter/output model; with the gate low the mode 0 counter still reaches terminal count and raises OUT. |
| `rtc-binary-mode` | Motorola MC146818A Real-Time Clock datasheet, Register B bit 2 (DM, binary data mode) | Setting binary mode has no effect; calendar registers are always returned as BCD. |
| `ps2-mouse-reset-rate-history` | IBM PS/2 Mouse Interface, Reset command (`FFh`) | Mouse reset and `q35_reset()` leave the three-entry sample-rate knock history intact, so a partial 100/80 knock after reset is combined with a stale 200 and wrongly yields wheel ID 3. |
