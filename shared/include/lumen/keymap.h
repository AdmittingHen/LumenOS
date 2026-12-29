/* SPDX-License-Identifier: MIT
 * libkeymap — keyboard layouts: evdev keycodes -> Lumen keysyms and text (lumen/keys.h).
 * Layout v1: "us". More layouts (uk, de, fr, es, it, nordic, dvorak, colemak) arrive with B4/S6. */
#ifndef LUMEN_KEYMAP_H
#define LUMEN_KEYMAP_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Modifier bits match LWP (lumen/lwp.h LWP_MOD_*). */
uint32_t keymap_keysym(uint32_t keycode, uint32_t mods);
/* UTF-8 text the key types with these modifiers ("" for none). Returns the length. */
size_t keymap_text(uint32_t keycode, uint32_t mods, char *buf, size_t size);
/* Which modifier bit a keycode is (0 if it is not a modifier key). CapsLock/NumLock toggle. */
uint32_t keymap_modifier(uint32_t keycode);
bool keymap_is_lock(uint32_t keycode);
/* Reverse lookup for tests and scripted input: a keycode producing keysym (0 if none). */
uint32_t keymap_keycode_for(uint32_t keysym);
/* USB HID keyboard usage (SDL scancodes use these) -> evdev keycode, 0 if unknown. */
uint32_t keymap_hid_to_evdev(uint32_t usage);
/* Keysym names for scripting ("Return", "F4", "Left", "a", "space") and back. */
uint32_t keymap_keysym_from_name(const char *name);
const char *keymap_keysym_name(uint32_t keysym);
#endif
