# AVX and AVX2: what is there, and the order to add the rest

Stage one decodes and interprets the 128-bit AVX instructions. Stage two adds the 256-bit registers and XSAVE, which
systems save them with. Stage three adds the 256-bit instructions, AVX2, FMA and F16C. All are from 2026-12-23. Stage four
translates most of them in the JIT. **On by default since 2026-12-29**, on Macs with FEAT_AFP (M4 and later); others have no AVX. The purpose is programs that need
AVX, not speed: Apple's vector units are 128 bits wide, so a 256-bit instruction takes two of each step.

## What exists today

- **Decoder** (`vex_form` in `src/decode.c`): the 2- and 3-byte VEX prefixes and every instruction of AVX, AVX2, FMA3 and F16C,
  as `O_AVX`. `opc` is the number of the matching SSE form, `sub` is `VEX.vvvv`, `ssz` says whether that is an operand, and
  `vex` holds `L` and `W`. The scalar forms ignore `L`, so it is 0 for them. A gather's `index` is a vector register. It is an
  operation of its own because `simple_ix` in `src/jit.c` is indexed by the SSE number. BMI1/BMI2 stay `O_SSE` and are always on.
- **Interpreter** (`avx` in `src/interp.c`): three-operand forms run the SSE code on a copy of the first source. Only the
  aligned moves check alignment.
- **256 bits** (`src/avx.h`): most forms run the 128-bit code twice, on the low halves and then on the high ones, and put every
  register back if the second faults. `avx_wide` has what does not work by halves (permutes, conversions that change the
  size, VPTEST, ...) and what SSE lacks (FMA, F16C, gathers, masked moves, variable shifts).
- **State**: `CPU.yh` holds bits 128-255 of the YMM registers and `CPU.xcr0` is XCR0. Translated SSE code
  leaves the upper halves alone, as it must. A 128-bit AVX instruction
  clears the upper half of the register it writes (`avx_dst`), and AVX is `#UD` until the system sets CR4.OSXSAVE and XCR0.
- **XSAVE** (`xstate` in `src/interp.c`): XSAVE, XSAVEOPT, XRSTOR, XGETBV and XSETBV for x87, SSE and AVX state. XSAVEOPT leaves
  out what is in its first state, not what has not changed since XRSTOR. XSAVEC and XSAVES are not there.
- **Suspend files**: the new state is a record of its own (`avx.N`), written only with AVX on, so older files still load. A
  resumed machine keeps the AVX it was suspended with, whatever the switch says; only a Mac without FEAT_AFP refuses one with AVX.
- **The switch**: `SF_AVX=2`, the default, puts XSAVE, OSXSAVE, leaf 0xD, AVX, AVX2, FMA and F16C in CPUID, so programs use them.
  `SF_AVX=1` runs the instructions but hides all except XSAVE. With `SF_AVX=0` every one of them is `#UD`.
  CPUID in 32-bit code never names AVX, AVX2, FMA or F16C: they are not translated there, so SSE is much faster. A 32-bit system does not see XSAVE either.
- **JIT** (`src/avxjit.h`): in 64-bit code with 64-bit addresses. The low halves are ARM's v0-v15, as for SSE, and the SSE
  translation does each half. The high halves stay in `CPU.yh` and are loaded and stored around each instruction; `yzero`
  remembers which of them the block has cleared. A block looks once at `CPU.avx_slow` (set from CR0.TS, CR4.OSXSAVE and XCR0
  whenever the interpreter has run) and leaves for the interpreter if AVX may not run. A 256-bit store that crosses a page
  first probes both pages with an atomic OR of zero, so that it writes all or nothing.
  Still interpreted: masked moves, F16C, VDPPS, VMPSADBW, gathers with some elements masked out, and all AVX in 32-bit code.
  A translated gather loads everything before it changes a register, so after a fault no element is marked as done; a
  processor may keep the finished ones. The instruction starts again either way.
- **XSAVE, XSAVEOPT and XRSTOR** of the kernel run in the VM (`vm_xs` in `src/vmfault.c`); unusual cases go to the interpreter.
- **Not there**: AVX-512, the 256-bit forms of AES and PCLMULQDQ (features of their own), and AMD's FMA4.
- **Checked against LLVM's disassembler**: all 51,072 combinations of map, prefix, opcode, `W`, `L`, unused or used `vvvv`
  and memory or register operand decode alike in 64-bit code, and the same in 32-bit code, where the top bit of `VEX.vvvv`
  is ignored in an operand but must be set when the field is unused.
- **Known gaps, shared with the SSE code**: MASKMOVDQU writes byte by byte, so one that faults halfway has written the first
  bytes (it writes them again when it restarts). One 16-byte half of an operand that
  itself crosses the 4 GiB end in 32-bit code does not wrap around.
- **Where Rosetta 2 differs from Intel's manual**, and the tests keep away or check the rule by hand: VPSLLVQ and VPSRLVQ look at
  32 bits of the 64-bit counts, and VCVTPS2PH does not ignore the upper bits of its immediate.
- **In Windows 11** (`sh tools/check/avx.sh BINARY`, about 10 minutes): 12 threads on 4 cores run 256-bit AVX2 and check their results
  and the whole YMM registers, which each fills with values of its own. All are right with `SF_AVX=1`: Windows 11 sets XCR0 to
  7 without the AVX bit in CPUID. The program gets an illegal instruction without the switch.

## Prerequisites, in order (none of them optional)

1. **Done: interpreter-first 128-bit VEX.** Three-operand
   forms take the first source from `VEX.vvvv` (`Insn.sub` today), which the legacy SSE paths in
   both engines do not model: dest is the ModRM.reg, sources are vvvv and r/m. Scalar forms
   (`VMOVSS/SD`, `VADDSS`, …) merge into the destination differently from their legacy forms
   (upper bits come from vvvv, not from the register being written), so they need their own cases,
   not a reused legacy path.
2. **Done (the AVX bits in CPUID with `SF_AVX=2`): 256-bit state, XSAVE and only then CPUID.** Widen the vector registers (both 128-bit halves
   in the interpreter and in `vm.S`, lane-by-lane in the JIT — ARM NEON registers are 128-bit,
   and `v16`–`v19`/`v30`/`v31` are scratch/constants today, so a YMM in the JIT is two NEON ops
   or a spill), add XCR0 + XGETBV/XSETBV + XSAVE/XRSTOR (leaf 0xD sizes: 512-byte legacy area +
   256-byte YMM area), and make FXSAVE keep its old meaning (low halves only). Advertise
   CPUID.1 AVX/OSXSAVE and leaf 7 AVX2 **last, in the same commit as working XSAVE**: Windows
   checks OSXSAVE + `XGETBV(0) & 6 == 6` before touching YMM, and uses XSAVE for thread context
   switches — advertising AVX before XSAVE works would corrupt YMM state across switches.
   Leaving the bits off after decoding works is also legitimate: only unconditional AVX code
   benefits, gated code stays on SSE. FMA (leaf 1 ECX bit 12) stays off until tier 3 below works.
3. **Done: decoder plumbing.** A field for `L` in `Insn`, and VSIB addressing for gathers.

## Instruction priority (what Windows 11 games will hit first)

All of tiers 1 to 4 run, except EVEX; the JIT list above says what is not translated.

Ordered by how early real code reaches each group once CPUID-gated AVX paths turn on, not by
encoding order. Tiers 1–2 are intrinsics/compiler output in math, physics, animation,
audio and media code (DirectXMath AVX paths, PhysX/Havok/Bullet-style solvers, Unity
Burst/IL2CPP and UE5 compiled helpers, codec kernels).

### Tier 1 — first AVX functions emitted by compilers and libraries

- `VZEROUPPER` (`C5 F8 77`): in the epilogue of nearly every AVX-compiled function. Without it
  nothing AVX survives its first return. (`VZEROALL` is rarer.)
- Loads/stores and zeroing: `VMOVAPS`, `VMOVUPS`, `VMOVDQA`, `VMOVDQU` (128-bit forms first),
  and the zeroing idiom `VXORPS`/`VXORPD`/`VPXOR xmm,xmm,xmm` that compilers emit instead of a
  load of zeros.
- 128-bit FP arithmetic, three-operand: `VADDPS`, `VSUBPS`, `VMULPS`, `VDIVPS` and the `PD`
  twins, plus scalar `VADDSS/SD`, `VMULSS/SD`, `VSUBSS/SD`, `VDIVSS/SD`.
- Scalar moves and compares: `VMOVSS`, `VMOVSD` (three-operand merge forms), `VUCOMISS`,
  `VCOMISS`, `VUCOMISD`, `VCOMISD` (flags), `VCMPPS/PD` with an immediate predicate, and
  `VMOVMSKPS/PD` (sign-bit extraction driving physics/material branching).

### Tier 2 — 256-bit core (AVX), needed as soon as a gated kernel picks its wide path

- 32-byte moves: `VMOVAPS`, `VMOVUPS`, `VMOVDQA`, `VMOVDQU` (load and store, aligned and unaligned).
- Wide FP: `VADDPS/PD`, `VSUBPS/PD`, `VMULPS/PD`, `VDIVPS/PD`, `VADDPSS`, `VMINPS/PD`,
  `VMAXPS/PD`, `VSQRTPS/PD`, `VRCPPS`, `VRSQRTPS`.
- Lane joins: `VPERM2F128` (`0F3A 06`) — the join after every 256-bit unpack/shuffle sequence —
  plus `VINSERTF128`/`VEXTRACTF128` (`0F3A 18/19`) bridging 128- and 256-bit code and returns.
- Broadcasts: `VBROADCASTSS`, `VBROADCASTSD`, `VBROADCASTF128` (`0F38 18/19/1A`) — constant and
  scalar splats in math/physics kernels.
- Conversions and test: `VCVTDQ2PS`, `VCVTPS2DQ`, `VCVTTPS2DQ`, `VCVTPD2PS`, `VCVTPS2PD`,
  `VTESTPS/PD`, `VSHUFPS/PD` (immediate shuffle).

### Tier 3 — AVX2 integer and FMA (only relevant with the AVX2/FMA CPUID bits on)

- 256-bit integer logic and arithmetic: `VPADD`/`VPSUB` (B/W/D/Q), `VPAND`, `VPANDN`, `VPOR`,
  `VPXOR`, `VPMULDQ`, `VPMUDQ`-family (`VPMULLD`, `VPMULUDQ`, `VPMADDWD`),
  `VPACKSSDW`/`VPACKUSWB`/`VPACKUSDW`, saturating adds/subs.
- Variable and immediate shifts: `VPSLLW/D/Q`, `VPSRLW/D/Q`, `VPSRAW/D` (by an XMM count and by
  immediate, including the `0F 71/72/73` groups under VEX).
- Permutes and shuffles: `VPERMD`, `VPERMPS`, `VPERMQ`, `VPERMPD`, `VPSHUF` (immediate),
  `VPSHUFB` (byte table shuffle, all widths), `VPMOVMSKB`.
- AVX2 broadcasts: `VPBROADCASTB/W/D/Q` (from memory; from a GPR is AVX2 too) and
  `VBROADCASTI128`.
- FMA3 if its bit is ever advertised: `VFMADD132/213/231PS/PD`, `VFNMADD…`, `VFMSUB…` and the
  scalar `SS/SD` forms. Widely emitted by `-march=AVX2 -mfma` matmul/physics code, but every
  user gates on the FMA bit, so leaving the bit off is safe until these exist.

### Tier 4 — hard, rare, do last (or never advertise the feature that needs them)

- Masked moves: `VMASKMOVPS/PD` (`0F38 2C/2E`) and `VMASKMOVDQU`. Occasional in memcpy variants
  and DirectXMath rarely; the hard part is that masked-off elements must not fault, so a JIT
  translation cannot be a plain load — it needs per-element fault suppression like the
  interpreter's.
- Gathers: `VGATHERDPS/PD`, `VGATHERQPS/D`, `VPGATHERDD/DQ` (`0F38 92/93`). VSIB addressing,
  indices in a vector register, masked-off elements must not fault. Used by ray tracers and
  sparse kernels, rarely by game runtime code. There is no separate CPUID gate for gathers —
  they ride on AVX2 — so libraries that check AVX2 and then gather are the risk; if gathers are
  not implemented, that risk stays (a `#UD` instead of a wrong result).
- EVEX / AVX-512: not needed for Windows 11 games (no Windows component requires it); leave the
  CPUID bits off and let gated code fall back. Do not start here.

## How to test it when it lands

- Extend `tests/check_vex.c` case by case as each tier decodes (today it pins the supported
  BMI forms and asserts every AVX form above is `O_UD`, so a half-landed decoder that quietly
  turned a 256-bit op into a 128-bit one fails loudly).
- JIT vs interpreter: fixed sequences in `tests/check_jit.c` style (like `check_io`/`check_x87cw`),
  one instruction followed by `hlt`, comparing all GPRs, all 32 bytes of every YMM, flags and
  memory, with the interpreter run first. Test data should span NaNs, ±0, subnormals and
  rounding modes in MXCSR, unaligned and page-crossing operands, and (for masked/gather forms)
  a masked-off element pointing at an unmapped page.
- `tests/check_avx.c` compares each encoding with Rosetta 2, which does run AVX. `tests/fixtures/avx.bin` holds its
  answers, so `make test` does not need Rosetta for this. After changing the cases, or the decoder's list of forms,
  record them again on a Mac that has Rosetta: `build/check_avx tests/fixtures/avx.bin build/oracle_ymm -w`. Without `-w` it
  checks both the interpreter and the file against Rosetta. The oracle loads and returns whole YMM registers.
- Before any CPUID bit is advertised: the checklist in `tools/check/` on a Windows 11 test copy, with a
  game or library binary that actually takes its AVX path, plus a thread-switch stress (YMM
  state must survive Windows context switches, which is the XSAVE test).
