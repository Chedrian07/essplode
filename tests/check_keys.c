// SPDX-License-Identifier: GPL-3.0-only
// make build/check_keys && build/check_keys
#include "../src/keys.h"
#include "../src/type_keys.h"
#include <stdio.h>

// Reference: macOS codes are the kVK_ constants from HIToolbox Events.h (prefix dropped in
// names below); values are PC set 1 codes in the table's notation (1xx: E0 prefix), 0 where
// a standard PC keyboard has no such key (Fn, F13-F20, volume, menu, keypad equals/comma).
static const short ref[128] = {
    [0x00] = 0x1e, 0x1f, 0x20, 0x21, 0x23, 0x22, 0x2c, 0x2d, 0x2e, 0x2f, 0x29, 0x30, 0x10, 0x11, 0x12, 0x13, // 0x0a ISO_Section: the grave key at the top left, not the 0x56 < > key
    [0x10] = 0x15, 0x14, 0x02, 0x03, 0x04, 0x05, 0x07, 0x06, 0x0d, 0x0a, 0x08, 0x0c, 0x09, 0x0b, 0x1b, 0x18,
    [0x20] = 0x16, 0x1a, 0x17, 0x19, 0x1c, 0x26, 0x24, 0x28, 0x25, 0x27, 0x2b, 0x33, 0x35, 0x31, 0x32, 0x34,
    [0x30] = 0x0f, 0x39, 0x29, 0x0e, [0x35] = 0x01, 0x15c, 0x15b, 0x2a, 0x3a, 0x38, 0x1d, 0x36, 0x138, 0x11d,
    [0x41] = 0x53, [0x43] = 0x37, [0x45] = 0x4e, [0x47] = 0x45, [0x4b] = 0x135, 0x11c, [0x4e] = 0x4a, // keypad clear: the NumLock key
    [0x52] = 0x52, 0x4f, 0x50, 0x51, 0x4b, 0x4c, 0x4d, 0x47, [0x5b] = 0x48, 0x49, [0x5d] = 0x7d, 0x7e, // JIS yen, underscore
    [0x60] = 0x3f, 0x40, 0x41, 0x3d, 0x42, 0x43, [0x66] = 0x70, [0x67] = 0x57, [0x68] = 0x71, [0x6d] = 0x44, [0x6f] = 0x58, // JIS eisu, kana
    [0x72] = 0x152, 0x147, 0x149, 0x153, 0x3e, 0x14f, 0x3c, 0x151, 0x3b, 0x14b, 0x14d, 0x150, 0x148, // help: the Insert key
};
static const char *names[128] = {
    [0x00] = "ANSI_A", "ANSI_S", "ANSI_D", "ANSI_F", "ANSI_H", "ANSI_G", "ANSI_Z", "ANSI_X", "ANSI_C", "ANSI_V", "ISO_Section", "ANSI_B", "ANSI_Q", "ANSI_W", "ANSI_E", "ANSI_R",
    [0x10] = "ANSI_Y", "ANSI_T", "ANSI_1", "ANSI_2", "ANSI_3", "ANSI_4", "ANSI_6", "ANSI_5", "ANSI_Equal", "ANSI_9", "ANSI_7", "ANSI_Minus", "ANSI_8", "ANSI_0", "ANSI_RightBracket", "ANSI_O",
    [0x20] = "ANSI_U", "ANSI_LeftBracket", "ANSI_I", "ANSI_P", "Return", "ANSI_L", "ANSI_J", "ANSI_Quote", "ANSI_K", "ANSI_Semicolon", "ANSI_Backslash", "ANSI_Comma", "ANSI_Slash", "ANSI_N", "ANSI_M", "ANSI_Period",
    [0x30] = "Tab", "Space", "ANSI_Grave", "Delete", [0x34] = "Unassigned_34", [0x35] = "Escape", "RightCommand", "Command", "Shift", "CapsLock", "Option", "Control", "RightShift", "RightOption", "RightControl", "Function",
    [0x40] = "F17", "ANSI_KeypadDecimal", "Unassigned_42", "ANSI_KeypadMultiply", "Unassigned_44", "ANSI_KeypadPlus", "Unassigned_46", "ANSI_KeypadClear", "VolumeUp", "VolumeDown", "Mute", "ANSI_KeypadDivide", "ANSI_KeypadEnter", "Unassigned_4D", "ANSI_KeypadMinus", "F18",
    [0x50] = "F19", "ANSI_KeypadEquals", [0x52] = "ANSI_Keypad0", "ANSI_Keypad1", "ANSI_Keypad2", "ANSI_Keypad3", "ANSI_Keypad4", "ANSI_Keypad5", "ANSI_Keypad6", "ANSI_Keypad7", [0x5a] = "F20", [0x5b] = "ANSI_Keypad8", "ANSI_Keypad9", [0x5d] = "JIS_Yen", "JIS_Underscore", "JIS_KeypadComma",
    [0x60] = "F5", "F6", "F7", "F3", "F8", "F9", "JIS_Eisu", "F11", "JIS_Kana", "F13", "F16", "F14", "Unassigned_6C", [0x6d] = "F10", "ContextualMenu", "F12",
    [0x70] = "Unassigned_70", "F15", "Help", "Home", "PageUp", "ForwardDelete", "F4", "End", "F2", "PageDown", "F1", "LeftArrow", "RightArrow", "DownArrow", "UpArrow", [0x7f] = "Unassigned_7F",
};
// Keys with no standard PC set-1 scan code (or no Mac virtual key at all).
static const unsigned char unmapped[] = {
    0x34, 0x3f, 0x40, 0x42, 0x44, 0x46, 0x48, 0x49, 0x4a, 0x4d, 0x4f, 0x50, 0x51, 0x5a, 0x5f,
    0x69, 0x6a, 0x6b, 0x6c, 0x6e, 0x70, 0x71, 0x7f,
};
static int valid_scan(int c) {
    if (c >= 0x100) {
        if (c > 0x1ff)
            return 0;
        switch (c & 0xff) {
        case 0x1c: case 0x1d: case 0x35: case 0x37: case 0x38: case 0x46:
        case 0x47: case 0x48: case 0x49: case 0x4b: case 0x4d: case 0x4f:
        case 0x50: case 0x51: case 0x52: case 0x53: case 0x5b: case 0x5c:
        case 0x5d: case 0x5e: case 0x5f: case 0x63:
            return 1;
        }
        return 0;
    }
    if ((c >= 0x01 && c <= 0x53) || c == 0x57 || c == 0x58)
        return 1;
    switch (c) {
    case 0x70: case 0x71: case 0x73: case 0x79: case 0x7b: case 0x7d: case 0x7e:
        return 1;
    }
    return 0;
}
// US layout: each unshifted key, its shifted character (0 for space) and set-1 make code.
static const struct { char lo, up; short code; } us[] = {
    {'`', '~', 0x29}, {'1', '!', 0x02}, {'2', '@', 0x03}, {'3', '#', 0x04}, {'4', '$', 0x05},
    {'5', '%', 0x06}, {'6', '^', 0x07}, {'7', '&', 0x08}, {'8', '*', 0x09}, {'9', '(', 0x0a},
    {'0', ')', 0x0b}, {'-', '_', 0x0c}, {'=', '+', 0x0d}, {'q', 'Q', 0x10}, {'w', 'W', 0x11},
    {'e', 'E', 0x12}, {'r', 'R', 0x13}, {'t', 'T', 0x14}, {'y', 'Y', 0x15}, {'u', 'U', 0x16},
    {'i', 'I', 0x17}, {'o', 'O', 0x18}, {'p', 'P', 0x19}, {'[', '{', 0x1a}, {']', '}', 0x1b},
    {'a', 'A', 0x1e}, {'s', 'S', 0x1f}, {'d', 'D', 0x20}, {'f', 'F', 0x21}, {'g', 'G', 0x22},
    {'h', 'H', 0x23}, {'j', 'J', 0x24}, {'k', 'K', 0x25}, {'l', 'L', 0x26}, {';', ':', 0x27},
    {'\'', '"', 0x28}, {'\\', '|', 0x2b}, {'z', 'Z', 0x2c}, {'x', 'X', 0x2d}, {'c', 'C', 0x2e},
    {'v', 'V', 0x2f}, {'b', 'B', 0x30}, {'n', 'N', 0x31}, {'m', 'M', 0x32}, {',', '<', 0x33},
    {'.', '>', 0x34}, {'/', '?', 0x35}, {' ', 0, 0x39},
};
int main(void) {
    int fails = 0, chars = 0;
    int unmapped_ok[128] = {0};
    for (size_t k = 0; k < sizeof unmapped / sizeof *unmapped; k++) {
        int i = unmapped[k];
        if (unmapped_ok[i]++) {
            fprintf(stderr, "FAIL unmapped 0x%02x listed twice\n", i);
            fails++;
        }
        if (keys[i]) {
            fprintf(stderr, "FAIL mac 0x%02x %s: listed unmapped but maps to 0x%x\n", i, names[i], keys[i]);
            fails++;
        }
    }
    for (int i = 0; i < 128; i++) {
        if (keys[i] != ref[i]) {
            fprintf(stderr, "FAIL mac 0x%02x %s: got 0x%x want 0x%x\n", i, names[i] ? names[i] : "?", keys[i], ref[i]);
            fails++;
        }
        if (!keys[i] && !unmapped_ok[i]) {
            fprintf(stderr, "FAIL mac 0x%02x %s: unmapped but not listed\n", i, names[i] ? names[i] : "?");
            fails++;
        }
        if (keys[i] && !valid_scan(keys[i])) {
            fprintf(stderr, "FAIL mac 0x%02x %s: invalid set-1 scan code 0x%x\n", i, names[i] ? names[i] : "?", keys[i]);
            fails++;
        }
    }
    int seen[128] = {0};
    for (size_t k = 0; k < sizeof us / sizeof *us; k++) {
        int shift = -1, code = type_scan(us[k].lo, &shift);
        if (code != us[k].code || shift != 0) {
            fprintf(stderr, "FAIL type '%c': got 0x%x shift %d want 0x%x shift 0\n", us[k].lo, code, shift, us[k].code);
            fails++;
        }
        seen[(unsigned char)us[k].lo]++;
        chars++;
        if (us[k].up) {
            shift = -1, code = type_scan(us[k].up, &shift);
            if (code != us[k].code || shift != 1) {
                fprintf(stderr, "FAIL type '%c': got 0x%x shift %d want 0x%x shift 1\n", us[k].up, code, shift, us[k].code);
                fails++;
            }
            seen[(unsigned char)us[k].up]++;
            chars++;
        }
    }
    for (int ch = 0x20; ch <= 0x7e; ch++)
        if (seen[ch] != 1) {
            fprintf(stderr, "FAIL printable 0x%02x '%c': covered %d times\n", ch, ch, seen[ch]);
            fails++;
        }
    for (int ch = 0; ch < 256; ch++) {
        int shift = 0;
        if ((ch < 0x20 || ch > 0x7e) && type_scan(ch, &shift) >= 0) {
            fprintf(stderr, "FAIL non-printable 0x%02x maps to 0x%x\n", ch, type_scan(ch, &shift));
            fails++;
        }
    }
    if (fails)
        return fprintf(stderr, "KEYS FAIL %d\n", fails), 1;
    printf("KEYS OK 128 mac, %d chars\n", chars);
    printf("unmapped mac keys:");
    for (size_t k = 0; k < sizeof unmapped / sizeof *unmapped; k++)
        printf(" %02x=%s", unmapped[k], names[unmapped[k]]);
    printf("\n");
    return 0;
}
