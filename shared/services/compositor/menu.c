// SPDX-License-Identifier: MIT
// The window menu (Alt+F3 or right-click on a title bar): minimize, maximize, keep above, move to
// another desktop, close. Built with LVGL on the output's top layer.
#include "comp.h"

#include <stdio.h>

enum {
    ACT_MINIMIZE = 1, ACT_MAXIMIZE, ACT_KEEP_ABOVE, ACT_ALL_DESKTOPS, ACT_FULLSCREEN, ACT_CLOSE,
    ACT_DESKTOP_BASE = 100,
};

static lv_obj_t *menu_output_layer;

static void item_clicked(lv_event_t *e)
{
    uint32_t act = (uint32_t)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    comp_window *w = window_by_gid(C.menu_gid);
    menu_close();
    if (!w)
        return;
    switch (act) {
    case ACT_MINIMIZE: wm_minimize(w); break;
    case ACT_MAXIMIZE: wm_maximize(w, w->tile != TILE_MAXIMIZED); break;
    case ACT_KEEP_ABOVE: wm_set_keep_above(w, !w->keep_above); break;
    case ACT_ALL_DESKTOPS: wm_send_to_desktop(w, w->desktop < 0 ? C.desktop : -1); break;
    case ACT_FULLSCREEN: wm_set_fullscreen(w, !w->fullscreen); break;
    case ACT_CLOSE: wm_close(w); break;
    default:
        if (act >= ACT_DESKTOP_BASE && act < ACT_DESKTOP_BASE + (uint32_t)C.ndesktops)
            wm_send_to_desktop(w, (int)(act - ACT_DESKTOP_BASE));
        break;
    }
}

static void add_item(lv_obj_t *menu, const char *text, uint32_t act, bool checked)
{
    const lumen_palette *p = lumen_theme_palette();
    lv_obj_t *b = lv_button_create(menu);
    lv_obj_remove_style_all(b);
    lv_obj_set_width(b, LV_PCT(100));
    lv_obj_set_height(b, 32);
    lv_obj_set_style_radius(b, LD_RADIUS_SMALL, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_HOVERED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, lumen_c(p->hover), LV_STATE_HOVERED);
    lv_obj_set_style_bg_color(b, lumen_c(p->sunken), LV_STATE_PRESSED);
    lv_obj_set_style_pad_hor(b, 10, 0);
    lv_obj_t *mark = lv_label_create(b);
    lv_label_set_text(mark, checked ? LV_SYMBOL_OK : "");
    lv_obj_set_style_text_color(mark, lumen_c(p->accent_text), 0);
    lv_obj_set_style_text_font(mark, &lv_font_montserrat_14, 0);
    lv_obj_align(mark, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_remove_flag(mark, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lumen_c(act == ACT_CLOSE ? p->danger : p->text), 0);
    lv_obj_set_style_text_font(l, lumen_fonts_get()->body, 0);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 22, 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(b, (void *)(uintptr_t)act);
    lv_obj_add_event_cb(b, item_clicked, LV_EVENT_CLICKED, NULL);
}

void menu_open(comp_window *w, int32_t gx, int32_t gy)
{
    menu_close();
    comp_output *o = output_at(gx, gy);
    if (!o)
        o = w->output;
    lv_obj_t *m = lv_obj_create(lv_display_get_layer_top(o->disp));
    lv_obj_remove_flag(m, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(m, 230);
    lv_obj_set_height(m, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(m, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(m, 6, 0);
    lv_obj_set_style_pad_row(m, 2, 0);
    const lumen_palette *p = lumen_theme_palette();
    lv_obj_set_style_radius(m, LD_RADIUS_CARD, 0);
    lv_obj_set_style_bg_color(m, lumen_c(p->raised), 0);
    lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(m, lumen_c(p->border), 0);
    lv_obj_set_style_border_width(m, 1, 0);
    lumen_style_elevation(m, 2, 0);
    add_item(m, "Minimize", ACT_MINIMIZE, false);
    add_item(m, w->tile == TILE_MAXIMIZED ? "Restore" : "Maximize", ACT_MAXIMIZE, false);
    add_item(m, "Fullscreen", ACT_FULLSCREEN, w->fullscreen);
    add_item(m, "Keep Above Others", ACT_KEEP_ABOVE, w->keep_above);
    add_item(m, "On All Desktops", ACT_ALL_DESKTOPS, w->desktop < 0);
    for (int d = 0; d < C.ndesktops; d++) {
        char t[48];
        snprintf(t, sizeof(t), "Move to Desktop %d", d + 1);
        add_item(m, t, ACT_DESKTOP_BASE + (uint32_t)d, w->desktop == d);
    }
    add_item(m, "Close", ACT_CLOSE, false);
    lv_obj_update_layout(m);
    int32_t mw = lv_obj_get_width(m), mh = lv_obj_get_height(m);
    int32_t lx = gx - o->info.x, ly = gy - o->info.y;
    if (lx + mw > (int32_t)o->info.width)
        lx = (int32_t)o->info.width - mw;
    if (ly + mh > (int32_t)o->info.height)
        ly = (int32_t)o->info.height - mh;
    lv_obj_set_pos(m, lx < 0 ? 0 : lx, ly < 0 ? 0 : ly);
    C.menu = m;
    C.menu_gid = w->gid;
    menu_output_layer = lv_display_get_layer_top(o->disp);
}

void menu_close(void)
{
    if (!C.menu)
        return;
    lv_obj_delete_async(C.menu); // may be called from one of its own click handlers
    C.menu = NULL;
    C.menu_gid = 0;
    menu_output_layer = NULL;
}

bool menu_contains(int32_t gx, int32_t gy)
{
    if (!C.menu)
        return false;
    lv_area_t a;
    lv_obj_get_coords(C.menu, &a);
    for (int i = 0; i < C.noutputs; i++) {
        comp_output *o = &C.outputs[i];
        if (lv_display_get_layer_top(o->disp) != menu_output_layer)
            continue;
        int32_t lx = gx - o->info.x, ly = gy - o->info.y;
        return lx >= a.x1 && lx <= a.x2 && ly >= a.y1 && ly <= a.y2;
    }
    return false;
}
