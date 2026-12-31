# Design notes

Why key parts of Essplode work the way they do, non-obvious root causes, guest OS quirks, measurements that justify design choices, and approaches that were tried and dropped. For subsystem overviews, see [ARCHITECTURE.md](ARCHITECTURE.md), [USB.md](USB.md), [LINUX.md](LINUX.md), [SUSPEND.md](SUSPEND.md), and [TROUBLESHOOTING.md](TROUBLESHOOTING.md).

## JIT code cache

### CPL 3 page reuse (`RELOC`)

Relocation is on by default (`RELOC=0` restores fixed-VA lookup and emission). Eligible 64-bit user blocks key on physical address (including page offset), mode, CPL, and environment instead of virtual address, with ARM register `x24` (`RBASE`) holding the active guest page base for address generation, exits, recovery, and profiling. Direct links use page offsets and patch only to shared targets on the same page; cross-page transfers use the jump cache.

Kernel code, 32-bit code, 16-bit `LOOP` targets (address wrapping), hot code (embedded byte checks), and instructions crossing a page boundary remain VA-keyed. A `CALL` or `CALLI` ending exactly at a page boundary stays eligible for sharing so incoming same-page links can patch directly; on a shadow-stack hit, `RET` restores `x24` to the next page base.

### Eight-area FIFO eviction

The shared code cache is split into `NAREAS = 8` fixed slices in `src/link.h` and `src/jit.c`, reclaimed as one FIFO ring with no privilege-based pinning. Each area owns one eighth of the block, link, map, published-ID, chunk, and chunk-index storage. Splitting keeps surviving IDs, embedded link numbers, and map offsets stable; the trade-off is that an area can exhaust one record kind before another. If a fresh area still cannot satisfy a reservation, the allocator retries after a full flush.

Eviction shares the stop-the-world epoch barrier with full flushes. While peers are stopped:

- Only surviving sources targeting the victim need a cold instruction restored and an instruction-cache invalidation. Victim-owned code is left untouched (ordinary write invalidation still traps dead blocks).
- Cross-area patches are tracked atomically in a shared bitmap (`CROSS_LINKS` at `S_CROSS`). Because a direct ARM `B` or `BL` reaches at most the adjacent 128 MiB area in either direction, eviction scans at most three bitmap slices instead of every link.
- Victim-owned kernel links are removed from their separate buckets, including already-unpatched links.
- Host-only intrusive pointers let one pass over the victim's published IDs unlink its blocks from hash, physical-page, and cross-page chains in constant time, even when different areas published out of order. Earlier unindexed eviction scanned scattered survivor chains and kernel buckets: on a synthetic 128 MiB area with full survivor slices and spaced slots, indexed repair reduced total eviction time from 663–675 ms to 5.09–5.18 ms (vs 2.08–2.09 ms compact). With every link placed in a kernel bucket, the interleaved 16-bucket walk reduced the kernel-bucket stress case from 152 ms to 50–52 ms.

### Block revival cache (`src/revive.h`)

Copy-on-write code pages, DLL reloads, process restarts, granule kills, and `EX_STALE` invalidations miss the main lookup table even though the x86-64 bytes are unchanged. `src/revive.h` places a fixed 16 MiB content-addressed template cache (two 8 MiB bump arenas with 65,536 hash buckets each) between `lookup_lockfree()` and `emit_block()`. Disable with `NO_REVIVE=1`.

- Templates key on page offset, CPL, mode, `block_env(c)`, `RELOC`, `hot`, and upper-half kernel flag, hashed over `min(16, 4096 - off)` bytes. Before reviving, `revive_try()` compares the entire `[lo, hi)` byte range read during emission and flag-liveness analysis, so a 1-byte change anywhere falls back to translation.
- Blocks that cross a page boundary are not cached. Position-independent blocks (`b->reloc == 1`, or CPL 3 non-hot non-crossing blocks with `va_dep == 0`) can revive at any VA with the same page offset; VA-bound blocks (CPL 0, hot, or `va_dep == 1`) revive whenever the VA matches on a new physical page.
- Runtime branches (`b_rt`) are stored relative to block code and relocated on revive; `mov_link` uses a fixed 3-word `MOVZ`/`MOVK`/`MOVK` sequence so link IDs can be patched in any area.
- Non-hot pages are write-protected unconditionally before `revive_try()` reads guest bytes, and templates are inserted only after `sh_lock()` confirms the epoch, pending mailbox, and `gmask`. Two-half rotation uses `SEQ_CST` Dekker ordering against per-CPU `rev_reading[]` flags and `pthread_mutex_trylock`, avoiding deadlock with `sh_mu`.

### Other cores and new or changed code (`hv_sync_others()` in `src/hv.c`)

`sys_icache_invalidate()` on the Mac's side does not drop what a core in the VM has already fetched. On an M3 Max, in a test without the emulator, three quarters of the jumps to code that the Mac had just written and flushed still ran the zeros from before it, through a pointer as well as through a direct branch that a vCPU had changed, as `vm_miss()` changes links. With an ISB before the jump, after leaving the VM once, or with the same flush by a vCPU as well, none did. A dead block is the same: a core may still have the NOP at its start instead of the BRK.

An ISB is only for the core that runs it, and a core in translated code runs none. Making every core leave the VM once always helps, but for each new block that cost about 30% when PowerShell started on an M4 Max. So only changes to code that a core may be running do it: a block that died, before the write that it died of, and links that `INVLPG` or a full flush removes. `changes` and `synced` in `src/jit.c` are shared, because the core that a write waits for need not be the one that killed the block.

A new block needs no other core to stop, because each way to it takes care of itself:

- **A pointer** (the jump cache, or what `vm_miss()` returns): each core fills its own jump cache, and runs an ISB after that and before the jump or the ERET. ERET alone is not enough: in the same test on an M3 Max, 83% of the ERETs to new code still ran the zeros, to EL0 and to EL1, with `SCTLR_EL1.EIS` and `EOS` clear or set.
- **A direct branch in older code:** `vm_miss()` cleans and invalidates the target in the VM (`flush_block()`) before it changes the branch. A core that takes the new branch then fetches the new code, without an ISB. Arm describes this guarantee ("prefetch speculation protection") for direct branches only.
- **A link the Mac's side makes,** after `vm_miss()` gave up: `sync_fresh()` makes the cores leave once, if there are blocks since the last time. It never links to a block that it has just translated, since `vm_miss()` does so at the next use.

New blocks are not linked to each other when they are published: `flush_block()` flushes one block, and a core could go on from there, through a branch that was ready, to one that was never flushed in the VM.

An undefined instruction in the zeros used to look like a fault to `recover()`, which started the x86 instruction again with half of it done. `CALL` then pushed twice, and Windows stopped with a different code each time. `guest/smp.c` has a test for each case.

### ASIDs the hardware tells apart (`asid8` in `src/space.h`)

`ID_AA64MMFR0_EL1.ASIDBits` says 8 bits on an M3 Max, and the TLB then ignores the upper half of the ASID in `TTBR0_EL1`, whatever `TCR_EL1.AS` asks for. The numbers from `fresh_asid()` go up to 32768, so there each of a core's 32 slots has one hardware ASID of its own (8 cores need exactly 256) and the TLB is flushed when the slot gets a new number. The translator's contexts keep the wide numbers.

### Guest `CR3`, `MAP_NO_PF`, and single-stepping (`TF`)

- **Non-global upper-half link bypass:** `publish_locked()` in `src/jit.c` previously pre-linked `!far_` intra-page links unconditionally, bypassing `x86_walk` / `local_moved()` when `MOV CR3` remapped a non-global upper-half CPL 0 page. `MOV CR3` now exits through `vm_jump` so `E_JC` validates the switch. `publish_locked()` links nothing ahead now (see above).
- **`MAP_NO_PF` preservation:** `note_map()` in `src/jit.c` must preserve `MAP_NO_PF` on fused stack runs so in-VM `#PF` delivery never loses the marker.
- **Missing `RFLAGS.TF`:** A recurring Windows 10 triple fault at `KiSystemCall64Shadow + 3` (`mov gs:[0x10], rsp` with `rax = 0x4600`, `r11 = 0x106`, kernel `rcx`, private `0x130`-byte IDT without `#PF`/`#DF`) turned out to be missing `RFLAGS.TF` support rather than a `SWAPGS` bug. When `TF` is set and left unmasked by `SFMASK`, real CPUs raise `#DB` before the first instruction at `LSTAR`; without it, execution ran past `SWAPGS` and faulted. `interp_step()` in `src/interp.c` now raises `#DB` with `DR6.BS` (`1 << 14`), and `jit_run()` interprets while `TF` is set.

## Fast-path MMIO

Profiling a 23-minute Ubuntu 26.04 install (`-s` on core 0) showed 1.52M slow MMIO traps (two VM exits each plus `recover()`, interpreter, and `pc_lock()`), dominated by AHCI (queue depth 1 without NCQ, where most accesses are register reads/writes rather than `PxCI` DMA) and the e1000e NIC (NAPI interrupt/tail/stats reads). `pc_mmio_fast()` previously handled only the Local APIC and HPET counter reads.

- `pc_trylock()` / `pc_tryunlock()` in `src/pc.c` take `dev_mu` without calling `jit_out()`/`jit_in()` or blocking, keeping `core.run == 1`.
- `q35_mmio_fast()` in `src/q35.c` handles `pc_mmio_fast()` first (lock-free), then under `pc_trylock()` fast-paths PCI ECAM reads, AHCI reads and pure register writes (deferring `GHC`, `HBA_IS`, `PxIS`, `PxIE`, `PxCMD`, `PxSCTL`, `PxCI`), Bochs VGA BAR2 reads (excluding VBE `0x500..0x51f` and `R_CHANGES` at `0x624`), IOAPIC reads and `IOREGSEL` writes (deferring `IOWIN`/`EOIR`), and `net_mmio_fast()` in `src/net.c` (BAR0 reads except `ICR`, BAR3 MSI-X reads, and pure BAR0 writes; `RDT` only when not stalled). Any unaligned access spanning two 32-bit registers or contended lock falls back to the slow path.
- **In-place MMIO safety:** `pc_mmio_fast()` samples `TMR` before clearing `ISR` on LAPIC EOI and misses on level EOI so the slow path notifies the I/O APIC; `ICR` delivery uses `trylock` on the sleep mutex and falls back on contention. In one 4-core `smp.x86` run, 376,244 of 390,005 MMIO traps (96.5%) took the fast path.
- **Network RX-ring backpressure:** `rxmiss`/`rxnodesc`/`rxstall` counters in `src/net.c` record normal flow control when the guest's e1000e RX ring temporarily lacks descriptors. No packet is dropped: `pump()` stops advancing `f->sent` and resumes on the next `RDT` write.

## Serial / UART FIFO (`src/pc.c`)

- The front 16 bytes of each UART's existing producer ring act as an immediately refilled FIFO, with further host bytes waiting upstream. `RDA` takes priority over receive timeout and `THRE`. The 4-character timeout is computed from divisor, data bits, parity, and stop bits (divisor 0 treated as 1).
- TX batches up to 16 writes and drains a short burst after one idle character, waking core 0 on the first byte in case it is the only byte in a burst. Overdue TX also drains on `LSR` reads, keeping both empty bits clear while bytes remain queued.
- Internal loopback is immediate and limited to 16 FIFO bytes; switching loopback finishes the previous burst.
- Optional snapshot record `pc.tx` stores pending TX without changing the legacy `pc.uart` layout. Restore uses one fresh timestamp per UART for character timers and the initial IRQ check, masks `FCR` to `0xc9`, and clears `THRI` for pending TX so nothing drains before `guest_load()` restores the COM2 parser.
- In a diskless 9600 8N1 probe sending 1,600 zero bytes with only TX-empty IRQs enabled, batching reduced rising edges from 1,601 (`FCR=0`) to 101 (`FCR=1`).

## WebDAV and shared folders

- **Early-close race on rejected PUTs (`src/dav.c`):** When request headers alone justify a refusal (403/404/405/409/412), `reply_empty()` disables keep-alive and closes immediately so an unread request body is not parsed as the next request. A client that writes headers and body separately and gets descheduled between writes can see `EPIPE` or `ECONNRESET` on the body write even though the error response is already queued. This is expected server behavior; `tests/check_dav.c`'s `rejected_put()` tolerates `EPIPE`/`ECONNRESET` after retrying `EINTR` while keeping headers and ordinary bodies strict.
- **Live shared folders:** `dav_shares_set()` in `src/dav.c` updates `shares_spec` atomically with a generation counter. Workers check the generation after reading each request's headers and reload their owned snapshot if changed; an explicit empty value stays empty. Live additions via FIFO/menu are capped at 8 folders (startup lists allow 32) and reject the resolved filesystem root or paths overlapping the staging directory.
- **Persistence:** Essplode passes `SF_SETTINGS` pointing to `machine.json`; without it, live edits are session-only. `app/Models.swift` honors an explicit empty `shares` array even when a legacy `share` key is present.
- **Explorer notifications (`src/guest.h`, `src/guest.c`):** Frame type 19 (`GUEST_TYPE_OPEN`) opens a folder on `Z:` or refreshes the drive; the first live addition also sends the type 4 map reply because `sftools.exe` queries once at startup. Components are validated up to 255 UTF-8 bytes, rejecting control characters and DOS device stems even with extensions.

## Guest tools channel, clipboard images, and drag-out

See [ARCHITECTURE.md](ARCHITECTURE.md) for the COM2 framing overview and RTS flow control.

- **Current frame types (`src/guest.h`):** 1 `CLIP`, 2 `DROP`, 3 `DONE`, 4 `SHARE`, 5 `TIME`, 8 `POS`, 9 `CURSOR`, 10 `SIZE`, 11 `CLIPIMG`, 12 `CLIPFILES`, 13 `FILES` (drag-out/file-export negotiation and clipboard manifest), 14 `DRAG` (arm/cancel/manifest), 15 `READY`, 16 `FAILED`, 17 `IMGSHARE` (WebDAV-staged image offer), 18 `CLIPCHG` (guest clipboard changed/cleared), 19 `OPEN`, 20 `ALIVE` (tools heartbeat without pointer placement).
- **Clipboard image staging (`src/cliphash.h`, `src/drop.c`, `src/window.m`):** When guest tools advertise `IMGSHARE` (type 17), the Mac stages `image.png` and `image.bmp` (32 MiB cap each) in the read-only `/_drop/<batch>/` WebDAV route instead of streaming megabytes over COM2. `SF_DROP=0` still forbids file staging while allowing clipboard images. `src/cliphash.h` compares SHA-256 over typed UTF-8, normalized sRGB premultiplied RGBA pixels with width, or file-URL metadata (path, size, mtime) because pasteboard change counts alone miss identical republishes.
- **Windows files to Mac (`/_out`):** `src/dav.c` reserves `/_out`, allows only `MKCOL` and `PUT` below validated IDs, and blocks `MOVE`/`COPY` into it. `src/drop.c` renames completed batches atomically without overwriting earlier ones. `tools/guest/sftools.c` streams `CF_HDROP` items over WinHTTP (refusing reparse points) and registers a nonactivating layered `IDropTarget` only while the Mac pointer is outside with the left button held; `DragEnter` reports no Windows drop effect, and `window.m` publishes copy-only file promises with a 10-minute timeout and releases Windows' button at handoff. The private staging directory persists until normal emulator exit.

## Pointer, keyboard focus, and steering

See [USB.md](USB.md) for the virtual HID tablet.

### Relative PS/2 motion scaling

There is no fixed divide-by-two in the emulator's PS/2 path: FIFO `mouse` negates Y once, and capture accumulates fractional `NSEvent` deltas. Each axis uses -255..+255 to avoid ambiguous negative zero at -256; overflow stays queued. `E6`/`E7` are acknowledged without changing the mapping (`E7`'s nonlinear 2:1 curve is unimplemented), `E8` stores resolution, and `F3` recognizes sample rates 200/100/80 for wheel ID 3. If 100 counts cover 50 desktop pixels, the gain is downstream (libinput's adaptive profile ranges from 0.3× to 3.5×).

### Windows 11 EPP nudging (`src/q35.c`)

Without guest tools (`control: route relative`), the 120-target 60 Hz sweep originally failed on Windows 11 with a mean error of 138.7 px (19/120 within 4 px). Root causes:

1. **Sub-pixel 0-px stalls under Enhance Pointer Precision (EPP):** Small relative packets (`|sx| <= 2 && |sy| <= 2`) produce ~0.35–0.7 px/count with a fractional accumulator, often moving 0 whole pixels. Waiting `pt_wait = 30` frames (~500 ms) per 0-px nudge froze steering across ~90 of 120 sweep steps.
2. **Mid-screen overshoot doubling:** `pt_kx *= 2` fired on 1 px mid-screen overshoots instead of only at screen edges, inflating gain to 3–5× and triggering more 1–2 count nudges.
3. **Unsmoothed single-sample gain and truncated `counts()`:** A 2-count move yielding 1 px dropped gain to 0.5×, causing a limit cycle.
4. **Cross-thread reads:** `q35_point()` previously read `disp.x`/`disp.y` off the vCPU thread.

Fixes in `src/q35.c`: edge-only overshoot doubling; exponential gain smoothing (`0.4 * k + 0.6 * g` for `|counts| >= 4`, clamped `>= 1.0f` and blended gently for smaller counts); `steer_poll()` serialized under `pc_lock` via `pt_dirty`; one nudge per frame, never while unflushed, accumulating unlanded counts; landing-latency-aware wait for tiny nudges and ~1.5 s wall-clock give-up; `counts()` rounded with `0.95f` for gaps `<= 24` px and `0.90f` otherwise. After the fix, Windows 11 dropped from 138.7 px to 4.5 px (118/120 within 4 px; the remaining two are ~710 px jumps exceeding the 200-count packet cap). Under noisy repeated sweeps on a busy Mac, median is 106–111/120.

### Intermittent `guest_pos_ok()` drops (`src/guest.c`, `src/q35.c`)

On Windows while `sftools.exe` stays connected, `steer_locked()` calling `guest_pos_off()` is the only path that clears `pos_ok`. Root causes that caused sporadic `route relative` fallbacks and the corresponding fixes:

- **COM2 purge dropped `GUEST_TYPE_POS`:** `sender()` cleared `pos_pending` before checking `tx()`; it now re-arms up to `pos_retries < 2` when `gen == g && purgegen != pg`.
- **Mode-change clamping:** `q35_native()` updates `disp_w`/`disp_h` immediately while Windows takes seconds to switch modes. `pos_on_resize()` now resets steering state and grants a 5 s grace (`pos_resize_until`, covering Windows 10's 4.5 s retry window).
- **Hidden cursor burned grace:** `disp_reg()` sets atomic `disp_hid` when `disp.on` becomes 0 so even a `1 -> 0 -> 1` toggle between vblanks resets `pos_since`.
- **Transient vs blocking traffic:** `guest_pos_busy()` distinguishes blocking non-POS transfers (`2`: `inframe || pause_tx`) from transient `pos_pending || sending` (`1`), preventing a transient flag from burning the post-drain delivery grace.
- **Timeout scaling and recovery:** `pos_miss` scales to `max(60, hz)` instead of a fixed 60 vblanks, and `sftools.exe` sends hellos every 1000 ms (matching Linux `sfagent`). `native_pending` sends `GUEST_TYPE_SIZE` once on connect/reset instead of on every periodic hello.
- **Software-cursor lease poisoning:** `software_until` and `hello_until` use monotonic milliseconds (`now_ms()`). `GUEST_TYPE_SIZE 'R'` clears `software_until` so an expired lease cannot permanently poison later pixel-mode hellos.

### Focus, Command-tap, and capture hysteresis (`src/window.m`)

- `pointAt:` shares aspect-fit conversion across movement, uncaptured presses, and key-window activation; presses submit their position before the PS/2 button event.
- `flagsChanged:` tracks modifiers held before/during Command and compares HID key-down age against uptime since Command-down so delayed dispatch or macOS-intercepted shortcuts (e.g., Command-Space) do not emit a spurious Windows-key tap.
- Before any guest pointer has been seen, the first click captures immediately. After one has been seen, capture requires 500 ms of continuous hiding so brief cursor hides while typing do not lock the mouse.

## USB and virtual HID tablet (`src/xhci.c`, `src/usb.h`)

See [USB.md](USB.md) for usage and controller limits.

- **Multi-port layout:** Port 1 (USB 2.0, full speed) holds the virtual HID tablet (`5346:0002`); port 2 (USB 2.0) and port 3 (USB 3.0) hold physical passthrough devices. `outstanding` counts only host requests so a busy passthrough device cannot starve the tablet, and `cancel_ep()` checks per-slot `kind`.
- **Default policy:** `usb_xhci_enabled()` keeps xHCI opt-in (`XHCI=1`, or `SF_TABLET=1` without `XHCI=0`). Keeping `XHCI` opt-in preserves suspend compatibility (`Machine.config` bit 6) and avoids changing the default device set for older Windows and scripts expecting no xHCI controller. When xHCI is on, `usb_tablet_enabled()` defaults the tablet on unless `SF_TABLET=0`.
- **Snapshot versioning (`"xhci2"`):** Tablet presence lives inside `"xhci2"` (`XHCI_SNAP_VER = 2`) rather than a new `Machine.config` bit, keeping existing `XHCI=1` snapshots resumable. Legacy `"xhci"` snapshots restore with the tablet off and USB 2.0 passthrough on port 1 for the rest of that resumed run; cold boot restores the tablet. `xhci_snap_ok()` validates the record before `transfer()`.
- **Routing (`q35_pointer_route()`):** Priority is `"tools"` (`guest_pos_ok()`), then `"tablet"` (`usb && xhci_tablet_active()`), then `"relative"`. `xhci_tablet_active()` checks `on && !stopped` on interrupt IN DCI 3 (not whether a TRB is currently pending) so routing does not flicker between completions.

## Sound and HDA pacing (`src/hda.c`)

Previously, the CoreAudio callback (`hda_render()`) incremented `ticks` and woke `dma_thread`. Callback jitter coupled straight into guest DMA/IRQ timing, and when CoreAudio stopped pulling (lid closed or output device lost), `LPIB` and BDL completion interrupts froze, stalling Linux/PipeWire's audio clock.

- **Host monotonic-clock pacing:** `hda_poll_paced()` advances on `host_ns()` with a decoupled SPSC ring (`RING = 16`, 5 ms blocks of 240 frames at 48 kHz, bit-exact with no resampling). The producer updates `tail`; `hda_render()` updates `head`.
- **Dynamic target and priming:** `PACE_TARGET = LEAD` (8 blocks, 40 ms) is the floor, with `pace_target` able to grow for larger output callbacks and decay back down. Starting an output stream sets generation-tagged `prime_gen`; `hda_render()` outputs silence until depth reaches target and clears `prime_gen` with CAS so rapid stream restarts cannot clobber a newer generation.
- **Rate loop:** Outside priming and fallback, an EMA (`alpha = 1/64`) smooths depth error and applies `PACE_KP_PPM = 1000` ppm/block, clamped to ±5000 ppm (±0.5%), advancing `next_due_ns += period` to avoid drift. Stopping `OUT` calls `pace_reset_ctrl()` even if `IN` remains active so `IN` is never left paced at `OUT`'s stale correction.
- **Timer fallback:** After `PACE_FALLBACK_NS` (50 ms) without pulls while active, the pacer resets correction to 0 ppm, keeps advancing `LPIB`/posbuf/IRQs at nominal rate, and drops samples. On recovery, `hda_render()` drains the frozen ring *before* storing `last_pull_ns`, avoiding stale pops and overflow drops. `hda_pause_output(0)` refreshes `last_pull_ns` when not already in fallback so live snapshot saves >50 ms do not trigger a bogus fallback.
- **Sleep safety:** Gaps over 250 ms rebase `next_due_ns = now`; each poll generates at most `PACE_MAX_BURST = 8` blocks.
- **`CORBRPRST` handshake (Intel HDA 1.0a §3.3.21):** Treating `CORBRP` bit 15 (`0x4b`) as self-clearing caused Haiku's `hda` driver to fail with `CORB read pointer reset not acknowledged`. Writing 1 now resets `CORBP` to 0 and holds bit 15 at 1 until software writes 0 (`RIRBWP` remains self-clearing).

## Virtual battery and AC adapter (`src/battery.c`, `src/acpi.c`)

- Enabled by default (`SF_BATTERY=0` omits the ACPI devices and keeps the DSDT byte-identical). `battery_init()` performs the initial IOKit Power Sources read synchronously before vCPUs start (so cold boot and `-r` never see zeroed registers), then polls every 5 s on a detached thread.
- Read-only 32-byte SystemIO block at `0x680..0x69f` (`BTRG`) with lock-free `_Atomic u32` reads (writes ignored). When IOKit reports percentage (`max <= 100`), capacity scales to a nominal 50,000 mWh / 11,400 mV pack so rate-derived ETA has low quantization error; `max > 100` passes through raw.
- Desktop Macs expose `AC__` (`ACPI0003`, `_PSR = 1`) and hide `BAT0` (`PNP0C0A`, `_STA = 0`). `_BIF`/`_BIX` compute Warning (`BFCP / 10`) and Low (`BFCP / 20`) dynamically via AML `Divide` so raw capacities under 5000 mWh stay valid.
- **No GPE/SCI notifications:** `src/pc.c` has no GPE0 block or `_GPE` scope (only fixed PM1 power/sleep buttons on IRQ 9), so guests poll `_PSR`/`_BST` periodically. A read-latch for cross-register `_BST` skew was intentionally omitted because individual 32-bit reads are atomic and any skew self-corrects on the next poll.

## Optical drives and disk activity light (`src/q35.c`, `src/window.m`)

- AHCI exposes 7 ports inside its existing 4 KiB BAR5: port 0 main disk, port 1 CD, port 2 `CD2`, ports 3–4 `DISK2`/`DISK3`, ports 5–6 `CD3`/`CD4`. Eject keeps the link up. `CD3`/`CD4` use a separate optional snapshot record to preserve the legacy AHCI record format.
- `q35_disk_read_bytes()` / `q35_disk_write_bytes()` count completed guest data transfers (excluding errors, `IDENTIFY`, flush, and `TRIM`). `SF_DISKLIGHT=1` enables the title-bar indicator on a 125 ms timer, prioritizing writes in mixed intervals.

## Firmware artwork (`tools/fw/logo.py`)

`tools/fw/logo.py` replaces the boot logo inside `edk2-x86_64-code.fd` using only Python's standard library.

- The installed OVMF image has no traditional `7bb28b99-61bb-11d5-9a5d-0090273fc14d` RAW BMP file; its logo lives in `LogoDxe` (`f74d20ee-37e7-48fc-97f7-9b1047749c69`) as a PE32+ `HII/EFI/BIN` resource inside the LZMA-compressed DXE FV (`9e21fd93-9c72-4c15-8c4b-e77f1db2d792`).
- The tool expands `.rsrc` in 4 KiB pages, moves `.reloc`, updates PE headers, and recompresses with LZMA1 (`lc=3, lp=0, pb=2`, 4 MiB dictionary vs 16 MiB original). It keeps the SEC FV byte-identical and supports RAW BMP sections on images that have them.
- Unexpected PE layouts, signed `LogoDxe` images, ambiguous logos, or growth beyond free FV space fail before publication.

## Shaders and Metal renderer (`src/render.m`, `src/sm4.c`, `src/sm3.c`)

- **Shared `MTLDynamicLibrary` prelude:** `sm4_prelude_source()` and `sm3_prelude_source()` extract helper functions (with explicit `float`/`float2`/`float3`/`float4` overloads for `sat`, since templates cannot be exported from a dynamic library) behind macros so `sm4_msl()`/`sm3_msl()` stay self-contained while `init_prelude()` compiles the helpers once at startup into `MTLDynamicLibrary` (safe math mode). Serialized libraries cache under `~/Library/Caches/Superfast/sfprelude-<GPU name>-<osVersion>-<fnv1a64>.metallib` (bypassed by `GPU_COLD=1`, disabled by `SF_NO_DYNLIB=1`).
- **Preloaded libraries:** `attach_prelude()` sets `vertexPreloadedLibraries` / `fragmentPreloadedLibraries` only when the corresponding function exists (depth-only passes have no fragment function). Compiled pipelines are kept by Metal's own cache. An `MTLBinaryArchive` of our own was removed: macOS refuses to save pipelines that use a dynamic library ("unexpected dynamic libraries") and leaves temporary files behind on each attempt.
- **Shader language:** translated shaders are compiled as MSL 2.4. In the newest language each texture type that a shader names costs Metal's compiler about 0.1 s, because it reads every member the type has; in 2.4 the same takes 10 ms. A shader that 2.4 does not take (texture atomics) is compiled again in the newest language.
- **No dropped draws:** Early async-skip approaches that dropped guest draws/dispatches while pipelines compiled were removed. Instead, `foresee()` starts compute PSO compilation at shader creation, and `preflight_submission()` kicks off render/compute PSO compilation asynchronously before `decode()`. First use waits for any still-running compile job (`SF_SHADERSTAT=1` reports wait times); speculative failures retry once non-speculatively, and fences still retire strictly in FIFO order.

## Linux display (`VGPU=1`) and window drags (`src/vgpu.c`, `src/screen_diff.h`, `src/window.m`)

See [LINUX.md](LINUX.md) for setup and `VGPU=1` overview.

- **Beat-frequency judder:** `virtio-gpu` has no host vblank interrupt; GNOME Mutter paces its own 60 Hz frame clock. Polling at 60 Hz on a 120 Hz ProMotion display causes 33.3 ms hitches while the native `NSCursor` moves smoothly at 120 Hz. `src/screen_diff.h` boosts `CADisplayLink` up to 120 Hz and bypasses the `period * 3 / 4` throttle only for 250 ms after a new `s.seq` flush (`screen_vgpu_boost()`), keeping idle desktops and Bochs/UEFI at 60 Hz.
- **Zero-copy scanout:** Previously, `cmd_transfer_to_host_2d()` called `backing_read()` per row and `scanout_publish()` copied the whole frame again under `pc_lock` (32.7 ms/s at `3456x2160`). Full-width contiguous transfers now copy directly from `cpu->ram`, and full-width top-aligned BGRX/BGRA scanouts (`w >= 640 && h >= 480`) allocate backing via `res_alloc_data()` (`mmap`, capped at `MAX_MMAP_RES = 8`) and swap pointers with `scan_buf[NSLOTS]` (`NSLOTS = 7`), preserving padded tail rows when `h < r->h` (Mesa/`llvmpipe` pads heights to multiples of 32/64).
- **Measured effect (Fedora 45 GNOME 60 Hz window drag):** Total `vgpu` time under `pc_lock` dropped from 8.6–12.3 to 4.1 ms/s at `1280x800`, 20.6–21.0 to 9.7–9.8 ms/s at `1728x1080`, 33.0–33.9 to 17.2–18.5 ms/s at `2560x1440`, and 82.5 to 33.5 ms/s at `3456x2160` (`scanout_publish` dropped to 0.0 ms/s at all sizes; `3456x2160` locked to 61 flushes/s vs 44–58).
- **Main-thread present (`src/window.m`):** `s.seq != 0` skips full-frame `memcmp`/`memcpy`; `NSURF` grew from 3 to 4; scalar `| 0xff000000u` became NEON `vorrq_u32` (M4 Max microbenchmark: 2.2–2.5× faster, e.g., 1.15 → 0.46 ms/frame at `3456x2160`). `ScreenState` tracks `copy_cap` and `copy_w`/`copy_h` independently so switching from `virtio-gpu` back to Bochs at the same resolution never suppresses a redraw.

## Fedora 45 Workstation Live ISO quirks (`app/Store.swift`, `tools/linux/`)

- **No `OEMDRV` / `inst.ks=` autodiscovery:** Fedora Workstation Live uses a `dmsquash-live` dracut initrd, not an Anaconda netinstall initrd, and `/usr/sbin/liveinst` refuses kickstart files. However, Anaconda itself honours kickstart when invoked *without* `--liveinst` using `liveimg --url=file:///run/initramfs/live/LiveOS/squashfs.img`.
- **Automated flow (`app/Store.swift`):** `createFedoraMachine` builds an `oemdrv.iso` labeled `OEMDRV`. At boot, `start()` watches `serial.txt` for GRUB's `executed automatically`, selects entry 0, appends `console=ttyS0 systemd.unit=multi-user.target`, logs in as `liveuser` (no password), mounts `/dev/disk/by-label/OEMDRV`, runs `setenforce 0`, and launches `anaconda --kickstart /mnt/oem/ks.cfg --cmdline --noninteractive`. End-to-end unattended install completed in ~6m 50s (vs ~40 min on Ubuntu 26.04.1).
- **Quirks and hardening:** `ksQuoted()` strips `:` (rejected by `useradd -c`) and escapes only `\"` and `\\` (matching `shlex.split` in pykickstart). `sanitizedTimeZone()` rejects leading `-`/`/`. `detectISO()` checks volume label/application ID for Fedora Workstation Live rather than generic preparer metadata. `tools/linux/install.sh` disables IBus on RPM systems via `systemctl --global mask org.freedesktop.IBus.session.GNOME.service` and runs `restorecon` when SELinux is present. GNOME Workstation may ignore an ACPI power-button press behind a confirmation dialog or inhibitor when a session is active.

## Haiku guests (`src/q35.c`, `tools/haiku/`)

- **ATAPI `READ CAPACITY (16)` (`0x9E`):** Haiku probes the DVD-ROM with `SERVICE ACTION IN (16)` / `READ CAPACITY (16)` (`0x9e 0x10`). Without it, `packet()` returned Illegal Request five times at boot. `src/q35.c` now returns the 32-byte SBC-3 response (64-bit last LBA, 2048-byte block size).
- **Default `4096x2160` GOP mode and `SF_GOP_FIT=1`:** OVMF's `QemuVideoDxe` derives its initial mode from Bochs EDID (`edid_make()`) and populates its mode list from every 32-bit mode fitting `VBE_DISPI_INDEX_VIDEO_MEMORY_64K * 64 KiB` (ignoring `VBE_DISPI_GETCAPS`, with no `fw_cfg` knob). Haiku's `haiku_loader.efi` switches GOP to the largest mode by pixel area, so without a cap it picks `4096x2160x32`. When `SF_GOP_FIT=1`, `q35_reset()` seeds the display size from `SF_DISPLAY` on the first reset and caps `vbe_rd(10)` (`gop_vram_64k`) to `ceil(w * h * 4 / 65536)` while the display memory itself keeps its size. `app/Store.swift` sets `SF_GOP_FIT=1` only for Haiku (`0` otherwise so it never leaks to Windows/Linux).
  - **1440×900 rounding tie:** `1440x900x32` rounds up to `80 * 64 KiB` (5,242,880 B), which also fits `1280x1024x32`. Because `1280 * 1024 > 1440 * 900`, `haiku_loader.efi` picks `1280x1024` for `SF_DISPLAY=1440x900`.
- **Haiku guest agent (`tools/haiku/sfagent.cpp`):**
  - Haiku's `/dev/ports/pc_serial1` ignores `O_NONBLOCK` (and `VMIN=0, VTIME=1`) on `read()`, and `FIONREAD` returns `Invalid Argument`, though `poll()` works. Looping `read()` until `EAGAIN` blocks and freezes the serial thread; `sfagent.cpp` issues exactly one `read()` per `POLLIN` and one `write()` (up to 4096 B) per `POLLOUT`.
  - Haiku uses `XHCI=1` (inbox USB HID tablet) for absolute pointer and sends no `GUEST_TYPE_POS` hellos; it sends empty `GUEST_TYPE_ALIVE` (type 20) every 3 s so the host knows tools are running without enabling placement.
  - Haiku R1~beta6 has no built-in WebDAV filesystem client (only `curl`/`wget` over HTTP/WebDAV, plus kernel `nfs`/`nfs4`), and UEFI GOP `framebuffer.accelerant` lists only the single boot mode. The Mac's shared folder is therefore a file system of its own, `sfshare` (`tools/haiku/SHARE.md`).
  - `app/Store.swift` skips the Windows Space-key boot-prompt loop for Haiku, and `detectISO()` checks the volume label (not `preparer`) so discs merely built on Haiku stay `"unknown"`.
