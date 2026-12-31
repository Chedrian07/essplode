// SPDX-License-Identifier: GPL-3.0-only
// Direct3D 10 and 11 shader bytecode (shader models 4.0 to 5.0) to Metal's language.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { SM_PS, SM_VS, SM_GS, SM_HS, SM_DS, SM_CS };
enum { SM_CB, SM_TEX, SM_SRVBUF, SM_SAMP, SM_UAVTEX, SM_UAVBUF, SM_COUNTER }; // SRVBUF, UAVBUF: raw or structured, a Metal buffer; COUNTER: the hidden one of the UAV in that slot
typedef struct { uint8_t kind, slot, metal, dim, type, depth; uint32_t stride, size; } SmBind; // size: of a constant buffer, in registers; type: 3 int, 4 uint, else float
typedef struct {
    int stage, nbind, sizes; // sizes: Metal buffer index of the byte sizes indexed by Metal buffer slot, or -1
    uint32_t group[3], in, out, flat, sys; // masks of registers; flat: not interpolated; sys: inputs that are system values, not attributes
    uint8_t depth, coverage;
    uint8_t inputs, patch; // with record: registers in the scratch records of expand.h: vertex input and output, each with one more for system values, and patch constants. Suspended machines hold this struct: these two fill what was padding
    uint32_t maxout, instances, topology, primitive, icp, ocp, domain, partition, phases;
    uint8_t phase[64], factor[6], control, record;
    SmBind bind[96];
} SmInfo;
typedef struct { // what the neighbours in the pipeline need
    uint32_t in, flat;                // vertex shader: the pixel shader's input registers; the others that it writes are passed on as well
    uint8_t intype[32];               // vertex shader inputs: 3 int, 4 uint, 0 none, else float
    uint8_t rt[8];                    // pixel shader: 0 no target, 3 int, 4 uint, else float
    uint32_t color;                   // textures 0..31 that are compared but have no depth format
    uint16_t border;                  // samplers with a border colour that Metal does not have
    uint8_t dual, points, pull, replay, primitive, stream;
} SmLink;
enum { SM_BORDER = 32, SM_FUNC = 96, SM_SIZES = 112 }; // in the buffer of sizes, with color or border: colours and comparisons (+ 16: linear) of each sampler. Sampler 15 - k: white border for the kth in border, in the order of bind

typedef struct { uint32_t sysval, reg; uint8_t mask; } SmSig;

/* code: the token stream without a container. Returns the source to free(), or 0 with a reason in err. l may be 0 to learn info alone. */
char *sm4_msl(const uint32_t *code, uint32_t words, const SmSig *out, int nout, const SmLink *l, SmInfo *info, char err[160]);
/* As sm4_msl(), but when dyn is nonzero emits forward declarations only for linking against sm4_prelude_source(). */
char *sm4_msl_dyn(const uint32_t *code, uint32_t words, const SmSig *out, int nout, const SmLink *l, SmInfo *info, char err[160], int dyn);
/* MSL definitions of the shared SM4/SM5 helper functions (without #include <metal_stdlib>) for building an MTLDynamicLibrary. */
const char *sm4_prelude_source(void);
