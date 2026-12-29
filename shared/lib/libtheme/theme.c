// SPDX-License-Identifier: MIT
// The Lumen LVGL theme: styles for every standard widget, built from the current palette.
#define _GNU_SOURCE
#include "lvgl.h"
#include "src/themes/lv_theme_private.h"
#include <lumen/theme.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef LUMEN_FONT_DIR_DEFAULT
#define LUMEN_FONT_DIR_DEFAULT "/usr/share/fonts/lumen"
#endif

static lumen_appearance A;
static lumen_palette P;
static lumen_fonts F;
static bool inited, fonts_loaded;
static lv_theme_t *TH;
static void (*change_cb)(void *);
static void *change_ud;

/* ---------------- fonts ---------------- */

typedef struct font_file {
    const char *name;
    void *data;
    size_t size;
    bool tried;
} font_file;
static font_file FILES[] = {
    { "Inter-Regular.ttf", NULL, 0, false }, { "Inter-Medium.ttf", NULL, 0, false },
    { "Inter-SemiBold.ttf", NULL, 0, false },
    { "InterDisplay-SemiBold.ttf", NULL, 0, false }, { "JetBrainsMono-Regular.ttf", NULL, 0, false },
};
enum { FF_REGULAR, FF_MEDIUM, FF_SEMIBOLD, FF_DISPLAY, FF_MONO };

static bool dir_exists(const char *p)
{
    struct stat st;
    return p && p[0] && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static const char *font_dir(void)
{
    const char *env = getenv("LUMEN_FONT_DIR");
    if (dir_exists(env))
        return env;
    if (dir_exists("/usr/share/fonts/lumen"))
        return "/usr/share/fonts/lumen";
    return LUMEN_FONT_DIR_DEFAULT;
}

static font_file *file_load(int which)
{
    font_file *f = &FILES[which];
    if (f->tried)
        return f->data ? f : NULL;
    f->tried = true;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", font_dir(), f->name);
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) == 0) {
        long n = ftell(fp);
        if (n > 0 && fseek(fp, 0, SEEK_SET) == 0) {
            f->data = malloc((size_t)n);
            if (f->data && fread(f->data, 1, (size_t)n, fp) == (size_t)n)
                f->size = (size_t)n;
            else {
                free(f->data);
                f->data = NULL;
            }
        }
    }
    fclose(fp);
    return f->data ? f : NULL;
}

static const lv_font_t *font(int which, int px, const lv_font_t *fallback)
{
#if LV_USE_TINY_TTF
    font_file *f = file_load(which);
    if (f) {
        lv_font_t *ft = lv_tiny_ttf_create_data(f->data, f->size, px);
        if (ft) {
            ft->fallback = &lv_font_montserrat_16; // LVGL symbol glyphs
            return ft;
        }
    }
#else
    (void)which;
    (void)px;
#endif
    return fallback;
}

const lumen_fonts *lumen_fonts_get(void)
{
    if (fonts_loaded)
        return &F;
    fonts_loaded = true;
    F.display = font(FF_DISPLAY, LD_TYPE_DISPLAY, &lv_font_montserrat_28);
    F.headline = font(FF_DISPLAY, LD_TYPE_HEADLINE, &lv_font_montserrat_28);
    F.title = font(FF_SEMIBOLD, LD_TYPE_TITLE, &lv_font_montserrat_20);
    F.body = font(FF_REGULAR, LD_TYPE_BODY, &lv_font_montserrat_16);
    F.body_strong = font(FF_MEDIUM, LD_TYPE_BODY, &lv_font_montserrat_16);
    F.small = font(FF_REGULAR, LD_TYPE_SMALL, &lv_font_montserrat_14);
    F.small_strong = font(FF_MEDIUM, LD_TYPE_SMALL, &lv_font_montserrat_14);
    F.caption = font(FF_MEDIUM, LD_TYPE_CAPTION, &lv_font_montserrat_14);
    F.mono = font(FF_MONO, LD_TYPE_MONO, &lv_font_montserrat_14);
    return &F;
}

/* ---------------- styles ---------------- */

static struct {
    lv_style_t scr, layer, card, popup, text_popup, scrollbar, scrollbar_scrolled;
    lv_style_t btn, btn_hover, btn_pressed, btn_checked, btn_disabled, focus;
    lv_style_t field, field_focused, cursor, placeholder;
    lv_style_t cb_main, cb_ind, cb_ind_checked, cb_disabled;
    lv_style_t track, track_ind, knob, switch_knob, switch_track_checked;
    lv_style_t arc_main, arc_ind;
    lv_style_t item, item_hover, item_pressed, item_selected, item_label;
    lv_style_t tab, tab_checked, transparent, pad_none, list_text;
    lv_style_t table_cell, chart_bg, chart_line, header, backdrop, kb_btn;
} S;
static bool styles_made;

/* Button variants layered over the default (accent) button. */
static struct {
    lv_style_t base, hover, pressed;
} V[4];

static void variants_build(void)
{
    for (int k = 1; k < 4; k++) {
        if (styles_made) {
            lv_style_reset(&V[k].base);
            lv_style_reset(&V[k].hover);
            lv_style_reset(&V[k].pressed);
        }
        lv_style_init(&V[k].base);
        lv_style_init(&V[k].hover);
        lv_style_init(&V[k].pressed);
    }
    lv_style_set_bg_color(&V[LUMEN_BUTTON_SECONDARY].base, lumen_c(P.surface));
    lv_style_set_text_color(&V[LUMEN_BUTTON_SECONDARY].base, lumen_c(P.text));
    lv_style_set_border_color(&V[LUMEN_BUTTON_SECONDARY].base, lumen_c(P.control_border));
    lv_style_set_border_width(&V[LUMEN_BUTTON_SECONDARY].base, 1);
    lv_style_set_bg_color(&V[LUMEN_BUTTON_SECONDARY].hover, lumen_c(P.hover));
    lv_style_set_bg_color(&V[LUMEN_BUTTON_SECONDARY].pressed, lumen_c(P.sunken));

    lv_style_set_bg_opa(&V[LUMEN_BUTTON_GHOST].base, LV_OPA_TRANSP);
    lv_style_set_text_color(&V[LUMEN_BUTTON_GHOST].base, lumen_c(P.accent_text));
    lv_style_set_bg_opa(&V[LUMEN_BUTTON_GHOST].hover, LV_OPA_COVER);
    lv_style_set_bg_color(&V[LUMEN_BUTTON_GHOST].hover, lumen_c(P.hover));
    lv_style_set_bg_opa(&V[LUMEN_BUTTON_GHOST].pressed, LV_OPA_COVER);
    lv_style_set_bg_color(&V[LUMEN_BUTTON_GHOST].pressed, lumen_c(P.sunken));

    lv_style_set_bg_color(&V[LUMEN_BUTTON_DESTRUCTIVE].base, lumen_c(P.danger));
    lv_style_set_text_color(&V[LUMEN_BUTTON_DESTRUCTIVE].base, lumen_c(P.on_danger));
    lv_style_set_bg_color(&V[LUMEN_BUTTON_DESTRUCTIVE].hover, lumen_c(lumen_mix(P.danger, P.dark ? 0xFFFFFF : 0, 8)));
    lv_style_set_bg_color(&V[LUMEN_BUTTON_DESTRUCTIVE].pressed, lumen_c(lumen_mix(P.danger, P.dark ? 0xFFFFFF : 0, 16)));
}

static lv_opa_t opa_pct(int pct) { return (lv_opa_t)(pct >= 100 ? 255 : pct * 255 / 100); }

static void set_elevation(lv_style_t *s, int level)
{
    const lumen_elevation *e = &LUMEN_ELEVATION[level < 0 ? 0 : level > 4 ? 4 : level];
    lv_style_set_shadow_width(s, e->blur);
    lv_style_set_shadow_offset_y(s, e->y);
    lv_style_set_shadow_color(s, lumen_c(P.shadow));
    lv_style_set_shadow_opa(s, opa_pct(e->opa * P.shadow_scale / 100));
}

static void set_glow(lv_style_t *s)
{
    lv_style_set_outline_color(s, lumen_c(P.focus));
    lv_style_set_outline_width(s, LD_FOCUS_RING);
    lv_style_set_outline_pad(s, 2);
    lv_style_set_outline_opa(s, LV_OPA_COVER);
    lv_style_set_shadow_color(s, lumen_c(P.accent));
    lv_style_set_shadow_width(s, LD_FOCUS_GLOW * 2 - 2);
    lv_style_set_shadow_spread(s, 1);
    lv_style_set_shadow_offset_y(s, 0);
    lv_style_set_shadow_opa(s, P.dark ? LV_OPA_50 : LV_OPA_40);
}

static void styles_build(void)
{
    if (styles_made) {
        lv_style_t *all = (lv_style_t *)&S;
        for (size_t i = 0; i < sizeof(S) / sizeof(lv_style_t); i++)
            lv_style_reset(&all[i]);
    }
    lv_style_t *all = (lv_style_t *)&S;
    for (size_t i = 0; i < sizeof(S) / sizeof(lv_style_t); i++)
        lv_style_init(&all[i]);
    variants_build();
    styles_made = true;
    const lumen_fonts *f = lumen_fonts_get();

    lv_style_set_bg_color(&S.scr, lumen_c(P.bg));
    lv_style_set_bg_opa(&S.scr, LV_OPA_COVER);
    lv_style_set_text_color(&S.scr, lumen_c(P.text));
    lv_style_set_text_font(&S.scr, f->body);

    lv_style_set_text_color(&S.layer, lumen_c(P.text));
    lv_style_set_text_font(&S.layer, f->body);

    lv_style_set_bg_color(&S.card, lumen_c(P.surface));
    lv_style_set_bg_opa(&S.card, LV_OPA_COVER);
    lv_style_set_border_color(&S.card, lumen_c(P.border));
    lv_style_set_border_width(&S.card, 1);
    lv_style_set_radius(&S.card, LD_RADIUS_CARD);
    lv_style_set_pad_all(&S.card, LD_SPACE_4);
    lv_style_set_pad_gap(&S.card, LD_SPACE_3);
    lv_style_set_text_color(&S.card, lumen_c(P.text));

    lv_style_set_bg_color(&S.popup, lumen_c(P.raised));
    lv_style_set_bg_opa(&S.popup, LV_OPA_COVER);
    lv_style_set_border_color(&S.popup, lumen_c(P.border));
    lv_style_set_border_width(&S.popup, 1);
    lv_style_set_radius(&S.popup, LD_RADIUS_CARD);
    lv_style_set_pad_all(&S.popup, LD_SPACE_1 + 2);
    set_elevation(&S.popup, 2);

    lv_style_set_text_color(&S.text_popup, lumen_c(P.text));
    lv_style_set_text_font(&S.text_popup, f->body);

    lv_style_set_width(&S.scrollbar, 4);
    lv_style_set_pad_right(&S.scrollbar, 3);
    lv_style_set_pad_bottom(&S.scrollbar, 3);
    lv_style_set_pad_top(&S.scrollbar, 3);
    lv_style_set_radius(&S.scrollbar, LV_RADIUS_CIRCLE);
    lv_style_set_bg_color(&S.scrollbar, lumen_c(P.text3));
    lv_style_set_bg_opa(&S.scrollbar, LV_OPA_40);
    lv_style_set_bg_opa(&S.scrollbar_scrolled, LV_OPA_70);

    /* Buttons: default is the accent (primary) button; lumen_button_variant() gives the others. */
    lv_style_set_bg_color(&S.btn, lumen_c(P.accent));
    lv_style_set_bg_opa(&S.btn, LV_OPA_COVER);
    lv_style_set_text_color(&S.btn, lumen_c(P.on_accent));
    lv_style_set_text_font(&S.btn, f->body_strong);
    lv_style_set_radius(&S.btn, LD_RADIUS_CONTROL);
    lv_style_set_pad_hor(&S.btn, 18);
    lv_style_set_pad_ver(&S.btn, (LD_CONTROL_H - LD_TYPE_BODY - 4) / 2);
    lv_style_set_min_height(&S.btn, LD_CONTROL_H);
    lv_style_set_pad_gap(&S.btn, LD_SPACE_2);
    lv_style_set_bg_color(&S.btn_hover, lumen_c(P.accent_hover));
    lv_style_set_bg_color(&S.btn_pressed, lumen_c(P.accent_pressed));
    lv_style_set_bg_color(&S.btn_checked, lumen_c(P.accent_pressed));
    lv_style_set_bg_color(&S.btn_disabled, lumen_c(P.sunken));
    lv_style_set_text_color(&S.btn_disabled, lumen_c(P.text3));
    lv_style_set_border_width(&S.btn_disabled, 0);
    lv_style_set_shadow_width(&S.btn_disabled, 0);
    set_glow(&S.focus);

    /* Text fields, dropdowns, spinboxes */
    lv_style_set_bg_color(&S.field, lumen_c(P.surface));
    lv_style_set_bg_opa(&S.field, LV_OPA_COVER);
    lv_style_set_border_color(&S.field, lumen_c(P.control_border));
    lv_style_set_border_width(&S.field, 1);
    lv_style_set_radius(&S.field, LD_RADIUS_CONTROL);
    lv_style_set_pad_hor(&S.field, LD_SPACE_3);
    lv_style_set_pad_ver(&S.field, (LD_CONTROL_H - LD_TYPE_BODY - 6) / 2);
    lv_style_set_text_color(&S.field, lumen_c(P.text));
    lv_style_set_text_font(&S.field, f->body);
    lv_style_set_border_color(&S.field_focused, lumen_c(P.focus));
    lv_style_set_border_width(&S.field_focused, 2);
    lv_style_set_shadow_color(&S.field_focused, lumen_c(P.accent));
    lv_style_set_shadow_width(&S.field_focused, 12);
    lv_style_set_shadow_spread(&S.field_focused, 0);
    lv_style_set_shadow_opa(&S.field_focused, LV_OPA_30);
    lv_style_set_border_color(&S.cursor, lumen_c(P.accent));
    lv_style_set_border_width(&S.cursor, 2);
    lv_style_set_border_side(&S.cursor, LV_BORDER_SIDE_LEFT);
    lv_style_set_pad_left(&S.cursor, -1);
    lv_style_set_anim_duration(&S.cursor, 500);
    lv_style_set_text_color(&S.placeholder, lumen_c(P.text3));

    /* Checkbox and radio indicator */
    lv_style_set_pad_column(&S.cb_main, LD_SPACE_3);
    lv_style_set_text_font(&S.cb_main, f->body);
    lv_style_set_radius(&S.cb_ind, 5);
    lv_style_set_border_color(&S.cb_ind, lumen_c(P.control_border));
    lv_style_set_border_width(&S.cb_ind, 2);
    lv_style_set_bg_color(&S.cb_ind, lumen_c(P.surface));
    lv_style_set_bg_opa(&S.cb_ind, LV_OPA_COVER);
    lv_style_set_pad_all(&S.cb_ind, 2);
    lv_style_set_bg_color(&S.cb_ind_checked, lumen_c(P.accent));
    lv_style_set_border_color(&S.cb_ind_checked, lumen_c(P.accent));
    lv_style_set_bg_image_src(&S.cb_ind_checked, LV_SYMBOL_OK);
    lv_style_set_text_font(&S.cb_ind_checked, &lv_font_montserrat_14);
    lv_style_set_text_color(&S.cb_ind_checked, lumen_c(P.on_accent));
    lv_style_set_opa(&S.cb_disabled, LV_OPA_50);

    /* Tracks: slider, bar, switch */
    lv_style_set_bg_color(&S.track, lumen_c(P.sunken));
    lv_style_set_bg_opa(&S.track, LV_OPA_COVER);
    lv_style_set_border_color(&S.track, lumen_c(P.border));
    lv_style_set_border_width(&S.track, 1);
    lv_style_set_radius(&S.track, LV_RADIUS_CIRCLE);
    lv_style_set_bg_color(&S.track_ind, lumen_c(P.accent));
    lv_style_set_bg_opa(&S.track_ind, LV_OPA_COVER);
    lv_style_set_radius(&S.track_ind, LV_RADIUS_CIRCLE);
    lv_style_set_bg_color(&S.knob, lv_color_white());
    lv_style_set_bg_opa(&S.knob, LV_OPA_COVER);
    lv_style_set_border_color(&S.knob, lumen_c(P.control_border));
    lv_style_set_border_width(&S.knob, 1);
    lv_style_set_radius(&S.knob, LV_RADIUS_CIRCLE);
    lv_style_set_pad_all(&S.knob, 7);
    set_elevation(&S.knob, 1);
    lv_style_set_bg_color(&S.switch_knob, lv_color_white());
    lv_style_set_bg_opa(&S.switch_knob, LV_OPA_COVER);
    lv_style_set_radius(&S.switch_knob, LV_RADIUS_CIRCLE);
    lv_style_set_pad_all(&S.switch_knob, -3);
    set_elevation(&S.switch_knob, 1);
    lv_style_set_border_width(&S.switch_track_checked, 0);

    lv_style_set_arc_color(&S.arc_main, lumen_c(P.sunken));
    lv_style_set_arc_width(&S.arc_main, 6);
    lv_style_set_arc_rounded(&S.arc_main, true);
    lv_style_set_arc_color(&S.arc_ind, lumen_c(P.accent));
    lv_style_set_arc_width(&S.arc_ind, 6);
    lv_style_set_arc_rounded(&S.arc_ind, true);

    /* List rows, menu items, dropdown options */
    lv_style_set_bg_opa(&S.item, LV_OPA_TRANSP);
    lv_style_set_radius(&S.item, LD_RADIUS_SMALL);
    lv_style_set_pad_hor(&S.item, LD_SPACE_3);
    lv_style_set_pad_ver(&S.item, LD_SPACE_2);
    lv_style_set_pad_column(&S.item, LD_SPACE_3);
    lv_style_set_text_color(&S.item, lumen_c(P.text));
    lv_style_set_text_font(&S.item, f->body);
    lv_style_set_bg_color(&S.item_hover, lumen_c(P.hover));
    lv_style_set_bg_opa(&S.item_hover, LV_OPA_COVER);
    lv_style_set_bg_color(&S.item_pressed, lumen_c(P.sunken));
    lv_style_set_bg_opa(&S.item_pressed, LV_OPA_COVER);
    lv_style_set_bg_color(&S.item_selected, lumen_c(P.accent_tint));
    lv_style_set_bg_opa(&S.item_selected, LV_OPA_COVER);
    lv_style_set_text_color(&S.item_selected, lumen_c(P.text));
    lv_style_set_text_font(&S.item_label, f->body);

    lv_style_set_text_color(&S.list_text, lumen_c(P.text3));
    lv_style_set_text_font(&S.list_text, f->caption);
    lv_style_set_text_letter_space(&S.list_text, 1);
    lv_style_set_pad_hor(&S.list_text, LD_SPACE_3);
    lv_style_set_pad_top(&S.list_text, LD_SPACE_3);
    lv_style_set_pad_bottom(&S.list_text, LD_SPACE_1);

    /* Tabs: text tabs with an accent underline */
    lv_style_set_bg_opa(&S.tab, LV_OPA_TRANSP);
    lv_style_set_text_color(&S.tab, lumen_c(P.text2));
    lv_style_set_text_font(&S.tab, f->body);
    lv_style_set_border_side(&S.tab, LV_BORDER_SIDE_BOTTOM);
    lv_style_set_border_width(&S.tab, 3);
    lv_style_set_border_opa(&S.tab, LV_OPA_TRANSP);
    lv_style_set_border_color(&S.tab, lumen_c(P.accent));
    lv_style_set_radius(&S.tab, 0);
    lv_style_set_text_color(&S.tab_checked, lumen_c(P.text));
    lv_style_set_text_font(&S.tab_checked, f->body_strong);
    lv_style_set_border_opa(&S.tab_checked, LV_OPA_COVER);

    lv_style_set_bg_opa(&S.transparent, LV_OPA_TRANSP);
    lv_style_set_border_width(&S.transparent, 0);
    lv_style_set_pad_all(&S.pad_none, 0);
    lv_style_set_pad_gap(&S.pad_none, 0);

    lv_style_set_border_color(&S.table_cell, lumen_c(P.border));
    lv_style_set_border_width(&S.table_cell, 1);
    lv_style_set_border_side(&S.table_cell, LV_BORDER_SIDE_BOTTOM);
    lv_style_set_pad_all(&S.table_cell, LD_SPACE_3);
    lv_style_set_text_font(&S.table_cell, f->body);

    lv_style_set_line_color(&S.chart_bg, lumen_c(P.border));
    lv_style_set_line_width(&S.chart_line, 2);

    lv_style_set_text_font(&S.header, f->title);
    lv_style_set_text_color(&S.header, lumen_c(P.text));

    lv_style_set_bg_color(&S.backdrop, lumen_c(P.shadow));
    lv_style_set_bg_opa(&S.backdrop, LV_OPA_40);

    lv_style_set_bg_color(&S.kb_btn, lumen_c(P.surface));
    lv_style_set_bg_opa(&S.kb_btn, LV_OPA_COVER);
    lv_style_set_border_color(&S.kb_btn, lumen_c(P.border));
    lv_style_set_border_width(&S.kb_btn, 1);
    lv_style_set_radius(&S.kb_btn, LD_RADIUS_SMALL);
    lv_style_set_text_color(&S.kb_btn, lumen_c(P.text));
}

/* ---------------- apply ---------------- */

#define ADD(st, sel) lv_obj_add_style(obj, &S.st, (sel))
#define IS(cls) lv_obj_check_type(obj, &cls)

static void add_scrollbar(lv_obj_t *obj)
{
    ADD(scrollbar, LV_PART_SCROLLBAR);
    ADD(scrollbar_scrolled, LV_PART_SCROLLBAR | LV_STATE_SCROLLED);
}

static void add_button(lv_obj_t *obj)
{
    ADD(btn, 0);
    ADD(btn_hover, LV_STATE_HOVERED);
    ADD(btn_pressed, LV_STATE_PRESSED);
    ADD(btn_checked, LV_STATE_CHECKED);
    ADD(btn_disabled, LV_STATE_DISABLED);
    ADD(focus, LV_STATE_FOCUS_KEY);
}

static void add_item(lv_obj_t *obj)
{
    ADD(item, 0);
    ADD(item_hover, LV_STATE_HOVERED);
    ADD(item_pressed, LV_STATE_PRESSED);
    ADD(item_selected, LV_STATE_CHECKED);
    ADD(focus, LV_STATE_FOCUS_KEY);
}

static void apply_cb(lv_theme_t *th, lv_obj_t *obj)
{
    (void)th;
    lv_obj_t *parent = lv_obj_get_parent(obj);
    if (!parent) {
        lv_display_t *d = lv_obj_get_display(obj);
        if (obj == lv_display_get_layer_top(d) || obj == lv_display_get_layer_sys(d) ||
            obj == lv_display_get_layer_bottom(d))
            ADD(layer, 0);
        else {
            ADD(scr, 0);
            add_scrollbar(obj);
        }
        return;
    }

    if (IS(lv_obj_class)) {
        /* Plain containers: tabview pieces and menu pieces are styled by their own class below. */
        lv_obj_t *gp = lv_obj_get_parent(parent);
        if (lv_obj_check_type(parent, &lv_tabview_class) || (gp && lv_obj_check_type(gp, &lv_tabview_class))) {
            ADD(transparent, 0);
            return;
        }
        if (lv_obj_check_type(parent, &lv_win_class) || lv_obj_check_type(parent, &lv_tileview_class)) {
            ADD(transparent, 0);
            return;
        }
        ADD(card, 0);
        add_scrollbar(obj);
        return;
    }
    if (IS(lv_button_class)) {
        lv_obj_t *gp = lv_obj_get_parent(parent);
        if (gp && lv_obj_check_type(gp, &lv_tabview_class)) { // tab bar buttons
            ADD(tab, 0);
            ADD(item_hover, LV_STATE_HOVERED);
            ADD(tab_checked, LV_STATE_CHECKED);
            ADD(focus, LV_STATE_FOCUS_KEY);
            return;
        }
        if (lv_obj_check_type(obj, &lv_list_button_class)) {
            add_item(obj);
            return;
        }
        add_button(obj);
        return;
    }
    if (IS(lv_list_class)) {
        ADD(card, 0);
        ADD(pad_none, 0);
        lv_obj_set_style_pad_all(obj, LD_SPACE_1 + 2, 0);
        lv_obj_set_style_pad_row(obj, 2, 0);
        add_scrollbar(obj);
        return;
    }
    if (IS(lv_list_text_class)) {
        ADD(list_text, 0);
        return;
    }
    if (IS(lv_textarea_class)) {
        ADD(field, 0);
        ADD(field_focused, LV_STATE_FOCUSED);
        ADD(cursor, LV_PART_CURSOR | LV_STATE_FOCUSED);
        ADD(placeholder, LV_PART_TEXTAREA_PLACEHOLDER);
        add_scrollbar(obj);
        return;
    }
    if (IS(lv_dropdown_class)) {
        ADD(field, 0);
        ADD(item_hover, LV_STATE_HOVERED);
        ADD(field_focused, LV_STATE_FOCUSED);
        ADD(focus, LV_STATE_FOCUS_KEY);
        return;
    }
    if (IS(lv_dropdownlist_class)) {
        ADD(popup, 0);
        ADD(text_popup, 0);
        ADD(item_label, 0);
        ADD(item_selected, LV_PART_SELECTED | LV_STATE_CHECKED);
        ADD(item_hover, LV_PART_SELECTED | LV_STATE_PRESSED);
        add_scrollbar(obj);
        return;
    }
    if (IS(lv_checkbox_class)) {
        ADD(cb_main, 0);
        ADD(cb_disabled, LV_STATE_DISABLED);
        ADD(cb_ind, LV_PART_INDICATOR);
        ADD(cb_ind_checked, LV_PART_INDICATOR | LV_STATE_CHECKED);
        ADD(focus, LV_PART_INDICATOR | LV_STATE_FOCUS_KEY);
        return;
    }
    if (IS(lv_switch_class)) {
        ADD(track, 0);
        ADD(track_ind, LV_PART_INDICATOR | LV_STATE_CHECKED);
        ADD(switch_knob, LV_PART_KNOB);
        ADD(focus, LV_STATE_FOCUS_KEY);
        return;
    }
    if (IS(lv_slider_class)) {
        ADD(track, 0);
        ADD(track_ind, LV_PART_INDICATOR);
        ADD(knob, LV_PART_KNOB);
        ADD(focus, LV_PART_KNOB | LV_STATE_FOCUS_KEY);
        return;
    }
    if (IS(lv_bar_class)) {
        ADD(track, 0);
        ADD(track_ind, LV_PART_INDICATOR);
        return;
    }
    if (IS(lv_spinner_class) || IS(lv_arc_class)) {
        ADD(arc_main, 0);
        ADD(arc_ind, LV_PART_INDICATOR);
        if (IS(lv_arc_class)) {
            ADD(knob, LV_PART_KNOB);
            ADD(focus, LV_PART_KNOB | LV_STATE_FOCUS_KEY);
        }
        return;
    }
    if (IS(lv_roller_class)) {
        ADD(field, 0);
        ADD(item_selected, LV_PART_SELECTED);
        ADD(field_focused, LV_STATE_FOCUSED);
        return;
    }
    if (IS(lv_spinbox_class)) {
        ADD(field, 0);
        ADD(field_focused, LV_STATE_FOCUSED);
        ADD(cursor, LV_PART_CURSOR);
        return;
    }
    if (IS(lv_keyboard_class)) {
        ADD(card, 0);
        ADD(kb_btn, LV_PART_ITEMS);
        ADD(item_pressed, LV_PART_ITEMS | LV_STATE_PRESSED);
        ADD(btn_checked, LV_PART_ITEMS | LV_STATE_CHECKED);
        return;
    }
    if (IS(lv_buttonmatrix_class)) {
        ADD(transparent, 0);
        ADD(pad_none, 0);
        lv_obj_set_style_pad_gap(obj, LD_SPACE_2, 0);
        ADD(kb_btn, LV_PART_ITEMS);
        ADD(item_hover, LV_PART_ITEMS | LV_STATE_HOVERED);
        ADD(item_pressed, LV_PART_ITEMS | LV_STATE_PRESSED);
        ADD(btn_checked, LV_PART_ITEMS | LV_STATE_CHECKED);
        ADD(focus, LV_PART_ITEMS | LV_STATE_FOCUS_KEY);
        return;
    }
    if (IS(lv_tabview_class)) {
        ADD(transparent, 0);
        ADD(pad_none, 0);
        return;
    }
    if (IS(lv_table_class)) {
        ADD(card, 0);
        ADD(pad_none, 0);
        ADD(table_cell, LV_PART_ITEMS);
        ADD(item_pressed, LV_PART_ITEMS | LV_STATE_PRESSED);
        add_scrollbar(obj);
        return;
    }
    if (IS(lv_chart_class)) {
        ADD(card, 0);
        ADD(chart_bg, 0);
        ADD(chart_line, LV_PART_ITEMS);
        add_scrollbar(obj);
        return;
    }
    if (IS(lv_msgbox_backdrop_class)) {
        ADD(backdrop, 0);
        return;
    }
    if (IS(lv_msgbox_class)) {
        ADD(card, 0);
        ADD(text_popup, 0);
        lv_obj_set_style_radius(obj, LD_RADIUS_WINDOW, 0);
        lv_obj_set_style_bg_color(obj, lumen_c(P.raised), 0);
        lumen_style_elevation(obj, 4, 0);
        return;
    }
    if (IS(lv_msgbox_header_class) || IS(lv_msgbox_footer_class) || IS(lv_msgbox_content_class)) {
        ADD(transparent, 0);
        if (IS(lv_msgbox_header_class))
            ADD(header, 0);
        return;
    }
    if (IS(lv_menu_class) || IS(lv_menu_page_class) || IS(lv_menu_main_cont_class) ||
        IS(lv_menu_sidebar_cont_class)) {
        ADD(transparent, 0);
        return;
    }
    if (IS(lv_menu_cont_class)) {
        add_item(obj);
        return;
    }
    if (IS(lv_menu_section_class)) {
        ADD(card, 0);
        ADD(pad_none, 0);
        return;
    }
    if (IS(lv_calendar_class)) {
        ADD(card, 0);
        return;
    }
    if (IS(lv_win_class)) {
        ADD(card, 0);
        ADD(pad_none, 0);
        return;
    }
}

/* ---------------- public ---------------- */

void lumen_theme_init(const lumen_appearance *a)
{
    if (inited && !a)
        return;
    A = a ? *a : lumen_appearance_load();
    P = lumen_palette_make(A.theme, A.accent);
    styles_build();
    if (!TH) {
        TH = lv_theme_create();
        lv_theme_set_apply_cb(TH, apply_cb);
    }
    const lumen_fonts *f = lumen_fonts_get();
    TH->color_primary = lumen_c(P.accent);
    TH->color_secondary = lumen_c(P.info);
    TH->font_small = f->small;
    TH->font_normal = f->body;
    TH->font_large = f->title;
    inited = true;
}

const lumen_palette *lumen_theme_palette(void)
{
    lumen_theme_init(NULL);
    return &P;
}

lumen_appearance lumen_theme_appearance(void)
{
    lumen_theme_init(NULL);
    return A;
}

void lumen_theme_apply(lv_display_t *disp)
{
    lumen_theme_init(NULL);
    lv_display_set_theme(disp, TH);
    // lv_display_set_theme only restyles an empty active screen; restyle existing trees and the layers too
    lv_theme_apply(lv_display_get_screen_active(disp));
    lv_theme_apply(lv_display_get_layer_top(disp));
    lv_theme_apply(lv_display_get_layer_sys(disp));
}

void lumen_theme_set(const lumen_appearance *a)
{
    if (!a)
        return;
    lumen_theme_init(a);
    lv_obj_report_style_change(NULL); // the styles changed in place: refresh every object using them
    if (change_cb)
        change_cb(change_ud);
}

void lumen_theme_on_change(void (*cb)(void *), void *userdata)
{
    change_cb = cb;
    change_ud = userdata;
}

void lumen_style_elevation(lv_obj_t *obj, int level, lv_style_selector_t sel)
{
    lumen_theme_init(NULL);
    const lumen_elevation *e = &LUMEN_ELEVATION[level < 0 ? 0 : level > 4 ? 4 : level];
    lv_obj_set_style_shadow_width(obj, e->blur, sel);
    lv_obj_set_style_shadow_offset_y(obj, e->y, sel);
    lv_obj_set_style_shadow_spread(obj, 0, sel);
    lv_obj_set_style_shadow_color(obj, lumen_c(P.shadow), sel);
    lv_obj_set_style_shadow_opa(obj, opa_pct(e->opa * P.shadow_scale / 100), sel);
}

void lumen_style_glow(lv_obj_t *obj, lv_style_selector_t sel)
{
    lumen_theme_init(NULL);
    lv_obj_add_style(obj, &S.focus, sel);
}

void lumen_button_variant(lv_obj_t *btn, lumen_button_kind kind)
{
    lumen_theme_init(NULL);
    if ((unsigned)kind > LUMEN_BUTTON_DESTRUCTIVE || kind == LUMEN_BUTTON_PRIMARY)
        return;
    lv_obj_add_style(btn, &V[kind].base, 0);
    lv_obj_add_style(btn, &V[kind].hover, LV_STATE_HOVERED);
    lv_obj_add_style(btn, &V[kind].pressed, LV_STATE_PRESSED);
}
