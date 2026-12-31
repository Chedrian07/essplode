// SPDX-License-Identifier: GPL-3.0-only
#include "aml.h"
#include <string.h>

static int pkg_put(u8 *p, u32 len, int w) {
    if (w == 1)
        p[0] = len;
    else if (w == 2)
        p[0] = 0x40 | (len & 15), p[1] = len >> 4;
    else if (w == 3)
        p[0] = 0x80 | (len & 15), p[1] = len >> 4, p[2] = len >> 12;
    else
        p[0] = 0xc0 | (len & 15), p[1] = len >> 4, p[2] = len >> 12, p[3] = len >> 20;
    return w;
}
static int pkg_need(u32 body) { // smallest width whose largest length covers body + width
    for (int w = 1; w <= 4; w++) {
        u32 max = w == 1 ? 63u : w == 2 ? 0xfffu : w == 3 ? 0xfffffu : ~0u;
        if (body + w <= max)
            return w;
    }
    return 4;
}
int aml_pkglength(u8 *out, u32 len) {
    int w = len <= 63 ? 1 : len <= 0xfff ? 2 : len <= 0xfffff ? 3 : 4;
    return pkg_put(out, len, w);
}
void aml_init(Aml *b, u8 *buf, u32 cap) { *b = (Aml){.b = buf, .cap = cap}; }
void aml_raw(Aml *b, const void *p, u32 n) {
    if (n <= b->cap - b->n)
        memcpy(b->b + b->n, p, n), b->n += n;
}
void aml_u8(Aml *b, u32 v) { u8 c = v; aml_raw(b, &c, 1); }
void aml_byte(Aml *b, u32 v) { u8 t[2] = {0x0a, v}; aml_raw(b, t, 2); }
void aml_word(Aml *b, u32 v) { u8 t[3] = {0x0b, v, v >> 8}; aml_raw(b, t, 3); }
void aml_dword(Aml *b, u32 v) { u8 t[5] = {0x0c, v, v >> 8, v >> 16, v >> 24}; aml_raw(b, t, 5); }
void aml_qword(Aml *b, u64 v) { u8 t[9] = {0x0e, v, v >> 8, v >> 16, v >> 24, v >> 32, v >> 40, v >> 48, v >> 56}; aml_raw(b, t, 9); }
void aml_string(Aml *b, const char *s) { aml_u8(b, 0x0d); aml_raw(b, s, (u32)strlen(s) + 1); }
void aml_int(Aml *b, u64 v) {
    if (v > 0xffffffffull)
        aml_qword(b, v);
    else if (v > 0xffff)
        aml_dword(b, v);
    else if (v > 0xff)
        aml_word(b, v);
    else if (v > 1)
        aml_byte(b, v);
    else
        aml_u8(b, v); // ZeroOp, OneOp
}
void aml_open_w(Aml *b, const u8 *op, u32 n, int w) {
    aml_raw(b, op, n);
    int res = w ? w : 4;
    u32 at = b->n;
    for (int k = 0; k < res; k++)
        aml_u8(b, 0);
    if (b->npkg < 32)
        b->pkg[b->npkg++] = (typeof(b->pkg[0])){at, w};
}
void aml_open(Aml *b, const u8 *op, u32 n) { aml_open_w(b, op, n, (int)b->w); }
void aml_close(Aml *b) {
    if (!b->npkg)
        return;
    typeof(b->pkg[0]) e = b->pkg[--b->npkg];
    int res = e.w ? e.w : 4;
    u32 body = b->n > e.at + res ? b->n - e.at - res : 0;
    int w = e.w ? e.w : pkg_need(body), need = pkg_need(body);
    if (w < need)
        w = need;
    if (w > res) {
        if (e.at + w + body <= b->cap)
            memmove(b->b + e.at + w, b->b + e.at + res, body), b->n += w - res;
        else
            w = res;
    } else if (w < res)
        memmove(b->b + e.at + w, b->b + e.at + res, body), b->n -= res - w;
    if (e.at + w <= b->n)
        pkg_put(b->b + e.at, body + w, w);
}
static const u8 op_scope[] = {0x10}, op_buffer[] = {0x11}, op_package[] = {0x12}, op_method[] = {0x14};
static const u8 op_opregion[] = {0x5b, 0x80}, op_field[] = {0x5b, 0x81}, op_device[] = {0x5b, 0x82}, op_if[] = {0xa0};
void aml_name(Aml *b, const char *name) { aml_u8(b, 0x08); aml_raw(b, name, 4); }
void aml_device(Aml *b, const char *name) { aml_open(b, op_device, 2); aml_raw(b, name, 4); }
void aml_scope(Aml *b, const char *name, int n) { aml_open(b, op_scope, 1); aml_raw(b, name, n); }
void aml_method(Aml *b, const char *name, int nargs) { aml_open(b, op_method, 1); aml_raw(b, name, 4); aml_u8(b, nargs); }
void aml_package_w(Aml *b, int count, int w) { aml_open_w(b, op_package, 1, w); aml_u8(b, count); }
void aml_package(Aml *b, int count) { aml_package_w(b, count, (int)b->w); }
void aml_opregion(Aml *b, const char *name, u8 space, u64 offset, u64 len) {
    aml_raw(b, op_opregion, 2);
    aml_raw(b, name, 4);
    aml_u8(b, space);
    aml_int(b, offset);
    aml_int(b, len);
}
void aml_field(Aml *b, const char *region, u8 flags) {
    aml_open(b, op_field, 2);
    aml_raw(b, region, 4);
    aml_u8(b, flags);
}
void aml_field_item(Aml *b, const char *name, u32 bits) {
    u8 len[4];
    int nw = aml_pkglength(len, bits);
    if (name)
        aml_raw(b, name, 4);
    else
        aml_u8(b, 0x00); // ReservedField
    aml_raw(b, len, (u32)nw);
}
void aml_if(Aml *b) { aml_open(b, op_if, 1); }
void aml_return(Aml *b) { aml_u8(b, 0xa4); }
void aml_store_index(Aml *b, const char *src, const char *pkg, u32 idx) {
    aml_u8(b, 0x70); // StoreOp
    aml_raw(b, src, 4);
    aml_u8(b, 0x88); // IndexOp
    aml_raw(b, pkg, 4);
    aml_int(b, idx);
    aml_u8(b, 0x00); // Target: NullName
}
void aml_div_index(Aml *b, const char *src, u32 divisor, const char *pkg, u32 idx) {
    aml_u8(b, 0x78); // DivideOp
    aml_raw(b, src, 4);
    aml_int(b, divisor);
    aml_u8(b, 0x00); // Remainder: NullName
    aml_u8(b, 0x88); // Quotient: IndexOp
    aml_raw(b, pkg, 4);
    aml_int(b, idx);
    aml_u8(b, 0x00); // Index Target: NullName
}
u32 aml_eisa(const char *s) {
    u32 v = 0;
    for (int k = 0; k < 3; k++)
        v = v << 5 | (s[k] - 64);
    for (int k = 3; k < 7; k++)
        v = v << 4 | (s[k] <= '9' ? s[k] - '0' : s[k] - 'A' + 10);
    return __builtin_bswap32(v);
}
void aml_hid(Aml *b, const char *id) { aml_name(b, "_HID"); aml_dword(b, aml_eisa(id)); }
void aml_crs(Aml *b, const u8 *res, u32 n) {
    static const u8 endtag[] = {0x79, 0};
    aml_name(b, "_CRS");
    aml_open(b, op_buffer, 1);
    aml_word(b, n + 2);
    aml_raw(b, res, n);
    aml_raw(b, endtag, 2);
    aml_close(b);
}
