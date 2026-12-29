// SPDX-License-Identifier: MIT
// Unit tests for libkeymap (us layout).
#include "unit/check.h"
#include <lumen/keymap.h>
#include <lumen/keys.h>
#include <lumen/lwp.h>

static const char *text(uint32_t kc, uint32_t mods)
{
    static char b[8];
    keymap_text(kc, mods, b, sizeof(b));
    return b;
}

int main(void)
{
    CHECK_EQ(keymap_keysym(30, 0), 'a');
    CHECK_EQ(keymap_keysym(30, LWP_MOD_SHIFT), 'a');   // keysyms are unshifted
    CHECK_STR(text(30, 0), "a");
    CHECK_STR(text(30, LWP_MOD_SHIFT), "A");
    CHECK_STR(text(30, LWP_MOD_CAPS), "A");
    CHECK_STR(text(30, LWP_MOD_CAPS | LWP_MOD_SHIFT), "a");
    CHECK_STR(text(2, LWP_MOD_SHIFT), "!");
    CHECK_STR(text(2, LWP_MOD_CAPS), "1");             // caps lock only affects letters
    CHECK_STR(text(30, LWP_MOD_CTRL), "");             // shortcuts type nothing
    CHECK_STR(text(57, 0), " ");
    CHECK_STR(text(28, 0), "\n");
    CHECK_EQ(keymap_keysym(28, 0), LK_RETURN);
    CHECK_EQ(keymap_keysym(103, 0), LK_UP);
    CHECK_EQ(keymap_keysym(62, 0), LK_F4);
    CHECK_EQ(keymap_keysym(79, LWP_MOD_NUM), '1');
    CHECK_EQ(keymap_keysym(79, 0), LK_END);
    CHECK_EQ(keymap_modifier(42), LWP_MOD_SHIFT);
    CHECK_EQ(keymap_modifier(125), LWP_MOD_SUPER);
    CHECK_EQ(keymap_modifier(30), 0);
    CHECK(keymap_is_lock(58));
    CHECK_EQ(keymap_keycode_for('x'), 45);
    CHECK_EQ(keymap_keycode_for('X'), 45);
    CHECK_EQ(keymap_keycode_for(LK_SUPER_L), 125);
    CHECK_EQ(keymap_keycode_for(LK_TAB), 15);
    CHECK_EQ(keymap_hid_to_evdev(0x04), 30);   // HID 'a'
    CHECK_EQ(keymap_hid_to_evdev(0x29), 1);    // HID Escape
    CHECK_EQ(keymap_hid_to_evdev(0x52), 103);  // HID Up
    CHECK_EQ(keymap_hid_to_evdev(0xE3), 125);  // HID Left GUI
    CHECK_EQ(keymap_keysym_from_name("Return"), LK_RETURN);
    CHECK_EQ(keymap_keysym_from_name("f4"), LK_F4);
    CHECK_EQ(keymap_keysym_from_name("x"), 'x');
    CHECK_STR(keymap_keysym_name(LK_LEFT), "Left");
    // every printable keysym round-trips through its keycode
    for (uint32_t c = 'a'; c <= 'z'; c++)
        CHECK_EQ(keymap_keysym(keymap_keycode_for(c), 0), c);
    return check_report("unit.keymap");
}
