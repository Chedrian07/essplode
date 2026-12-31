// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cpu.h" // u8, u32, u64
// A tiny AML writer over a caller buffer. Packages are closed last-in, first-out: aml_open pushes a
// PkgLength slot, aml_close fills it in. With w == 0 the slot is the smallest PkgLength that fits
// (1 to 4 bytes); a nonzero w forces that width, which the DSDT keeps at 3 to stay byte-identical.
typedef struct {
    u8 *b;
    u32 n, cap, w;
    struct { u32 at; int w; } pkg[32];
    int npkg;
} Aml;
void aml_init(Aml *b, u8 *buf, u32 cap);
void aml_raw(Aml *b, const void *p, u32 n);
void aml_u8(Aml *b, u32 v);
void aml_int(Aml *b, u64 v); // smallest integer object: ZeroOp, OneOp, ByteConst, WordConst, DWordConst, QWordConst
void aml_byte(Aml *b, u32 v);
void aml_word(Aml *b, u32 v);
void aml_dword(Aml *b, u32 v);
void aml_qword(Aml *b, u64 v);
void aml_string(Aml *b, const char *s);
int aml_pkglength(u8 *out, u32 len); // smallest PkgLength for len; returns its width in bytes
void aml_open(Aml *b, const u8 *op, u32 n);
void aml_open_w(Aml *b, const u8 *op, u32 n, int w);
void aml_close(Aml *b);
void aml_name(Aml *b, const char *name); // NameOp with a 4-byte name, then the caller emits the object
void aml_device(Aml *b, const char *name);
void aml_scope(Aml *b, const char *name, int n);
void aml_method(Aml *b, const char *name, int nargs);
void aml_package(Aml *b, int count);
void aml_package_w(Aml *b, int count, int w);
void aml_opregion(Aml *b, const char *name, u8 space, u64 offset, u64 len);
void aml_field(Aml *b, const char *region, u8 flags);
void aml_field_item(Aml *b, const char *name, u32 bits); // name == NULL emits a ReservedField
void aml_if(Aml *b);
void aml_return(Aml *b);
void aml_store_index(Aml *b, const char *src, const char *pkg, u32 idx); // Store (src, Index (pkg, idx))
void aml_div_index(Aml *b, const char *src, u32 divisor, const char *pkg, u32 idx); // Divide (src, divisor, , Index (pkg, idx))
u32 aml_eisa(const char *s); // "PNP0A08" as the DWord an _HID holds
void aml_hid(Aml *b, const char *id);
void aml_crs(Aml *b, const u8 *res, u32 n); // _CRS: a buffer with an EndTag
