// SPDX-License-Identifier: MIT
// Lumen host preview (Phase 0): runs LVGL in an SDL window on the dev machine.
// This is a placeholder screen proving the toolchain. The real desktop (compositor, shell,
// apps) replaces it from Track S onward; the visual design comes from docs/design-system.md (S3).
//
// Usage: lumen-host [--size WxH] [--screenshot out.png] [--frames N]
//   --screenshot renders N frames (default 30), saves the screen to PNG and exits.
#define _DEFAULT_SOURCE // usleep
#include "lvgl.h"
#include <lumen/pngw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void build_preview(lv_obj_t *scr, int32_t w, int32_t h)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1020), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(0x1A2142), 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    // A sample window
    lv_obj_t *win = lv_obj_create(scr);
    lv_obj_set_size(win, w / 2, h / 2);
    lv_obj_align(win, LV_ALIGN_CENTER, 0, -h / 16);
    lv_obj_set_style_radius(win, 12, 0);
    lv_obj_set_style_border_width(win, 0, 0);
    lv_obj_set_style_shadow_width(win, 40, 0);
    lv_obj_set_style_shadow_opa(win, LV_OPA_40, 0);
    lv_obj_set_flex_flow(win, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(win, 24, 0);
    lv_obj_set_style_pad_row(win, 12, 0);

    lv_obj_t *title = lv_label_create(win);
    lv_label_set_text(title, "Lumen OS");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);

    lv_obj_t *sub = lv_label_create(win);
    lv_label_set_text(sub, "Host preview - Phase 0. The desktop arrives in Track S.");
    lv_obj_set_style_text_color(sub, lv_color_hex(0x5A6380), 0);

    lv_obj_t *sw_row = lv_obj_create(win);
    lv_obj_remove_style_all(sw_row);
    lv_obj_set_size(sw_row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(sw_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sw_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(sw_row, 12, 0);
    lv_obj_t *sw = lv_switch_create(sw_row);
    lv_obj_add_state(sw, LV_STATE_CHECKED);
    lv_label_set_text_fmt(lv_label_create(sw_row), "LVGL %d.%d.%d running", LVGL_VERSION_MAJOR,
                          LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);

    lv_obj_t *slider = lv_slider_create(win);
    lv_obj_set_width(slider, LV_PCT(90));
    lv_slider_set_value(slider, 60, LV_ANIM_OFF);

    lv_obj_t *btn = lv_button_create(win);
    lv_label_set_text(lv_label_create(btn), "Hello");

    // A placeholder floating panel at the bottom
    lv_obj_t *panel = lv_obj_create(scr);
    lv_obj_set_size(panel, w * 2 / 3, 56);
    lv_obj_align(panel, LV_ALIGN_BOTTOM_MID, 0, -12);
    lv_obj_set_style_radius(panel, 16, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x161C33), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_90, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *clock = lv_label_create(panel);
    lv_label_set_text(clock, "09:41");
    lv_obj_set_style_text_color(clock, lv_color_hex(0xE6E9F2), 0);
    lv_obj_align(clock, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_t *dot = lv_obj_create(panel);
    lv_obj_set_size(dot, 32, 32);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0xFFD27A), 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_align(dot, LV_ALIGN_LEFT_MID, 4, 0);
}

static int save_screenshot(const char *path)
{
    lv_draw_buf_t *snap = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_XRGB8888);
    if (!snap) {
        fprintf(stderr, "lumen-host: snapshot failed\n");
        return -1;
    }
    int rc = pngw_write_xrgb8888(path, (const uint32_t *)snap->data, snap->header.w, snap->header.h,
                                 snap->header.stride);
    lv_draw_buf_destroy(snap);
    if (rc == 0)
        printf("lumen-host: wrote %s\n", path);
    return rc;
}

int main(int argc, char **argv)
{
    int32_t w = 1280, h = 800;
    const char *shot = NULL;
    int frames = 30;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--size") && i + 1 < argc)
            sscanf(argv[++i], "%dx%d", &w, &h);
        else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc)
            shot = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
            frames = atoi(argv[++i]);
        else {
            fprintf(stderr, "usage: %s [--size WxH] [--screenshot out.png] [--frames N]\n", argv[0]);
            return 2;
        }
    }

    lv_init();
    lv_display_t *disp = lv_sdl_window_create(w, h);
    if (!disp) {
        fprintf(stderr, "lumen-host: could not create SDL window\n");
        return 1;
    }
    lv_sdl_window_set_title(disp, "Lumen OS (host preview)");
    lv_sdl_mouse_create();
    lv_sdl_keyboard_create();

    build_preview(lv_screen_active(), w, h);

    for (int frame = 0; !shot || frame < frames; frame++) {
        uint32_t wait = lv_timer_handler();
        usleep((wait > 33 ? 33 : wait) * 1000);
    }
    int rc = save_screenshot(shot);
    lv_deinit();
    return rc == 0 ? 0 : 1;
}
