// SPDX-License-Identifier: MIT
// Two-window libui demo, driven by test_lwp_session (and handy as a minimal libui example).
//   Window "Alpha" (400x300): blue background, a centred "Toggle" button; clicking it turns the
//     background orange.
//   Window "Beta" (360x240): green background, a text field at the top; typing an 'x' turns the
//     background magenta.
// Colors are fixed so the test compositor can check pixels. Exits 0 when both windows are closed.
#include <lumen/ui.h>
#include <stdio.h>
#include <string.h>

#define BLUE    0x2E6BE6
#define ORANGE  0xE6A12E
#define GREEN   0x30A050
#define MAGENTA 0xA03070

static void toggle_clicked(lv_event_t *e)
{
    lv_obj_t *root = lv_event_get_user_data(e);
    static bool on;
    on = !on;
    lv_obj_set_style_bg_color(root, lv_color_hex(on ? ORANGE : BLUE), 0);
}

static void text_changed(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_target(e);
    lv_obj_t *root = lv_event_get_user_data(e);
    const char *text = lv_textarea_get_text(ta);
    lv_obj_set_style_bg_color(root, lv_color_hex(strchr(text, 'x') ? MAGENTA : GREEN), 0);
}

static lv_obj_t *plain_root(ui_window *w, uint32_t color)
{
    lv_obj_t *root = ui_window_root(w);
    lv_obj_set_style_bg_color(root, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    return root;
}

int main(void)
{
    int rc = ui_init("lumen.test.LwpDemo");
    if (rc < 0) {
        fprintf(stderr, "lwp_demo_app: cannot connect to the compositor (%d)\n", rc);
        return 1;
    }
    ui_window *alpha = ui_window_create("Alpha", 400, 300, LWP_ROLE_NORMAL, NULL);
    lv_obj_t *aroot = plain_root(alpha, BLUE);
    lv_obj_t *btn = lv_button_create(aroot);
    lv_obj_set_size(btn, 140, 50);
    lv_obj_center(btn);
    lv_label_set_text(lv_label_create(btn), "Toggle");
    lv_obj_center(lv_obj_get_child(btn, 0));
    lv_obj_add_event_cb(btn, toggle_clicked, LV_EVENT_CLICKED, aroot);

    ui_window *beta = ui_window_create("Beta", 360, 240, LWP_ROLE_NORMAL, NULL);
    lv_obj_t *broot = plain_root(beta, GREEN);
    lv_obj_t *ta = lv_textarea_create(broot);
    lv_textarea_set_one_line(ta, true);
    lv_obj_set_width(ta, 300);
    lv_obj_align(ta, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_add_event_cb(ta, text_changed, LV_EVENT_VALUE_CHANGED, broot);
    lv_group_focus_obj(ta);
    lv_obj_add_state(ta, LV_STATE_FOCUSED);

    return ui_run();
}
