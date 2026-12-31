// SPDX-License-Identifier: GPL-3.0-only
// Direct3D 9 to Metal's language: shader models 1.0 to 3.0, and the fixed functions when a program sets no shader.
// The caller (render.m) binds: vertex streams through stage_in attributes, constants in buffers, textures and samplers at their stage-local number (vertex textures 16..19, vertex samplers 0..3).
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Constant buffers, for a shader of either stage, at Metal buffer index 0 (the shader's own constants) and 1 (Sf9State). */
typedef struct {
    float c[256][4]; // c0..c255
    int32_t i[16][4];
    uint32_t b[16];  // not 0: true
} Sf9Const;
typedef struct {     // what Direct3D 9 does outside of the shaders; the same buffer for both stages
    float half[4];   // x, y: added to the position, times w (Direct3D 9's pixel centres are at whole numbers); z, w: 0
    float clip[6][4];       // user clip planes; in clip space with a vertex shader, in world space with fixed functions
    float fog[4];           // start, end, density, unused
    float fogcolor[4];
    float alpharef;         // 0..1
    float pointsize, pointmin, pointmax, pointscale[4]; // A, B, C, and the viewport's height
    float factor[4];        // D3DRS_TEXTUREFACTOR
    float bump[8][4], bumplum[8][4]; // D3DTSS_BUMPENVMAT00..11; LSCALE, LOFFSET, 0, 0
    /* fixed functions only */
    float world[4][4][4], view[4][4], proj[4][4], texture[8][4][4]; // rows, for row vectors as Direct3D has them
    float ambient[4], material[5][4]; // material: diffuse, ambient, specular, emissive, (power, 0, 0, 0)
    float light[8][7][4];   // of those enabled: diffuse, specular, ambient, position, direction, (range, falloff, theta, phi), (a0, a1, a2, type: 1 point 2 spot 3 directional)
    float stageconstant[8][4]; // D3DTSS_CONSTANT
    float tween[4]; // D3DRS_TWEENFACTOR in x
} Sf9State;

typedef struct { uint8_t usage, index, type, present; } Sf9In; // D3DDECLUSAGE_*, its index; type: 0 float, 1 the format was D3DCOLOR (Metal gives BGRA as RGBA already), 2 unsigned and 3 signed whole numbers
typedef struct {            // what changes the code; the caller makes one pipeline for each. Zero it before use: it is a key
    Sf9In in[16];           // vertex: the attribute number is the place in this array; a usage that is missing reads (0,0,0,1)
    uint8_t ps_major;       // vertex: the model of the pixel shader, 0 for fixed functions
    uint8_t clips;          // vertex: mask of user clip planes
    uint8_t points;         // vertex: write a point size (D3DRS_POINTSIZE, the shader's oPts or PSIZE)
    uint8_t pretransformed; // vertex: POSITIONT: x, y, z, rhw in pixels; half[] then holds (2/w, -2/h, -1 - 1/w, 1 + 1/h) to turn it into clip space
    uint8_t flat;           // D3DSHADE_FLAT: the two colours
    uint8_t fogv, fogt;     // D3DFOG_* for the vertex and the table (pixel) fog; both 0: no fog
    uint8_t rangefog;
    uint8_t alphafunc;      // pixel: D3DCMP_*, 0 no test
    uint8_t srgbwrite;      // pixel: mask of targets
    uint8_t targets;        // pixel: mask of those that exist
    uint8_t sprites;        // point sprites: texture coordinates come from the point
    uint8_t sampler[20];    // 0 none, 1 2D, 2 volume, 3 cube, +8 a depth texture that is compared (the result is 0..1 in all components); 16..19 the vertex shader's
    uint8_t projected[8];   // pixel shaders below 1.4 and fixed functions: D3DTTFF_PROJECTED, count in the low bits
    /* fixed functions: the render and texture stage states as Direct3D 9 numbers them */
    uint8_t lighting, nlights, specular, localviewer, normalize, colorvertex, blendw, indexed; // blendw: D3DVBF_*
    uint8_t source[4];      // D3DMCS_* of diffuse, specular, ambient, emissive
    uint8_t stage[8][12];   // COLOROP, ARG1, ARG2, ARG0, ALPHAOP, ARG1, ARG2, ARG0, RESULTARG, TEXCOORDINDEX low byte, TCI >> 16, TEXTURETRANSFORMFLAGS low bits
    /* For ps_3_0 cache the missing inputs by usage, bit per usage index.
       Set these from the pixel declarations less the linked vertex outputs. */
    uint16_t missing[16];
    uint8_t wfog; // use eye-space w for table fog
    uint8_t pad[3];
} Sf9Key;
typedef struct {
    uint8_t major, minor, pixel;
    uint32_t samplers;      // mask, the vertex shader's at 16..19
    uint8_t color, depth;   // pixel: targets written; depth output
    uint8_t ninputs;
    Sf9In in[16];           // vertex: what it declares
    uint8_t dim[20];      // samplers: 1 2D, 2 volume, 3 cube, 0 not declared
    uint16_t varying[16]; // declared pixel inputs or emitted vertex outputs, by usage and index
} Sf9Info;

typedef struct { // all that SFC_SET9 sets; 0: vertex, 1: pixel
    Sf9Const c[2];
    Sf9State st;
    Sf9Key key[2];      // but for missing, which the Mac fills in
    uint32_t shader[2]; // ids, 0: fixed functions
} Sf9Shadow;

/* tokens: as given to CreateVertexShaderFunc / CreatePixelShader, starting with the version. 0: fixed functions of the stage `pixel`.
   Returns the source to free(), function name main0, or 0 with a reason in err. k may be 0 to learn info alone. */
char *sm3_msl(const uint32_t *tokens, uint32_t words, int pixel, const Sf9Key *k, Sf9Info *info, char err[160]);
/* As sm3_msl(), but when dyn is nonzero emits forward declarations only for linking against sm3_prelude_source(). */
char *sm3_msl_dyn(const uint32_t *tokens, uint32_t words, int pixel, const Sf9Key *k, Sf9Info *info, char err[160], int dyn);
/* MSL definitions of the shared SM3/fixed-function helper functions (without #include <metal_stdlib>) for building an MTLDynamicLibrary. */
const char *sm3_prelude_source(void);
