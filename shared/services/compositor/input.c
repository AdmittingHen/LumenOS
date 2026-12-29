// SPDX-License-Identifier: MIT
// Input routing: hit testing, pointer focus with implicit grabs, interactive move (with edge snapping)
// and resize, the compositor's own widgets, and the keyboard path (modifiers, shortcuts, KEY events).
#include "comp.h"
#include <lumen/keymap.h>
#include <lumen/keys.h>

#include <stdlib.h>
#include <string.h>

/* LVGL polls input devices on a timer; force a read so short clicks on our widgets are not missed. */
static void lvgl_read_now(void)
{
    comp_output *o = output_at(C.px, C.py);
    if (o)
        lv_indev_read(o->indev);
}

static uint32_t button_bit(uint32_t button)
{
    return button == LWP_BTN_LEFT ? 1u : button == LWP_BTN_RIGHT ? 2u : button == LWP_BTN_MIDDLE ? 4u : 0u;
}

/* Frame rectangle (global) of a window: content plus title bar. */
static lv_area_t frame_rect(const comp_window *w)
{
    int32_t top = w->fullscreen ? 0 : TITLE_H;
    lv_area_t a = { w->x, w->y - top, w->x + (int32_t)w->w - 1, w->y + (int32_t)w->h - 1 };
    return a;
}

static bool lvgl_widget_at(comp_output *o, int32_t gx, int32_t gy)
{
    lv_point_t p = { gx - o->info.x, gy - o->info.y };
    lv_obj_t *hit = lv_indev_search_obj(lv_display_get_layer_top(o->disp), &p);
    if (!hit)
        hit = lv_indev_search_obj(o->screen, &p);
    return hit != NULL;
}

int hit_test(int32_t gx, int32_t gy, comp_window **win, uint32_t *edges)
{
    *win = NULL;
    *edges = 0;
    if (C.menu && menu_contains(gx, gy))
        return ZONE_MENU;
    comp_output *o = output_at(gx, gy);
    // keep-above windows first, then normal ones, each from the top of the stack down
    for (int pass = 0; pass < 2; pass++) {
        for (int i = C.nstack - 1; i >= 0; i--) {
            comp_window *w = C.stack[i];
            if (!window_visible(w) || w->keep_above != (pass == 0))
                continue;
            lv_area_t f = frame_rect(w);
            bool resizable = !w->fullscreen && w->tile != TILE_MAXIMIZED && w->role != LWP_ROLE_POPUP;
            int32_t out = resizable ? GRAB_OUT : 0;
            if (gx < f.x1 - out || gx > f.x2 + out || gy < f.y1 - out || gy > f.y2 + out)
                continue;
            *win = w;
            if (resizable) {
                uint32_t e = 0;
                if (gx < f.x1 + GRAB_IN)
                    e |= LWP_EDGE_LEFT;
                if (gx > f.x2 - GRAB_IN)
                    e |= LWP_EDGE_RIGHT;
                if (gy < f.y1 + GRAB_IN)
                    e |= LWP_EDGE_TOP;
                if (gy > f.y2 - GRAB_IN)
                    e |= LWP_EDGE_BOTTOM;
                if (e) {
                    *edges = e;
                    return ZONE_BORDER;
                }
            }
            if (gy >= w->y)
                return ZONE_CONTENT;
            if (o && lvgl_widget_at(o, gx, gy))
                return ZONE_WIDGET;
            return ZONE_TITLE;
        }
    }
    return ZONE_NONE;
}

static uint32_t edge_cursor(uint32_t e)
{
    switch (e) {
    case LWP_EDGE_TOP: return 6;
    case LWP_EDGE_BOTTOM: return 7;
    case LWP_EDGE_RIGHT: return 8;
    case LWP_EDGE_LEFT: return 9;
    case LWP_EDGE_TOP | LWP_EDGE_RIGHT: return 10;
    case LWP_EDGE_TOP | LWP_EDGE_LEFT: return 11;
    case LWP_EDGE_BOTTOM | LWP_EDGE_RIGHT: return 12;
    case LWP_EDGE_BOTTOM | LWP_EDGE_LEFT: return 13;
    }
    return 0;
}

static void send_pointer(comp_window *w, uint16_t op)
{
    int32_t lx = lwp_fixed_from_int(C.px - w->x), ly = lwp_fixed_from_int(C.py - w->y);
    lwp_msg m;
    int rc = op == LWP_POINTER_ENTER ? lwp_msg_build(&m, op, w->cid, lx, ly)
                                     : lwp_msg_build(&m, op, w->cid, comp_now_ms(), lx, ly);
    if (rc == 0)
        client_send(w->client, &m);
}

static void set_hovered(comp_window *w)
{
    if (C.hovered == w)
        return;
    if (C.hovered) {
        lwp_msg m;
        if (lwp_msg_build(&m, LWP_POINTER_LEAVE, C.hovered->cid) == 0)
            client_send(C.hovered->client, &m);
    }
    C.hovered = w;
    if (w)
        send_pointer(w, LWP_POINTER_ENTER);
}

void input_refresh_hover(void)
{
    if (C.grab != GRAB_NONE)
        return;
    comp_window *w;
    uint32_t edges;
    int zone = hit_test(C.px, C.py, &w, &edges);
    set_hovered(zone == ZONE_CONTENT ? w : NULL);
    if (zone == ZONE_CONTENT)
        cursor_set_shape(w->cursor_shape);
    else if (zone == ZONE_BORDER)
        cursor_set_shape(edge_cursor(edges));
    else
        cursor_set_shape(0);
}

void input_window_gone(comp_window *w)
{
    if (C.hovered == w)
        C.hovered = NULL;
    if (C.grab_win == w) {
        C.grab = GRAB_NONE;
        C.grab_win = NULL;
    }
    if (C.last_click_win == w)
        C.last_click_win = NULL;
}

/* ---------------- move / resize ---------------- */

static int snap_mode_at(comp_output *o, int32_t gx, int32_t gy)
{
    if (!o)
        return TILE_NONE;
    int32_t x0 = o->info.x, y0 = o->info.y;
    int32_t x1 = x0 + (int32_t)o->info.width - 1, y1 = y0 + (int32_t)o->info.height - 1;
    bool l = gx <= x0 + SNAP_EDGE, r = gx >= x1 - SNAP_EDGE, t = gy <= y0 + SNAP_EDGE, b = gy >= y1 - SNAP_EDGE;
    int32_t corner = (int32_t)o->info.height / 6;
    if (l && gy < y0 + corner)
        return TILE_TOP_LEFT;
    if (l && gy > y1 - corner)
        return TILE_BOTTOM_LEFT;
    if (r && gy < y0 + corner)
        return TILE_TOP_RIGHT;
    if (r && gy > y1 - corner)
        return TILE_BOTTOM_RIGHT;
    if (l)
        return TILE_LEFT;
    if (r)
        return TILE_RIGHT;
    if (t)
        return TILE_MAXIMIZED;
    (void)b;
    return TILE_NONE;
}

static void show_snap_preview(int mode)
{
    for (int i = 0; i < C.noutputs; i++)
        lv_obj_add_flag(C.outputs[i].snap_preview, LV_OBJ_FLAG_HIDDEN);
    C.snap_tile = mode;
    comp_output *o = output_at(C.px, C.py);
    if (mode == TILE_NONE || !o)
        return;
    lv_area_t a = wm_tile_rect(o, mode);
    lv_obj_set_pos(o->snap_preview, a.x1 - o->info.x + 6, a.y1 - o->info.y + 6);
    lv_obj_set_size(o->snap_preview, lv_area_get_width(&a) - 12, lv_area_get_height(&a) - 12);
    lv_obj_remove_flag(o->snap_preview, LV_OBJ_FLAG_HIDDEN);
}

static void start_move(comp_window *w)
{
    C.grab = GRAB_MOVE;
    C.grab_win = w;
    if (w->tile != TILE_NONE && w->has_restore) {
        // Dragging a tiled/maximized window restores it under the pointer, keeping the grab point
        // proportional along the title bar.
        float frac = w->w ? (float)(C.grab_px - w->x) / (float)w->w : 0.5f;
        w->tile = TILE_NONE;
        int32_t nx = C.px - (int32_t)(frac * (float)w->rw);
        int32_t ny = C.py + (w->y - C.grab_py);
        window_configure(w, nx, ny, w->rw, w->rh);
        window_update_decoration(w);
        C.grab_wx = nx;
        C.grab_wy = ny;
        C.grab_px = C.px;
        C.grab_py = C.py;
    }
    cursor_set_shape(5);
}

static void update_move(void)
{
    comp_window *w = C.grab_win;
    int32_t nx = C.grab_wx + (C.px - C.grab_px), ny = C.grab_wy + (C.py - C.grab_py);
    // keep the title bar on some output
    comp_output *o = output_at(C.px, C.py);
    if (o && ny - TITLE_H < o->info.y)
        ny = o->info.y + TITLE_H;
    if (w->npend == 0)
        window_move_to(w, nx, ny);
    else { // a resize is still in flight: move the pending geometry too
        w->want_x = nx;
        w->want_y = ny;
        for (int i = 0; i < w->npend; i++) {
            w->pend[i].x = nx;
            w->pend[i].y = ny;
        }
    }
    show_snap_preview(w->role == LWP_ROLE_POPUP ? TILE_NONE : snap_mode_at(o, C.px, C.py));
}

static void update_resize(void)
{
    comp_window *w = C.grab_win;
    int32_t dx = C.px - C.grab_px, dy = C.py - C.grab_py;
    int32_t x = C.grab_wx, y = C.grab_wy, width = (int32_t)C.grab_ww, height = (int32_t)C.grab_wh;
    if (C.grab_edges & LWP_EDGE_RIGHT)
        width += dx;
    if (C.grab_edges & LWP_EDGE_BOTTOM)
        height += dy;
    if (C.grab_edges & LWP_EDGE_LEFT) {
        width -= dx;
        x += dx;
    }
    if (C.grab_edges & LWP_EDGE_TOP) {
        height -= dy;
        y += dy;
    }
    int32_t minw = (int32_t)(w->min_w > MIN_W ? w->min_w : MIN_W), minh = (int32_t)(w->min_h > MIN_H ? w->min_h : MIN_H);
    if (width < minw) {
        if (C.grab_edges & LWP_EDGE_LEFT)
            x -= minw - width;
        width = minw;
    }
    if (height < minh) {
        if (C.grab_edges & LWP_EDGE_TOP)
            y -= minh - height;
        height = minh;
    }
    window_configure(w, x, y, (uint32_t)width, (uint32_t)height);
}

static void end_grab(void)
{
    comp_window *w = C.grab_win;
    int kind = C.grab;
    C.grab = GRAB_NONE;
    C.grab_win = NULL;
    if (kind == GRAB_MOVE && w) {
        int mode = C.snap_tile;
        show_snap_preview(TILE_NONE);
        if (mode != TILE_NONE)
            wm_tile(w, mode);
    } else if (kind == GRAB_RESIZE && w) {
        w->tile = TILE_NONE;
        window_send_states(w); // drop the RESIZING state
        window_update_decoration(w);
    }
    input_refresh_hover();
}

/* ---------------- pointer ---------------- */

void input_pointer_motion(int32_t gx, int32_t gy)
{
    // keep the pointer inside the union of the outputs
    if (!output_at(gx, gy)) {
        comp_output *best = output_at(C.px, C.py);
        if (!best)
            best = output_primary();
        int32_t x0 = best->info.x, y0 = best->info.y;
        int32_t x1 = x0 + (int32_t)best->info.width - 1, y1 = y0 + (int32_t)best->info.height - 1;
        gx = gx < x0 ? x0 : gx > x1 ? x1 : gx;
        gy = gy < y0 ? y0 : gy > y1 ? y1 : gy;
    }
    C.px = gx;
    C.py = gy;
    cursor_move(gx, gy);
    switch (C.grab) {
    case GRAB_PENDING_MOVE:
        if (abs(C.px - C.grab_px) > DRAG_THRESHOLD || abs(C.py - C.grab_py) > DRAG_THRESHOLD) {
            start_move(C.grab_win);
            update_move();
        }
        return;
    case GRAB_MOVE:
        update_move();
        return;
    case GRAB_RESIZE:
        update_resize();
        return;
    case GRAB_CLIENT:
        send_pointer(C.grab_win, LWP_POINTER_MOTION);
        return;
    case GRAB_LVGL:
        return;
    }
    input_refresh_hover();
    if (C.hovered)
        send_pointer(C.hovered, LWP_POINTER_MOTION);
}

static void send_button(comp_window *w, uint32_t button, bool pressed)
{
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_POINTER_BUTTON, w->cid, comp_now_ms(), button, pressed ? 1u : 0u) == 0)
        client_send(w->client, &m);
}

void input_pointer_button(uint32_t button, bool pressed)
{
    uint32_t bit = button_bit(button);
    if (pressed)
        C.buttons |= bit;
    else
        C.buttons &= ~bit;

    if (!pressed) {
        if (C.grab == GRAB_CLIENT && C.grab_win) {
            send_button(C.grab_win, button, false);
            if (C.buttons == 0) {
                C.grab = GRAB_NONE;
                C.grab_win = NULL;
                input_refresh_hover();
            }
        } else if (C.grab == GRAB_LVGL) {
            C.lvgl_pressed = false;
            C.grab = GRAB_NONE;
            lvgl_read_now();
        } else if (C.grab == GRAB_PENDING_MOVE) {
            C.grab = GRAB_NONE;
            C.grab_win = NULL;
        } else if ((C.grab == GRAB_MOVE || C.grab == GRAB_RESIZE) && button == C.grab_button) {
            end_grab();
        }
        return;
    }

    if (C.grab == GRAB_CLIENT && C.grab_win) { // second button during a client grab
        send_button(C.grab_win, button, true);
        return;
    }
    if (C.grab != GRAB_NONE)
        return;

    comp_window *w;
    uint32_t edges;
    int zone = hit_test(C.px, C.py, &w, &edges);
    if (C.menu && zone != ZONE_MENU) {
        menu_close();
        return; // the click that dismisses a menu does nothing else
    }
    if (zone == ZONE_MENU) {
        C.grab = GRAB_LVGL;
        C.lvgl_pressed = true;
        lvgl_read_now();
        return;
    }
    if (!w) {
        return; // desktop click: the shell (S4) handles it
    }
    if (w->minimized == false)
        wm_focus(w);
    C.grab_button = button;
    C.grab_px = C.px;
    C.grab_py = C.py;
    C.grab_wx = w->x;
    C.grab_wy = w->y;
    C.grab_ww = w->w;
    C.grab_wh = w->h;

    // Alt+drag moves, Alt+right-drag resizes from the nearest corner (KWin defaults).
    if ((C.mods & LWP_MOD_ALT) && (button == LWP_BTN_LEFT || button == LWP_BTN_RIGHT) && zone != ZONE_WIDGET) {
        C.grab_win = w;
        if (button == LWP_BTN_LEFT) {
            start_move(w);
        } else if (w->tile != TILE_MAXIMIZED && !w->fullscreen) {
            C.grab = GRAB_RESIZE;
            C.grab_edges = (C.px < w->x + (int32_t)w->w / 2 ? LWP_EDGE_LEFT : LWP_EDGE_RIGHT) |
                           (C.py < w->y + (int32_t)w->h / 2 ? LWP_EDGE_TOP : LWP_EDGE_BOTTOM);
            cursor_set_shape(edge_cursor(C.grab_edges));
        }
        return;
    }
    switch (zone) {
    case ZONE_CONTENT:
        C.grab = GRAB_CLIENT;
        C.grab_win = w;
        set_hovered(w);
        send_pointer(w, LWP_POINTER_MOTION);
        send_button(w, button, true);
        break;
    case ZONE_WIDGET:
        C.grab = GRAB_LVGL;
        C.lvgl_pressed = button == LWP_BTN_LEFT;
        lvgl_read_now();
        break;
    case ZONE_BORDER:
        if (button == LWP_BTN_LEFT) {
            C.grab = GRAB_RESIZE;
            C.grab_win = w;
            C.grab_edges = edges;
            window_send_states(w);
        }
        break;
    case ZONE_TITLE:
        if (button == LWP_BTN_LEFT) {
            uint32_t now = comp_now_ms();
            if (C.last_click_win == w && now - C.last_click_ms < DOUBLE_CLICK_MS) {
                C.last_click_win = NULL;
                wm_maximize(w, w->tile != TILE_MAXIMIZED);
                return;
            }
            C.last_click_win = w;
            C.last_click_ms = now;
            C.grab = GRAB_PENDING_MOVE;
            C.grab_win = w;
        } else if (button == LWP_BTN_RIGHT) {
            menu_open(w, C.px, C.py);
        } else if (button == LWP_BTN_MIDDLE) {
            wm_lower(w);
        }
        break;
    }
}

void input_pointer_axis(int32_t dx, int32_t dy, uint32_t source)
{
    comp_window *w = C.grab == GRAB_CLIENT ? C.grab_win : C.hovered;
    if (!w)
        return;
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_POINTER_AXIS, w->cid, comp_now_ms(), dx, dy, source) == 0)
        client_send(w->client, &m);
}

/* ---------------- keyboard ---------------- */

void input_key(uint32_t keycode, bool pressed, bool repeat)
{
    if (keycode >= 256)
        return;
    uint32_t mod = keymap_modifier(keycode);
    if (mod && keymap_is_lock(keycode)) {
        if (pressed && !repeat)
            C.locks ^= mod;
    } else if (mod) {
        if (pressed)
            C.mods |= mod;
        else
            C.mods &= ~mod;
    }
    uint32_t mods = C.mods | C.locks;
    if (!pressed && (keycode == 56 || keycode == 100) && C.alt_tab_active)
        wm_alt_tab_finish();
    if (!pressed && C.consumed[keycode]) {
        C.consumed[keycode] = 0;
        return; // the release of a compositor shortcut never reaches the app
    }
    uint32_t keysym = keymap_keysym(keycode, mods);
    if (pressed && C.menu && keysym == LK_ESCAPE) {
        menu_close();
        C.consumed[keycode] = 1;
        return;
    }
    if (pressed && !mod && wm_shortcut(keysym, mods, pressed)) {
        C.consumed[keycode] = 1;
        return;
    }
    comp_window *f = C.focused;
    if (!f)
        return;
    char text[8] = "";
    if (pressed)
        keymap_text(keycode, mods, text, sizeof(text));
    lwp_msg m;
    uint32_t state = !pressed ? LWP_KEY_RELEASED : repeat ? LWP_KEY_REPEAT : LWP_KEY_PRESSED;
    if (lwp_msg_build(&m, LWP_KEY, f->cid, comp_now_ms(), keycode, keysym, mods, state, text) == 0)
        client_send(f->client, &m);
}
