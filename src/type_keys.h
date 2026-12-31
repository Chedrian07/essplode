// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// US layout: printable ASCII to set-1 scan code and whether Shift is held. -1 if not typable.
static const char type_lo[] = "??1234567890-=??qwertyuiop[]??asdfghjkl;'`?\\zxcvbnm,./??? ";
static const char type_up[] = "?" "?!@#$%^&*()_+??QWERTYUIOP{}??ASDFGHJKL:\"~?|ZXCVBNM<>?";
static int type_scan(int ch, int *shift) {
    if (ch < 0x20 || ch > 0x7e)
        return -1;
    if (ch == '?')
        return *shift = 1, 0x35;
    for (const char *p = type_lo; *p; p++)
        if (*p == ch)
            return *shift = 0, (int)(p - type_lo);
    for (const char *p = type_up; *p; p++)
        if (*p == ch)
            return *shift = 1, (int)(p - type_up);
    return -1;
}
