// SPDX-License-Identifier: MIT
// Window management policy: focus and stacking, placement, maximize/tile/minimize/fullscreen, virtual
// desktops, keyboard shortcuts (Plasma's defaults, PLAN.md §7.0.2) and Alt+Tab cycling.
#include "comp.h"
#include <lumen/keys.h>

#include <stdlib.h>
#include <string.h>

/* ---------------- stacking ---------------- */

void wm_stack_add(comp_window *w)
{
    if (C.nstack == C.stack_cap) {
        int ncap = C.stack_cap ? C.stack_cap * 2 : 16;
        comp_window **n = realloc(C.stack, (size_t)ncap * sizeof(*n));
        if (!n)
            return;
        C.stack = n;
        C.stack_cap = ncap;
    }
    C.stack[C.nstack++] = w;
}

void wm_stack_remove(comp_window *w)
{
    for (int i = 0; i < C.nstack; i++) {
        if (C.stack[i] == w) {
            memmove(&C.stack[i], &C.stack[i + 1], sizeof(*C.stack) * (size_t)(C.nstack - i - 1));
            C.nstack--;
            return;
        }
    }
}

/* Keep the LVGL order of every layer the same as C.stack (bottom -> top). */
static void sync_scene_order(void)
{
    for (int i = 0; i < C.nstack; i++)
        lv_obj_move_foreground(C.stack[i]->frame);
}

void wm_raise(comp_window *w)
{
    wm_stack_remove(w);
    wm_stack_add(w);
    // Transient children (dialogs) stay above their parent: move each one after it, once.
    int n = C.nstack, moved = 0;
    for (int i = 0; i < n - 1 - moved;) {
        comp_window *c = C.stack[i];
        if (c->parent == w) {
            wm_stack_remove(c);
            wm_stack_add(c);
            moved++;
        } else {
            i++;
        }
    }
    sync_scene_order();
}

void wm_lower(comp_window *w)
{
    wm_stack_remove(w);
    wm_stack_add(w); // guarantees capacity; w is now last
    memmove(&C.stack[1], &C.stack[0], sizeof(*C.stack) * (size_t)(C.nstack - 1));
    C.stack[0] = w;
    sync_scene_order();
    if (C.focused == w)
        wm_focus_next_available();
}

/* ---------------- focus ---------------- */

void wm_focus(comp_window *w)
{
    if (w && !window_visible(w))
        return;
    comp_window *old = C.focused;
    if (w)
        wm_raise(w);
    if (old == w)
        return;
    C.focused = w;
    lwp_msg m;
    if (old) {
        if (lwp_msg_build(&m, LWP_FOCUS, old->cid, 0u) == 0)
            client_send(old->client, &m);
        window_send_states(old);
        window_update_decoration(old);
    }
    if (w) {
        w->mru = ++C.mru_counter;
        if (lwp_msg_build(&m, LWP_FOCUS, w->cid, 1u) == 0)
            client_send(w->client, &m);
        window_send_states(w);
        window_update_decoration(w);
    }
}

void wm_focus_next_available(void)
{
    if (C.focused && window_visible(C.focused))
        return;
    comp_window *best = NULL;
    for (comp_window *w = C.windows; w; w = w->next)
        if (w != C.focused && window_visible(w) && (!best || w->mru > best->mru))
            best = w;
    if (C.focused && !window_visible(C.focused)) {
        comp_window *old = C.focused;
        C.focused = NULL;
        lwp_msg m;
        if (lwp_msg_build(&m, LWP_FOCUS, old->cid, 0u) == 0)
            client_send(old->client, &m);
        window_send_states(old);
        window_update_decoration(old);
    }
    if (best)
        wm_focus(best);
}

void wm_window_gone(comp_window *w)
{
    if (C.focused == w)
        C.focused = NULL;
    if (C.grab_win == w) {
        C.grab = GRAB_NONE;
        C.grab_win = NULL;
    }
    if (C.menu && C.menu_gid == w->gid)
        menu_close();
}

/* ---------------- geometry helpers ---------------- */

lv_area_t wm_tile_rect(comp_output *o, int mode)
{
    lv_area_t a = output_work_area(o);
    int32_t w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    int32_t mx = a.x1 + w / 2, my = a.y1 + h / 2;
    switch (mode) {
    case TILE_LEFT: a.x2 = mx - 1; break;
    case TILE_RIGHT: a.x1 = mx; break;
    case TILE_TOP: a.y2 = my - 1; break;
    case TILE_BOTTOM: a.y1 = my; break;
    case TILE_TOP_LEFT: a.x2 = mx - 1; a.y2 = my - 1; break;
    case TILE_TOP_RIGHT: a.x1 = mx; a.y2 = my - 1; break;
    case TILE_BOTTOM_LEFT: a.x2 = mx - 1; a.y1 = my; break;
    case TILE_BOTTOM_RIGHT: a.x1 = mx; a.y1 = my; break;
    default: break;
    }
    return a;
}

static void save_restore(comp_window *w)
{
    if (w->tile != TILE_NONE || w->fullscreen)
        return; // keep the geometry from before the first tile
    w->rx = w->x;
    w->ry = w->y;
    w->rw = w->w ? w->w : w->want_w;
    w->rh = w->h ? w->h : w->want_h;
    w->has_restore = true;
}

static void configure_to_rect(comp_window *w, lv_area_t a)
{
    // a is the frame rect; the content sits below the title bar.
    window_configure(w, a.x1, a.y1 + TITLE_H, (uint32_t)lv_area_get_width(&a),
                     (uint32_t)(lv_area_get_height(&a) - TITLE_H));
}

void wm_place_new(comp_window *w, uint32_t width, uint32_t height)
{
    comp_output *o = w->output;
    lv_area_t wa = output_work_area(o);
    uint32_t aw = (uint32_t)lv_area_get_width(&wa), ah = (uint32_t)lv_area_get_height(&wa) - TITLE_H;
    if (width > aw)
        width = aw;
    if (height > ah)
        height = ah;
    int32_t x, y;
    if (w->parent && w->parent->mapped) { // dialogs: centred on their parent
        x = w->parent->x + ((int32_t)w->parent->w - (int32_t)width) / 2;
        y = w->parent->y + ((int32_t)w->parent->h - (int32_t)height) / 2;
    } else { // centred, cascading by 32 px for each window already on this output
        int n = 0;
        for (comp_window *o2 = C.windows; o2; o2 = o2->next)
            if (o2 != w && o2->output == o && window_visible(o2) && !o2->parent)
                n++;
        x = wa.x1 + ((int32_t)aw - (int32_t)width) / 2 + (n % 8) * 32;
        y = wa.y1 + TITLE_H + ((int32_t)ah - (int32_t)height) / 2 + (n % 8) * 32;
    }
    // keep the title bar reachable
    if (x + (int32_t)width > wa.x2 + 1)
        x = wa.x2 + 1 - (int32_t)width;
    if (y + (int32_t)height > wa.y2 + 1)
        y = wa.y2 + 1 - (int32_t)height;
    if (x < wa.x1)
        x = wa.x1;
    if (y < wa.y1 + TITLE_H)
        y = wa.y1 + TITLE_H;
    window_configure(w, x, y, width, height);
}

void wm_restore(comp_window *w)
{
    if (w->tile == TILE_NONE)
        return;
    w->tile = TILE_NONE;
    if (w->has_restore)
        window_configure(w, w->rx, w->ry, w->rw, w->rh);
    else
        window_send_states(w);
    window_update_decoration(w);
}

void wm_maximize(comp_window *w, bool on)
{
    if (w->role == LWP_ROLE_POPUP)
        return;
    if (!on) {
        wm_restore(w);
        return;
    }
    if (w->fullscreen)
        return;
    save_restore(w);
    w->tile = TILE_MAXIMIZED;
    configure_to_rect(w, wm_tile_rect(w->output, TILE_MAXIMIZED));
    window_update_decoration(w);
}

void wm_tile(comp_window *w, int mode)
{
    if (mode == TILE_NONE) {
        wm_restore(w);
        return;
    }
    if (mode == TILE_MAXIMIZED) {
        wm_maximize(w, true);
        return;
    }
    if (w->fullscreen || w->role == LWP_ROLE_POPUP)
        return;
    save_restore(w);
    w->tile = mode;
    configure_to_rect(w, wm_tile_rect(w->output, mode));
    window_update_decoration(w);
}

void wm_minimize(comp_window *w)
{
    if (w->minimized)
        return;
    w->minimized = true;
    window_apply_visibility(w);
    window_send_states(w);
    if (C.focused == w)
        wm_focus_next_available();
    input_refresh_hover();
}

void wm_unminimize(comp_window *w)
{
    if (!w->minimized)
        return;
    w->minimized = false;
    if (w->desktop >= 0)
        w->desktop = C.desktop;
    window_apply_visibility(w);
    window_send_states(w);
}

void wm_close(comp_window *w)
{
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_CLOSE_REQUEST, w->cid) == 0)
        client_send(w->client, &m);
}

void wm_set_fullscreen(comp_window *w, bool on)
{
    if (w->fullscreen == on || w->role == LWP_ROLE_POPUP)
        return;
    if (on) {
        save_restore(w);
        w->fullscreen = true;
        lv_area_t a = { w->output->info.x, w->output->info.y, w->output->info.x + (int32_t)w->output->info.width - 1,
                        w->output->info.y + (int32_t)w->output->info.height - 1 };
        window_configure(w, a.x1, a.y1, (uint32_t)lv_area_get_width(&a), (uint32_t)lv_area_get_height(&a));
    } else {
        w->fullscreen = false;
        if (w->tile != TILE_NONE)
            configure_to_rect(w, wm_tile_rect(w->output, w->tile));
        else if (w->has_restore)
            window_configure(w, w->rx, w->ry, w->rw, w->rh);
    }
    window_update_decoration(w);
    window_place_frame(w);
}

void wm_set_keep_above(comp_window *w, bool on)
{
    w->keep_above = on;
    lv_obj_set_parent(w->frame, on ? w->output->above_layer : w->output->win_layer);
    window_place_frame(w);
}

/* ---------------- desktops ---------------- */

void wm_switch_desktop(int d)
{
    if (d < 0 || d >= C.ndesktops || d == C.desktop)
        return;
    C.desktop = d;
    for (comp_window *w = C.windows; w; w = w->next)
        window_apply_visibility(w);
    // Focus the most recently used window on the new desktop.
    comp_window *best = NULL;
    for (comp_window *w = C.windows; w; w = w->next)
        if (window_visible(w) && (!best || w->mru > best->mru))
            best = w;
    if (best)
        wm_focus(best);
    else
        wm_focus_next_available();
    input_refresh_hover();
}

void wm_send_to_desktop(comp_window *w, int d)
{
    if (d < -1 || d >= C.ndesktops)
        return;
    w->desktop = d;
    window_apply_visibility(w);
    if (!window_visible(w) && C.focused == w)
        wm_focus_next_available();
    input_refresh_hover();
}

/* ---------------- Alt+Tab ---------------- */

static int cmp_mru(const void *a, const void *b)
{
    const comp_window *x = *(comp_window *const *)a, *y = *(comp_window *const *)b;
    return x->mru < y->mru ? 1 : x->mru > y->mru ? -1 : 0;
}

static int switch_candidates(comp_window **out, int max)
{
    int n = 0;
    for (comp_window *w = C.windows; w && n < max; w = w->next)
        if (w->mapped && (w->desktop < 0 || w->desktop == C.desktop) && w->role != LWP_ROLE_POPUP)
            out[n++] = w;
    qsort(out, (size_t)n, sizeof(*out), cmp_mru);
    return n;
}

void wm_alt_tab_step(int dir)
{
    comp_window *list[64];
    int n = switch_candidates(list, 64);
    if (n < 2)
        return;
    if (!C.alt_tab_active) {
        C.alt_tab_active = true;
        C.alt_tab_index = 0;
    }
    C.alt_tab_index = ((C.alt_tab_index + dir) % n + n) % n;
    comp_window *w = list[C.alt_tab_index];
    // Preview: raise without changing the focus order yet (the visual switcher arrives in S2b).
    if (w->minimized) {
        w->minimized = false;
        window_apply_visibility(w);
    }
    wm_raise(w);
}

void wm_alt_tab_finish(void)
{
    if (!C.alt_tab_active)
        return;
    C.alt_tab_active = false;
    comp_window *list[64];
    int n = switch_candidates(list, 64);
    if (C.alt_tab_index < n) {
        comp_window *w = list[C.alt_tab_index];
        wm_unminimize(w);
        wm_focus(w);
    }
}

/* ---------------- shortcuts ---------------- */

static int tile_combine(int current, uint32_t key)
{
    switch (key) {
    case LK_LEFT:
        return current == TILE_TOP ? TILE_TOP_LEFT : current == TILE_BOTTOM ? TILE_BOTTOM_LEFT :
               current == TILE_RIGHT ? TILE_NONE : current == TILE_TOP_RIGHT ? TILE_TOP :
               current == TILE_BOTTOM_RIGHT ? TILE_BOTTOM : TILE_LEFT;
    case LK_RIGHT:
        return current == TILE_TOP ? TILE_TOP_RIGHT : current == TILE_BOTTOM ? TILE_BOTTOM_RIGHT :
               current == TILE_LEFT ? TILE_NONE : current == TILE_TOP_LEFT ? TILE_TOP :
               current == TILE_BOTTOM_LEFT ? TILE_BOTTOM : TILE_RIGHT;
    case LK_UP:
        return current == TILE_LEFT ? TILE_TOP_LEFT : current == TILE_RIGHT ? TILE_TOP_RIGHT :
               current == TILE_BOTTOM_LEFT ? TILE_LEFT : current == TILE_BOTTOM_RIGHT ? TILE_RIGHT :
               current == TILE_BOTTOM ? TILE_NONE : TILE_MAXIMIZED;
    case LK_DOWN:
        return current == TILE_LEFT ? TILE_BOTTOM_LEFT : current == TILE_RIGHT ? TILE_BOTTOM_RIGHT :
               current == TILE_TOP_LEFT ? TILE_LEFT : current == TILE_TOP_RIGHT ? TILE_RIGHT :
               current == TILE_MAXIMIZED || current == TILE_TOP ? TILE_NONE : -1; // -1: minimize
    }
    return current;
}

bool wm_shortcut(uint32_t keysym, uint32_t mods, bool pressed)
{
    if (!pressed)
        return false;
    uint32_t m = mods & (LWP_MOD_SHIFT | LWP_MOD_CTRL | LWP_MOD_ALT | LWP_MOD_SUPER);
    comp_window *f = C.focused;

    if ((m == LWP_MOD_ALT || m == (LWP_MOD_ALT | LWP_MOD_SHIFT)) && keysym == LK_TAB) {
        wm_alt_tab_step(m & LWP_MOD_SHIFT ? -1 : 1);
        return true;
    }
    if (m == LWP_MOD_ALT && keysym == LK_F4) {
        if (f)
            wm_close(f);
        return true;
    }
    if (m == LWP_MOD_ALT && keysym == LK_F3) {
        if (f)
            menu_open(f, f->x + 8, f->y - TITLE_H + 8);
        return true;
    }
    if (m == LWP_MOD_ALT && keysym == LK_F10) { // legacy KWin maximize toggle
        if (f)
            wm_maximize(f, f->tile != TILE_MAXIMIZED);
        return true;
    }
    if (m == LWP_MOD_SUPER && (keysym == LK_LEFT || keysym == LK_RIGHT || keysym == LK_UP || keysym == LK_DOWN)) {
        if (f) {
            int next = tile_combine(f->tile, keysym);
            if (next < 0)
                wm_minimize(f);
            else
                wm_tile(f, next);
        }
        return true;
    }
    if (m == LWP_MOD_CTRL && keysym >= LK_F1 && keysym < LK_F1 + (uint32_t)C.ndesktops) {
        wm_switch_desktop((int)(keysym - LK_F1));
        return true;
    }
    if (m == (LWP_MOD_CTRL | LWP_MOD_SUPER) && (keysym == LK_LEFT || keysym == LK_RIGHT)) {
        int d = C.desktop + (keysym == LK_RIGHT ? 1 : -1);
        wm_switch_desktop((d + C.ndesktops) % C.ndesktops);
        return true;
    }
    if (m == (LWP_MOD_CTRL | LWP_MOD_SUPER | LWP_MOD_SHIFT) && (keysym == LK_LEFT || keysym == LK_RIGHT)) {
        if (f) {
            int d = (C.desktop + (keysym == LK_RIGHT ? 1 : -1) + C.ndesktops) % C.ndesktops;
            wm_send_to_desktop(f, d);
            wm_switch_desktop(d);
            wm_focus(f);
        }
        return true;
    }
    return false;
}
