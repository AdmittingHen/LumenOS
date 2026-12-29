// SPDX-License-Identifier: MIT
// libkeymap: the "us" layout, modifier keys, HID->evdev translation and keysym names.
#include <lumen/keymap.h>
#include <lumen/keys.h>
#include <lumen/lwp.h>

#include <stdio.h>
#include <string.h>
#include <strings.h>

/* evdev keycode -> {unshifted, shifted} character for printable keys (us layout). */
static const char US[128][2] = {
    [2] = { '1', '!' }, [3] = { '2', '@' }, [4] = { '3', '#' }, [5] = { '4', '$' }, [6] = { '5', '%' },
    [7] = { '6', '^' }, [8] = { '7', '&' }, [9] = { '8', '*' }, [10] = { '9', '(' }, [11] = { '0', ')' },
    [12] = { '-', '_' }, [13] = { '=', '+' }, [16] = { 'q', 'Q' }, [17] = { 'w', 'W' }, [18] = { 'e', 'E' },
    [19] = { 'r', 'R' }, [20] = { 't', 'T' }, [21] = { 'y', 'Y' }, [22] = { 'u', 'U' }, [23] = { 'i', 'I' },
    [24] = { 'o', 'O' }, [25] = { 'p', 'P' }, [26] = { '[', '{' }, [27] = { ']', '}' }, [30] = { 'a', 'A' },
    [31] = { 's', 'S' }, [32] = { 'd', 'D' }, [33] = { 'f', 'F' }, [34] = { 'g', 'G' }, [35] = { 'h', 'H' },
    [36] = { 'j', 'J' }, [37] = { 'k', 'K' }, [38] = { 'l', 'L' }, [39] = { ';', ':' }, [40] = { '\'', '"' },
    [41] = { '`', '~' }, [43] = { '\\', '|' }, [44] = { 'z', 'Z' }, [45] = { 'x', 'X' }, [46] = { 'c', 'C' },
    [47] = { 'v', 'V' }, [48] = { 'b', 'B' }, [49] = { 'n', 'N' }, [50] = { 'm', 'M' }, [51] = { ',', '<' },
    [52] = { '.', '>' }, [53] = { '/', '?' }, [57] = { ' ', ' ' }, [55] = { '*', '*' }, [74] = { '-', '-' },
    [78] = { '+', '+' }, [98] = { '/', '/' },
};

/* Keypad digits when NumLock is on. */
static const char KEYPAD[128] = { [71] = '7', [72] = '8', [73] = '9', [75] = '4', [76] = '5', [77] = '6',
                                  [79] = '1', [80] = '2', [81] = '3', [82] = '0', [83] = '.' };

static const struct {
    uint32_t keycode, keysym;
} SPECIAL[] = {
    { 1, LK_ESCAPE }, { 14, LK_BACKSPACE }, { 15, LK_TAB }, { 28, LK_RETURN }, { 29, LK_CTRL_L },
    { 42, LK_SHIFT_L }, { 54, LK_SHIFT_R }, { 56, LK_ALT_L }, { 58, LK_CAPS_LOCK }, { 59, LK_F1 }, { 60, LK_F2 },
    { 61, LK_F3 }, { 62, LK_F4 }, { 63, LK_F5 }, { 64, LK_F6 }, { 65, LK_F7 }, { 66, LK_F8 }, { 67, LK_F9 },
    { 68, LK_F10 }, { 69, LK_NUM_LOCK }, { 70, LK_SCROLL_LOCK }, { 87, LK_F11 }, { 88, LK_F12 },
    { 96, LK_KP_ENTER }, { 97, LK_CTRL_R }, { 99, LK_PRINT }, { 100, LK_ALT_R }, { 102, LK_HOME }, { 103, LK_UP },
    { 104, LK_PAGE_UP }, { 105, LK_LEFT }, { 106, LK_RIGHT }, { 107, LK_END }, { 108, LK_DOWN },
    { 109, LK_PAGE_DOWN }, { 110, LK_INSERT }, { 111, LK_DELETE }, { 113, LK_MUTE }, { 114, LK_VOLUME_DOWN },
    { 115, LK_VOLUME_UP }, { 116, LK_POWER }, { 119, LK_PAUSE }, { 125, LK_SUPER_L }, { 126, LK_SUPER_R },
    { 127, LK_MENU }, { 142, LK_SLEEP }, { 163, LK_NEXT }, { 164, LK_PLAY_PAUSE }, { 165, LK_PREVIOUS },
    { 166, LK_STOP }, { 183, LK_F13 }, { 184, LK_F14 }, { 185, LK_F15 }, { 186, LK_F16 }, { 187, LK_F17 },
    { 188, LK_F18 }, { 189, LK_F19 }, { 190, LK_F20 }, { 191, LK_F21 }, { 192, LK_F22 }, { 193, LK_F23 },
    { 194, LK_F24 }, { 224, LK_BRIGHTNESS_DOWN }, { 225, LK_BRIGHTNESS_UP }, { 238, LK_WLAN },
    { 248, LK_MIC_MUTE },
    /* keypad keys when NumLock is off */
    { 71, LK_HOME }, { 72, LK_UP }, { 73, LK_PAGE_UP }, { 75, LK_LEFT }, { 77, LK_RIGHT }, { 79, LK_END },
    { 80, LK_DOWN }, { 81, LK_PAGE_DOWN }, { 82, LK_INSERT }, { 83, LK_DELETE },
};

uint32_t keymap_modifier(uint32_t keycode)
{
    switch (keycode) {
    case 42: case 54: return LWP_MOD_SHIFT;
    case 29: case 97: return LWP_MOD_CTRL;
    case 56: return LWP_MOD_ALT;
    case 100: return LWP_MOD_ALTGR;
    case 125: case 126: return LWP_MOD_SUPER;
    case 58: return LWP_MOD_CAPS;
    case 69: return LWP_MOD_NUM;
    default: return 0;
    }
}

bool keymap_is_lock(uint32_t keycode) { return keycode == 58 || keycode == 69; }

static bool is_letter(char c) { return c >= 'a' && c <= 'z'; }

uint32_t keymap_keysym(uint32_t keycode, uint32_t mods)
{
    if (keycode < 128 && KEYPAD[keycode] && (mods & LWP_MOD_NUM))
        return (uint32_t)KEYPAD[keycode];
    if (keycode < 128 && US[keycode][0])
        return (uint32_t)(unsigned char)US[keycode][0]; // keysyms are unshifted
    for (size_t i = 0; i < sizeof(SPECIAL) / sizeof(SPECIAL[0]); i++)
        if (SPECIAL[i].keycode == keycode)
            return SPECIAL[i].keysym;
    return LK_NONE;
}

size_t keymap_text(uint32_t keycode, uint32_t mods, char *buf, size_t size)
{
    if (!size)
        return 0;
    buf[0] = '\0';
    if (mods & (LWP_MOD_CTRL | LWP_MOD_ALT | LWP_MOD_SUPER))
        return 0;
    char c = 0;
    if (keycode < 128 && KEYPAD[keycode] && (mods & LWP_MOD_NUM))
        c = KEYPAD[keycode];
    else if (keycode < 128 && US[keycode][0]) {
        bool shift = (mods & LWP_MOD_SHIFT) != 0;
        if (is_letter(US[keycode][0]) && (mods & LWP_MOD_CAPS))
            shift = !shift;
        c = US[keycode][shift ? 1 : 0];
    } else if (keycode == 28 || keycode == 96)
        c = '\n';
    else if (keycode == 15)
        c = '\t';
    if (!c || size < 2)
        return 0;
    buf[0] = c;
    buf[1] = '\0';
    return 1;
}

uint32_t keymap_keycode_for(uint32_t keysym)
{
    if (keysym >= 'A' && keysym <= 'Z')
        keysym += 'a' - 'A';
    for (uint32_t k = 0; k < 128; k++)
        if (US[k][0] && (uint32_t)(unsigned char)US[k][0] == keysym && k != 55 && k != 74 && k != 78 && k != 98)
            return k;
    for (size_t i = 0; i < sizeof(SPECIAL) / sizeof(SPECIAL[0]); i++)
        if (SPECIAL[i].keysym == keysym)
            return SPECIAL[i].keycode;
    return 0;
}

/* Linux hid_keyboard[] mapping for USB HID usages 0x00-0x73 and the modifiers 0xE0-0xE7. */
static const uint8_t HID[0x74] = {
    0, 0, 0, 0, 30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38,
    50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44, 2, 3,
    4, 5, 6, 7, 8, 9, 10, 11, 28, 1, 14, 15, 57, 12, 13, 26,
    27, 43, 43, 39, 40, 41, 51, 52, 53, 58, 59, 60, 61, 62, 63, 64,
    65, 66, 67, 68, 87, 88, 99, 70, 119, 110, 102, 104, 111, 107, 109, 106,
    105, 108, 103, 69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71,
    72, 73, 82, 83, 86, 127, 116, 117, 183, 184, 185, 186, 187, 188, 189, 190,
    191, 192, 193, 194,
};
static const uint8_t HID_MODS[8] = { 29, 42, 56, 125, 97, 54, 100, 126 };

uint32_t keymap_hid_to_evdev(uint32_t usage)
{
    if (usage < sizeof(HID))
        return HID[usage];
    if (usage >= 0xE0 && usage <= 0xE7)
        return HID_MODS[usage - 0xE0];
    return 0;
}

static const struct {
    const char *name;
    uint32_t keysym;
} NAMES[] = {
    { "Escape", LK_ESCAPE }, { "Return", LK_RETURN }, { "Enter", LK_RETURN }, { "Tab", LK_TAB },
    { "BackSpace", LK_BACKSPACE }, { "Delete", LK_DELETE }, { "Insert", LK_INSERT }, { "Left", LK_LEFT },
    { "Right", LK_RIGHT }, { "Up", LK_UP }, { "Down", LK_DOWN }, { "Home", LK_HOME }, { "End", LK_END },
    { "PageUp", LK_PAGE_UP }, { "PageDown", LK_PAGE_DOWN }, { "Shift", LK_SHIFT_L }, { "Control", LK_CTRL_L },
    { "Ctrl", LK_CTRL_L }, { "Alt", LK_ALT_L }, { "AltGr", LK_ALT_R }, { "Super", LK_SUPER_L }, { "Meta", LK_SUPER_L },
    { "CapsLock", LK_CAPS_LOCK }, { "NumLock", LK_NUM_LOCK }, { "Menu", LK_MENU }, { "Print", LK_PRINT },
    { "space", ' ' }, { "F1", LK_F1 }, { "F2", LK_F2 }, { "F3", LK_F3 }, { "F4", LK_F4 }, { "F5", LK_F5 },
    { "F6", LK_F6 }, { "F7", LK_F7 }, { "F8", LK_F8 }, { "F9", LK_F9 }, { "F10", LK_F10 }, { "F11", LK_F11 },
    { "F12", LK_F12 }, { "VolumeUp", LK_VOLUME_UP }, { "VolumeDown", LK_VOLUME_DOWN }, { "Mute", LK_MUTE },
};

uint32_t keymap_keysym_from_name(const char *name)
{
    if (!name || !*name)
        return 0;
    if (name[1] == '\0')
        return (uint32_t)(unsigned char)name[0];
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++)
        if (strcasecmp(NAMES[i].name, name) == 0)
            return NAMES[i].keysym;
    return 0;
}

const char *keymap_keysym_name(uint32_t keysym)
{
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++)
        if (NAMES[i].keysym == keysym)
            return NAMES[i].name;
    static char buf[8];
    if (keysym >= 0x20 && keysym < 0x7F) {
        snprintf(buf, sizeof(buf), "%c", (char)keysym);
        return buf;
    }
    return "?";
}
