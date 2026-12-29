// SPDX-License-Identifier: MIT
// Renders the Lumen design system style sheet (docs/design-system.md) with LVGL, headless, from the tokens
// in lumen/design.h. Usage: stylesheet FONT_DIR OUT.png
#include <lumen/design.h>
#include <lumen/pngw.h>
#include "lvgl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 2960
#define H 1640

typedef struct fonts {
    const lv_font_t *display, *headline, *title, *body, *body_strong, *small, *small_strong, *caption, *mono;
} fonts;
static fonts F;
static lumen_palette WARM, LIGHT, DARK;

/* ---------------- helpers ---------------- */

static int32_t text_w(const char *s, const lv_font_t *font)
{
    lv_point_t sz;
    lv_text_get_size(&sz, s, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
}

static const lv_font_t *load(const char *dir, const char *file, int size, const lv_font_t *fallback)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "stylesheet: missing %s, using the built-in font\n", path);
        return fallback;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(data);
        return fallback;
    }
    fclose(f);
    lv_font_t *font = lv_tiny_ttf_create_data(data, (size_t)n, size); // data stays alive for the run
    if (!font)
        return fallback;
    font->fallback = &lv_font_montserrat_16; // symbol glyphs
    return font;
}

static lv_obj_t *box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color, int32_t radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static lv_obj_t *outline(lv_obj_t *o, uint32_t color, int32_t width)
{
    lv_obj_set_style_border_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_border_width(o, width, 0);
    return o;
}

static void elevate(lv_obj_t *o, const lumen_palette *p, int level)
{
    const lumen_elevation *e = &LUMEN_ELEVATION[level];
    int opa = e->opa * p->shadow_scale / 100;
    lv_obj_set_style_shadow_width(o, e->blur, 0);
    lv_obj_set_style_shadow_offset_y(o, e->y, 0);
    lv_obj_set_style_shadow_color(o, lv_color_hex(p->shadow), 0);
    lv_obj_set_style_shadow_opa(o, (lv_opa_t)(opa > 100 ? 255 : opa * 255 / 100), 0);
}

static void glow(lv_obj_t *o, uint32_t color, int32_t width, lv_opa_t opa)
{
    lv_obj_set_style_shadow_width(o, width, 0);
    lv_obj_set_style_shadow_spread(o, 1, 0);
    lv_obj_set_style_shadow_offset_y(o, 0, 0);
    lv_obj_set_style_shadow_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_shadow_opa(o, opa, 0);
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *font, uint32_t color, int32_t x, int32_t y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static void center_text(lv_obj_t *parent, const char *s, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = text(parent, s, font, color, 0, 0);
    lv_obj_center(l);
}

/* ---------------- sheet sections ---------------- */

static void swatch_row(lv_obj_t *parent, int32_t x, int32_t y, const char *name, const uint32_t *colors,
                       const char *const *labels, int n)
{
    text(parent, name, F.small_strong, WARM.text2, x, y + 18);
    for (int i = 0; i < n; i++) {
        int32_t sx = x + 96 + i * 82;
        lv_obj_t *s = box(parent, sx, y, 74, 46, colors[i], 8);
        outline(s, 0x000000, 1);
        lv_obj_set_style_border_opa(s, LV_OPA_10, 0);
        char hex[16];
        snprintf(hex, sizeof(hex), "#%06X", (unsigned)colors[i]);
        text(parent, labels[i], F.caption, WARM.text, sx, y + 50);
        text(parent, hex, F.caption, WARM.text3, sx, y + 64);
    }
}

static void color_section(lv_obj_t *root)
{
    text(root, "Colour", F.title, WARM.text, 48, 150);
    text(root, "Ink and paper, lit by a single amber light. Amber marks focus, selection and the primary action.",
         F.small, WARM.text2, 48, 180);
    static const uint32_t ink[] = { LD_INK_50, LD_INK_100, LD_INK_200, LD_INK_300, LD_INK_400, LD_INK_500,
                                    LD_INK_600, LD_INK_700, LD_INK_800, LD_INK_900, LD_INK_950 };
    static const char *ink_l[] = { "50", "100", "200", "300", "400", "500", "600", "700", "800", "900", "950" };
    static const uint32_t paper[] = { LD_PAPER_0, LD_PAPER_50, LD_PAPER_100, LD_PAPER_200, LD_PAPER_300, LD_PAPER_400 };
    static const char *paper_l[] = { "0", "50", "100", "200", "300", "400" };
    static const uint32_t amber[] = { LD_AMBER_100, LD_AMBER_200, LD_AMBER_300, LD_AMBER_400, LD_AMBER_500,
                                      LD_AMBER_600, LD_AMBER_700, LD_AMBER_800 };
    static const char *amber_l[] = { "100", "200", "300 glow", "400", "500", "600", "700", "800" };
    static const uint32_t sig[] = { LD_EMBER, LD_COPPER, LD_JADE, LD_SKY };
    static const char *sig_l[] = { "Ember", "Copper", "Jade", "Sky" };
    swatch_row(root, 48, 214, "Ink", ink, ink_l, 11);
    swatch_row(root, 48, 304, "Paper", paper, paper_l, 6);
    swatch_row(root, 48, 394, "Amber", amber, amber_l, 8);
    swatch_row(root, 48, 484, "Signals", sig, sig_l, 4);
    // a note on contrast, next to the signals
    text(root, "All text and focus colours meet WCAG AA in every theme and accent, enforced by a unit test (text 7:1+,",
         F.small, WARM.text2, 480, 488);
    text(root, "secondary 4.5:1+, hints, focus rings and input outlines 3:1+). Text on amber is dark ink.", F.small,
         WARM.text2, 480, 508);
}

static void type_section(lv_obj_t *root)
{
    int32_t x = 1080;
    text(root, "Type", F.title, WARM.text, x, 150);
    text(root, "Inter and JetBrains Mono (SIL OFL)", F.small, WARM.text2, x, 180);
    struct {
        const lv_font_t *f;
        const char *sample, *meta;
    } rows[] = {
        { F.display, "Good evening", "Display  Inter Display SemiBold 40" },
        { F.headline, "Your files, at a glance", "Headline  Inter Display SemiBold 28" },
        { F.title, "Recent documents", "Title  Inter SemiBold 20" },
        { F.body, "Lumen keeps the light on for what you are doing.", "Body  Inter Regular 15" },
        { F.body_strong, "Save changes", "Body strong  Inter Medium 15" },
        { F.small, "Modified 3 minutes ago by Ben", "Small  Inter Regular 13" },
        { F.caption, "SHARED WITH YOU", "Caption  Inter Medium 11" },
        { F.mono, "ben@lumen:~$ make check", "Mono  JetBrains Mono 14" },
    };
    int32_t y = 214;
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        int32_t lh = lv_font_get_line_height(rows[i].f);
        text(root, rows[i].meta, F.caption, WARM.text3, x, y + (lh - lv_font_get_line_height(F.caption)) / 2);
        lv_obj_t *s = text(root, rows[i].sample, rows[i].f, WARM.text, x + 250, y);
        if (rows[i].f == F.caption)
            lv_obj_set_style_text_letter_space(s, 1, 0);
        y += lh + 10;
    }
}

static void shape_section(lv_obj_t *root)
{
    int32_t x = 48, y = 590;
    text(root, "Space, shape and elevation", F.title, WARM.text, x, y);
    static const int sp[] = { 4, 8, 12, 16, 24, 32, 48, 64 };
    for (int i = 0; i < 8; i++) {
        int32_t bx = x + i * 78;
        box(root, bx, y + 40 + 64 - sp[i], sp[i], sp[i], LD_AMBER_300, 2);
        char t[8];
        snprintf(t, sizeof(t), "%d", sp[i]);
        text(root, t, F.caption, WARM.text2, bx, y + 110);
    }
    static const int rad[] = { 6, 8, 10, 12 };
    static const char *radl[] = { "6 small", "8 control", "10 card", "12 window" };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *r = box(root, x + 660 + i * 100, y + 48, 72, 56, LD_PAPER_0, rad[i]);
        outline(r, LD_PAPER_400, 1);
        text(root, radl[i], F.caption, WARM.text2, x + 660 + i * 100, y + 110);
    }
    for (int lvl = 0; lvl < 5; lvl++) {
        lv_obj_t *c = box(root, x + 1100 + lvl * 160, y + 40, 120, 64, LD_PAPER_0, 10);
        elevate(c, &WARM, lvl);
        char t[8];
        snprintf(t, sizeof(t), "%d", lvl);
        center_text(c, t, F.title, WARM.text2);
    }
    static const char *elev[] = { "flat", "card", "menu", "window", "dialog" };
    for (int lvl = 0; lvl < 5; lvl++)
        text(root, elev[lvl], F.caption, WARM.text2, x + 1100 + lvl * 160, y + 110);
}

static void accents_section(lv_obj_t *root)
{
    int32_t x = 1960, y = 150;
    text(root, "Accents", F.title, WARM.text, x, y);
    text(root, "Amber is the default. Every accent is contrast-checked on every theme (tests/unit/test_design.c).",
         F.small, WARM.text2, x, y + 30);
    const lumen_theme_id themes[3] = { LUMEN_THEME_WARM, LUMEN_THEME_LIGHT, LUMEN_THEME_DARK };
    for (int t = 0; t < 3; t++) {
        lumen_palette base = lumen_palette_make(themes[t], LUMEN_ACCENT_AMBER);
        int32_t ry = y + 64 + t * 118;
        lv_obj_t *band = box(root, x, ry, 960, 106, base.bg, 12);
        outline(band, base.border, 1);
        text(band, base.name + 6, F.small_strong, base.text2, 16, 8); /* "Warm", "Light", "Dark" */
        for (int a = 0; a < LUMEN_ACCENT_COUNT; a++) {
            lumen_palette p = lumen_palette_make(themes[t], (lumen_accent_id)a);
            int32_t cx = 16 + a * 156;
            box(band, cx + 34, 30, LD_WICK_W, LD_WICK_H, p.accent, 2); /* the wick */
            lv_obj_t *b = box(band, cx, 42, 104, 30, p.accent, LD_RADIUS_CONTROL);
            center_text(b, LUMEN_ACCENTS[a].name, F.small_strong, p.on_accent);
            lv_obj_t *sw = box(band, cx + 112, 45, 36, 22, p.accent, LV_RADIUS_CIRCLE);
            box(sw, 16, 2, 18, 18, 0xFFFFFF, LV_RADIUS_CIRCLE);
            text(band, "Link text", F.caption, p.accent_text, cx, 80);
            lv_obj_t *tint = box(band, cx + 64, 78, 84, 18, p.accent_tint, 5);
            center_text(tint, "Selected", F.caption, p.text);
        }
    }
}

/* ---------------- a themed desktop with a window ---------------- */

static void window_controls(lv_obj_t *tb, const lumen_palette *p, int32_t w)
{
    // close, maximize, minimize as monochrome glyphs in 28 px rounded-square hit targets
    lv_obj_t *close = box(tb, w - 40, 6, 28, 28, p->bg, 6);
    center_text(close, LV_SYMBOL_CLOSE, &lv_font_montserrat_14, p->text2);
    lv_obj_t *max = box(tb, w - 72, 6, 28, 28, p->bg, 6);
    lv_obj_t *sq = box(max, 9, 9, 10, 10, p->bg, 2);
    lv_obj_set_style_bg_opa(sq, LV_OPA_TRANSP, 0);
    outline(sq, p->text2, 2);
    lv_obj_t *min = box(tb, w - 104, 6, 28, 28, p->bg, 6);
    box(min, 8, 15, 12, 2, p->text2, 1);
}

static int32_t button_w(const char *label) { return text_w(label, F.body_strong) + 36; }

static lv_obj_t *button(lv_obj_t *parent, int32_t x, int32_t y, const char *label, uint32_t bg, uint32_t fg,
                        uint32_t border)
{
    lv_obj_t *b = box(parent, x, y, button_w(label), LD_CONTROL_H, bg, LD_RADIUS_CONTROL);
    if (border)
        outline(b, border, 1);
    center_text(b, label, F.body_strong, fg);
    return b;
}

static void focus_ring(lv_obj_t *o, const lumen_palette *p)
{
    lv_obj_set_style_outline_color(o, lv_color_hex(p->focus), 0);
    lv_obj_set_style_outline_width(o, LD_FOCUS_RING, 0);
    lv_obj_set_style_outline_pad(o, 2, 0);
    glow(o, p->accent, 14, LV_OPA_40);
}

static void sidebar(lv_obj_t *win, const lumen_palette *p, int32_t h)
{
    lv_obj_t *sb = box(win, 0, LD_TITLEBAR_H, 210, h - LD_TITLEBAR_H, p->sunken, 0);
    text(sb, "PLACES", F.caption, p->text3, 20, 16);
    static const char *items[] = { "Home", "Documents", "Downloads", "Pictures", "Music", "Trash" };
    static const uint32_t tint[] = { LD_SKY, LD_AMBER_500, LD_JADE, 0x8E6CE0, LD_EMBER, LD_INK_400 };
    for (int i = 0; i < 6; i++) {
        int32_t y = 40 + i * 36;
        bool sel = i == 1;
        if (sel) {
            lv_obj_t *hl = box(sb, 10, y, 190, 32, p->accent_tint, LD_RADIUS_SMALL);
            box(hl, 0, 8, 3, 16, p->accent, 2); // selection indicator
        }
        lv_obj_t *ic = box(sb, 22, y + 7, 18, 18, tint[i], 5);
        (void)ic;
        text(sb, items[i], sel ? F.body_strong : F.body, sel ? p->text : p->text2, 52, y + 6);
    }
}

static void controls(lv_obj_t *c, const lumen_palette *p)
{
    text(c, "Buttons", F.title, p->text, 24, 18);
    int32_t x = 24, y = 56;
    lv_obj_t *b = button(c, x, y, "Save", p->accent, p->on_accent, 0);
    x += button_w("Save") + 12;
    button(c, x, y, "Cancel", p->surface, p->text, p->control_border);
    x += button_w("Cancel") + 12;
    b = button(c, x, y, "Learn more", p->bg, p->accent_text, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    x += button_w("Learn more") + 12;
    button(c, x, y, "Delete", p->danger, 0xFFFFFF, 0);
    x += button_w("Delete") + 12;
    button(c, x, y, "Disabled", p->sunken, p->text3, 0);

    // states
    static const char *st[] = { "Default", "Hover", "Pressed", "Focused" };
    x = 24;
    y = 108;
    for (int i = 0; i < 4; i++) {
        uint32_t bg = i == 1 ? p->hover : i == 2 ? p->sunken : p->surface;
        b = button(c, x, y, st[i], bg, p->text, p->control_border);
        if (i == 3)
            focus_ring(b, p);
        x += button_w(st[i]) + 14;
    }

    text(c, "Controls", F.title, p->text, 24, 168);
    // focused text field with caret
    lv_obj_t *tf = box(c, 24, 206, 250, LD_CONTROL_H, p->surface, LD_RADIUS_CONTROL);
    outline(tf, p->focus, 2);
    glow(tf, p->accent, 14, LV_OPA_30);
    text(tf, "Quarterly report", F.body, p->text, 12, 8);
    box(tf, 12 + text_w("Quarterly report", F.body) + 2, 8, 2, 20, p->accent, 1);
    lv_obj_t *tf2 = box(c, 290, 206, 220, LD_CONTROL_H, p->surface, LD_RADIUS_CONTROL);
    outline(tf2, p->control_border, 1);
    text(tf2, "Search files", F.body, p->text3, 12, 8);
    lv_obj_t *dd = box(c, 526, 206, 140, LD_CONTROL_H, p->surface, LD_RADIUS_CONTROL);
    outline(dd, p->control_border, 1);
    text(dd, "Medium", F.body, p->text, 12, 8);
    text(dd, LV_SYMBOL_DOWN, &lv_font_montserrat_14, p->text2, 112, 11);

    // checkbox, radio, switches
    y = 262;
    lv_obj_t *cb = box(c, 24, y + 2, 20, 20, p->accent, 5);
    center_text(cb, LV_SYMBOL_OK, &lv_font_montserrat_14, p->on_accent);
    text(c, "Sync on metered networks", F.body, p->text, 54, y);
    lv_obj_t *rb = box(c, 290, y + 2, 20, 20, p->surface, LV_RADIUS_CIRCLE);
    outline(rb, p->control_border, 2);
    text(c, "Ask every time", F.body, p->text, 320, y);
    lv_obj_t *sw_on = box(c, 476, y, 44, 24, p->accent, LV_RADIUS_CIRCLE);
    box(sw_on, 22, 2, 20, 20, 0xFFFFFF, LV_RADIUS_CIRCLE);
    lv_obj_t *sw_off = box(c, 534, y, 44, 24, p->sunken, LV_RADIUS_CIRCLE);
    outline(sw_off, p->control_border, 1);
    box(sw_off, 3, 3, 18, 18, p->text3, LV_RADIUS_CIRCLE);

    // slider and progress
    y = 312;
    text(c, "Volume", F.small, p->text2, 24, y);
    lv_obj_t *track = box(c, 90, y + 7, 240, 6, p->sunken, LV_RADIUS_CIRCLE);
    outline(track, p->border, 1);
    box(track, 0, 0, 150, 6, p->accent, LV_RADIUS_CIRCLE);
    lv_obj_t *knob = box(c, 90 + 150 - 10, y + 0, 20, 20, 0xFFFFFF, LV_RADIUS_CIRCLE);
    outline(knob, p->control_border, 1);
    elevate(knob, p, 1);
    text(c, "Copying 12 of 30 files", F.small, p->text2, 360, y);
    lv_obj_t *prog = box(c, 524, y + 7, 140, 6, p->sunken, LV_RADIUS_CIRCLE);
    box(prog, 0, 0, 56, 6, p->accent, LV_RADIUS_CIRCLE);

    // tabs and chips
    y = 356;
    static const char *tabs[] = { "Overview", "Activity", "Sharing" };
    x = 24;
    for (int i = 0; i < 3; i++) {
        lv_obj_t *t = text(c, tabs[i], i == 0 ? F.body_strong : F.body, i == 0 ? p->text : p->text2, x, y);
        int32_t tw = text_w(tabs[i], i == 0 ? F.body_strong : F.body);
        if (i == 0)
            box(c, x, y + 28, tw, 3, p->accent, 2);
        (void)t;
        x += tw + 28;
    }
    box(c, 24, y + 31, 640, 1, p->border, 0);
    static const char *chips[] = { "Recent", "Shared", "Starred" };
    x = 360;
    for (int i = 0; i < 3; i++) {
        int32_t cw = text_w(chips[i], F.small_strong) + 24;
        lv_obj_t *ch = box(c, x, y - 2, cw, 28, i == 0 ? p->accent_tint : p->surface, LV_RADIUS_CIRCLE);
        if (i)
            outline(ch, p->border, 1);
        center_text(ch, chips[i], F.small_strong, i == 0 ? p->accent_text : p->text2);
        x += cw + 8;
    }

    // a list card
    lv_obj_t *card = box(c, 24, 410, 640, 132, p->surface, LD_RADIUS_CARD);
    outline(card, p->border, 1);
    elevate(card, p, 1);
    static const char *t1[] = { "Budget 2027.lsheet", "Lumen roadmap.ldoc", "Photos from Neenah" };
    static const char *t2[] = { "Edited today at 11:20", "Shared with the team", "48 items" };
    for (int i = 0; i < 3; i++) {
        int32_t ry = 10 + i * 40;
        box(card, 16, ry + 6, 26, 26, i == 0 ? LD_JADE : i == 1 ? LD_AMBER_500 : LD_SKY, 6);
        text(card, t1[i], F.body_strong, p->text, 56, ry + 1);
        text(card, t2[i], F.small, p->text2, 56, ry + 20);
        if (i < 2)
            box(card, 56, ry + 40, 568, 1, p->border, 0);
    }
}

static void menu_popover(lv_obj_t *parent, const lumen_palette *p, int32_t x, int32_t y)
{
    lv_obj_t *m = box(parent, x, y, 210, 136, p->raised, LD_RADIUS_CARD);
    outline(m, p->border, 1);
    elevate(m, p, 2);
    static const char *items[] = { "Open", "Rename", "Share…", "Move to Trash" };
    for (int i = 0; i < 4; i++) {
        int32_t iy = 6 + i * 31;
        if (i == 1)
            box(m, 6, iy, 198, 30, p->hover, LD_RADIUS_SMALL);
        text(m, items[i], F.body, i == 3 ? p->danger : p->text, 18, iy + 5);
    }
}

static void lantern(lv_obj_t *parent, int32_t x, int32_t y, int32_t d)
{
    lv_obj_t *l = box(parent, x, y, d, d, LD_AMBER_300, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_grad_color(l, lv_color_hex(LD_AMBER_500), 0);
    lv_obj_set_style_bg_grad_dir(l, LV_GRAD_DIR_VER, 0);
    glow(l, LD_AMBER_400, d, LV_OPA_60);
}

static void panel(lv_obj_t *desk, const lumen_palette *p, int32_t cx, int32_t y)
{
    int32_t w = 640;
    lv_obj_t *pn = box(desk, cx - w / 2, y, w, 56, p->raised, 16);
    outline(pn, p->border, 1);
    elevate(pn, p, 2);
    lantern(pn, 14, 10, 36);
    static const uint32_t g1[] = { LD_SKY, LD_JADE, LD_AMBER_500, 0x8E6CE0, LD_EMBER };
    static const uint32_t g2[] = { 0x2B5CC0, 0x1F7550, LD_AMBER_700, 0x6B4CC0, 0xA82E33 };
    for (int i = 0; i < 5; i++) {
        lv_obj_t *t = box(pn, 70 + i * 46, 10, 34, 34, g1[i], 8);
        lv_obj_set_style_bg_grad_color(t, lv_color_hex(g2[i]), 0);
        lv_obj_set_style_bg_grad_dir(t, LV_GRAD_DIR_VER, 0);
        if (i == 0 || i == 2) // running
            box(pn, 70 + i * 46 + 14, 48, i == 0 ? 12 : 6, 4, p->accent, 2);
    }
    text(pn, LV_SYMBOL_WIFI "   " LV_SYMBOL_VOLUME_MAX "   " LV_SYMBOL_BATTERY_3, &lv_font_montserrat_16, p->text2, 400, 19);
    text(pn, "11:52", F.body_strong, p->text, 540, 8);
    text(pn, "Tue 29 Dec", F.caption, p->text2, 540, 30);
}

static void theme_panel(lv_obj_t *root, const lumen_palette *p, int32_t x, int32_t y, uint32_t desk_top,
                        uint32_t desk_bottom)
{
    text(root, p->name, F.title, WARM.text, x, y);
    lv_obj_t *desk = box(root, x, y + 36, 920, 860, desk_top, 16);
    lv_obj_set_style_bg_grad_color(desk, lv_color_hex(desk_bottom), 0);
    lv_obj_set_style_bg_grad_dir(desk, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_clip_corner(desk, true, 0);

    int32_t ww = 880, wh = 640;
    lv_obj_t *win = box(desk, 20, 28, ww, wh, p->bg, LD_RADIUS_WINDOW);
    outline(win, p->border, 1);
    elevate(win, p, 3);
    lv_obj_set_style_clip_corner(win, true, 0);
    lv_obj_t *tb = box(win, 0, 0, ww, LD_TITLEBAR_H, p->bg, 0);
    box(tb, ww / 2 - LD_WICK_W / 2, 0, LD_WICK_W, LD_WICK_H, p->accent, 2); // the wick
    lv_obj_t *title = text(tb, "Documents — Files", F.body_strong, p->text, 0, 0);
    lv_obj_align(title, LV_ALIGN_CENTER, 0, 1);
    window_controls(tb, p, ww);
    sidebar(win, p, wh);
    lv_obj_t *content = box(win, 210, LD_TITLEBAR_H, ww - 210, wh - LD_TITLEBAR_H, p->bg, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    controls(content, p);
    menu_popover(desk, p, 700, 540);

    // an inactive window peeking out behind, to show the difference (no wick, muted title)
    panel(desk, p, 460, 780);
}

static void header(lv_obj_t *root)
{
    lantern(root, 48, 40, 48);
    text(root, "Lumen", F.display, WARM.text, 116, 36);
    text(root, "Design system  ·  v0.2  ·  three themes, six accents", F.body, WARM.text2, 252, 54);
    text(root, "Signature details:  the wick (amber bar on the active title bar)  ·  glow focus  ·  integrated title bars  ·  the lantern launcher",
         F.small, WARM.text2, 48, 104);
}

/* ---------------- main ---------------- */

static uint32_t framebuffer[W * H];
static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a;
    (void)px;
    lv_display_flush_ready(d);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s FONT_DIR OUT.png\n", argv[0]);
        return 2;
    }
    const char *dir = argv[1];
    WARM = lumen_palette_make(LUMEN_THEME_WARM, LUMEN_ACCENT_AMBER);
    LIGHT = lumen_palette_make(LUMEN_THEME_LIGHT, LUMEN_ACCENT_AMBER);
    DARK = lumen_palette_make(LUMEN_THEME_DARK, LUMEN_ACCENT_AMBER);
    lv_init();
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(disp, framebuffer, NULL, sizeof(framebuffer), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush_cb);

    F.display = load(dir, "InterDisplay-SemiBold.ttf", LD_TYPE_DISPLAY, &lv_font_montserrat_28);
    F.headline = load(dir, "InterDisplay-SemiBold.ttf", LD_TYPE_HEADLINE, &lv_font_montserrat_28);
    F.title = load(dir, "Inter-SemiBold.ttf", LD_TYPE_TITLE, &lv_font_montserrat_20);
    F.body = load(dir, "Inter-Regular.ttf", LD_TYPE_BODY, &lv_font_montserrat_16);
    F.body_strong = load(dir, "Inter-Medium.ttf", LD_TYPE_BODY, &lv_font_montserrat_16);
    F.small = load(dir, "Inter-Regular.ttf", LD_TYPE_SMALL, &lv_font_montserrat_14);
    F.small_strong = load(dir, "Inter-Medium.ttf", LD_TYPE_SMALL, &lv_font_montserrat_14);
    F.caption = load(dir, "Inter-Medium.ttf", LD_TYPE_CAPTION, &lv_font_montserrat_14);
    F.mono = load(dir, "JetBrainsMono-Regular.ttf", LD_TYPE_MONO, &lv_font_montserrat_14);

    lv_obj_t *root = lv_screen_active();
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root, lv_color_hex(0xEAE6DE), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(root, 0, 0);

    header(root);
    color_section(root);
    type_section(root);
    shape_section(root);
    accents_section(root);
    theme_panel(root, &WARM, 48, 740, LD_PAPER_200, LD_PAPER_400);
    theme_panel(root, &LIGHT, 1016, 740, 0xE6E9F0, 0xC3C8D6);
    theme_panel(root, &DARK, 1984, 740, 0x1A1F3D, LD_INK_950);

    lv_refr_now(disp);
    int rc = pngw_write_xrgb8888(argv[2], framebuffer, W, H, W * 4);
    printf("stylesheet: %s %s\n", rc == 0 ? "wrote" : "FAILED", argv[2]);
    return rc == 0 ? 0 : 1;
}
