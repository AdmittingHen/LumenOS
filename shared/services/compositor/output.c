// SPDX-License-Identifier: MIT
// Outputs: one lv_display per PAL output, rendering straight into its framebuffer.
#include "comp.h"

#include <string.h>

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)px_map;
    comp_output *o = lv_display_get_user_data(disp);
    if (o->ndamage < 64)
        o->damage[o->ndamage++] = (pal_rect){ area->x1, area->y1, lv_area_get_width(area), lv_area_get_height(area) };
    else
        o->damage_full = true;
    if (lv_display_flush_is_last(disp)) {
        if (o->damage_full) {
            pal_rect full = { 0, 0, (int32_t)o->info.width, (int32_t)o->info.height };
            pal_present(o->info.id, &full, 1);
        } else {
            pal_present(o->info.id, o->damage, o->ndamage);
        }
        o->ndamage = 0;
        o->damage_full = false;
    }
    lv_display_flush_ready(disp);
}

static lv_obj_t *plain_layer(lv_obj_t *parent)
{
    lv_obj_t *l = lv_obj_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_size(l, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

static void indev_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    comp_output *o = lv_indev_get_user_data(indev);
    data->point.x = C.px - o->info.x;
    data->point.y = C.py - o->info.y;
    bool here = output_at(C.px, C.py) == o;
    data->state = (C.lvgl_pressed && here) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

int outputs_init(void)
{
    pal_output infos[PAL_MAX_OUTPUTS];
    C.noutputs = pal_outputs(infos, PAL_MAX_OUTPUTS);
    if (C.noutputs <= 0)
        return -1;
    for (int i = 0; i < C.noutputs; i++) {
        comp_output *o = &C.outputs[i];
        memset(o, 0, sizeof(*o));
        o->info = infos[i];
        o->fb = pal_framebuffer(o->info.id, &o->stride);
        o->disp = lv_display_create((int32_t)o->info.width, (int32_t)o->info.height);
        lv_display_set_user_data(o->disp, o);
        lv_display_set_color_format(o->disp, LV_COLOR_FORMAT_XRGB8888);
        lv_display_set_buffers_with_stride(o->disp, o->fb, NULL, o->stride * o->info.height, o->stride,
                                           LV_DISPLAY_RENDER_MODE_DIRECT);
        lv_display_set_flush_cb(o->disp, flush_cb);

        o->screen = lv_display_get_screen_active(o->disp);
        lv_obj_remove_flag(o->screen, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        o->win_layer = plain_layer(o->screen);
        o->above_layer = plain_layer(o->screen);
        lv_obj_remove_flag(lv_display_get_layer_top(o->disp), LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(lv_display_get_layer_sys(o->disp), LV_OBJ_FLAG_CLICKABLE);

        o->snap_preview = lv_obj_create(lv_display_get_layer_top(o->disp));
        lv_obj_remove_flag(o->snap_preview, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_opa(o->snap_preview, LV_OPA_20, 0);
        lv_obj_set_style_border_width(o->snap_preview, 2, 0);
        lv_obj_set_style_radius(o->snap_preview, LD_RADIUS_WINDOW, 0);
        lv_obj_add_flag(o->snap_preview, LV_OBJ_FLAG_HIDDEN);
        output_style(o);

        o->indev = lv_indev_create();
        lv_indev_set_type(o->indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(o->indev, indev_read);
        lv_indev_set_display(o->indev, o->disp);
        lv_indev_set_user_data(o->indev, o);
    }
    return C.noutputs;
}

/* Theme-dependent output styling. The wallpaper is a placeholder gradient until the shell's wallpaper
 * system (S4) arrives. */
void output_style(comp_output *o)
{
    const lumen_palette *p = lumen_theme_palette();
    static const uint32_t wall[LUMEN_THEME_COUNT][2] = {
        [LUMEN_THEME_WARM] = { LD_PAPER_200, LD_PAPER_400 },
        [LUMEN_THEME_LIGHT] = { 0xE6E9F0, 0xC3C8D6 },
        [LUMEN_THEME_DARK] = { 0x1A1F3D, LD_INK_950 },
    };
    lumen_theme_id t = lumen_theme_appearance().theme;
    lv_obj_set_style_bg_color(o->screen, lumen_c(wall[t][0]), 0);
    lv_obj_set_style_bg_grad_color(o->screen, lumen_c(wall[t][1]), 0);
    lv_obj_set_style_bg_grad_dir(o->screen, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(o->screen, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o->snap_preview, lumen_c(p->accent), 0);
    lv_obj_set_style_border_color(o->snap_preview, lumen_c(p->accent), 0);
}

void comp_theme_changed(void *unused)
{
    (void)unused;
    menu_close();
    for (int i = 0; i < C.noutputs; i++)
        output_style(&C.outputs[i]);
    for (comp_window *w = C.windows; w; w = w->next)
        window_update_decoration(w);
}

comp_output *output_at(int32_t gx, int32_t gy)
{
    for (int i = 0; i < C.noutputs; i++) {
        comp_output *o = &C.outputs[i];
        if (gx >= o->info.x && gy >= o->info.y && gx < o->info.x + (int32_t)o->info.width &&
            gy < o->info.y + (int32_t)o->info.height)
            return o;
    }
    return NULL;
}

comp_output *output_primary(void)
{
    for (int i = 0; i < C.noutputs; i++)
        if (C.outputs[i].info.primary)
            return &C.outputs[i];
    return &C.outputs[0];
}

lv_area_t output_work_area(const comp_output *o)
{
    // No panels yet (S4): the whole output is usable.
    lv_area_t a = { o->info.x, o->info.y, o->info.x + (int32_t)o->info.width - 1, o->info.y + (int32_t)o->info.height - 1 };
    return a;
}
