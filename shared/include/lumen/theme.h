/* SPDX-License-Identifier: MIT
 * libtheme — the Lumen look at runtime (docs/design-system.md).
 *
 *   Appearance: which theme (warm | light | dark) and accent (amber | sky | jade | violet | rose | graphite).
 *     Read from $LUMEN_THEME / $LUMEN_ACCENT, else [appearance] theme= accent= in
 *     $XDG_CONFIG_HOME/lumen/appearance.conf (~/.config/...), else Warm + Amber.
 *   Fonts: Inter and JetBrains Mono at the design-system sizes, loaded from $LUMEN_FONT_DIR, else
 *     /usr/share/fonts/lumen, else the build tree; falls back to the built-in Montserrat if missing.
 *   LVGL theme: lumen_theme_apply(disp) styles every standard widget on that display from the palette.
 *     lumen_theme_set() switches appearance live on every themed display.
 */
#ifndef LUMEN_THEME_H
#define LUMEN_THEME_H
#include <lumen/design.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct lumen_appearance {
    lumen_theme_id theme;
    lumen_accent_id accent;
} lumen_appearance;

/* ---- appearance (no LVGL needed) ---- */
int lumen_theme_from_id(const char *id);  /* -1 if unknown; case-insensitive */
int lumen_accent_from_id(const char *id); /* -1 if unknown */
/* Fill *a from the config text (an appearance.conf document); unknown values keep what *a had. */
void lumen_appearance_parse(const char *conf_text, lumen_appearance *a);
lumen_appearance lumen_appearance_load(void);
/* Path of the per-user appearance.conf; returns buf or NULL if no home directory is known. */
char *lumen_appearance_path(char *buf, size_t n);
int lumen_appearance_save(const lumen_appearance *a); /* 0 or -errno; creates the directory */

#ifdef LVGL_VERSION_MAJOR /* include lvgl.h first to get the LVGL half */
typedef struct lumen_fonts {
    const lv_font_t *display, *headline, *title, *body, *body_strong, *small, *small_strong, *caption, *mono;
} lumen_fonts;

const lumen_fonts *lumen_fonts_get(void);          /* loaded on first use; never NULL */
const lumen_palette *lumen_theme_palette(void);    /* current palette */
lumen_appearance lumen_theme_appearance(void);
void lumen_theme_init(const lumen_appearance *a);  /* NULL: lumen_appearance_load(); idempotent */
void lumen_theme_apply(lv_display_t *disp);        /* install the Lumen theme on disp */
void lumen_theme_set(const lumen_appearance *a);   /* change palette, restyle every themed display */
/* Called after lumen_theme_set changed the palette (one listener; the compositor uses it). */
void lumen_theme_on_change(void (*cb)(void *userdata), void *userdata);

typedef enum lumen_button_kind {
    LUMEN_BUTTON_PRIMARY, LUMEN_BUTTON_SECONDARY, LUMEN_BUTTON_GHOST, LUMEN_BUTTON_DESTRUCTIVE
} lumen_button_kind;
/* Buttons are primary (accent) by default; this restyles one as another kind. */
void lumen_button_variant(lv_obj_t *btn, lumen_button_kind kind);

/* Style helpers for hand-built UI (compositor chrome, panels). */
void lumen_style_elevation(lv_obj_t *obj, int level, lv_style_selector_t sel);
void lumen_style_glow(lv_obj_t *obj, lv_style_selector_t sel); /* the glow-focus ring */
static inline lv_color_t lumen_c(uint32_t rgb) { return lv_color_hex(rgb); }
#endif
#endif
