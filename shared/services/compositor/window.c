// SPDX-License-Identifier: MIT
// Windows: scene objects (frame, title bar, buttons, content image), commits, configure/ack.
#include "comp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Decorations follow docs/design-system.md: the title bar is part of the window (same colour as its
 * background), the active window carries the wick (a short accent bar at the top centre) and a deeper shadow,
 * and the buttons are monochrome glyphs in rounded-square hit targets. */
#define BTN_SIZE 28
#define BTN_GAP  4

static void button_event(lv_event_t *e);

#define BTN_CLOSE 1
#define BTN_MAX   2
#define BTN_MIN   3

comp_window *window_by_gid(uint32_t gid)
{
    for (comp_window *w = C.windows; w; w = w->next)
        if (w->gid == gid)
            return w;
    return NULL;
}

comp_window *window_by_cid(comp_client *c, uint32_t cid)
{
    for (comp_window *w = C.windows; w; w = w->next)
        if (w->client == c && w->cid == cid)
            return w;
    return NULL;
}

bool window_visible(const comp_window *w)
{
    return w->mapped && !w->minimized && (w->desktop < 0 || w->desktop == C.desktop);
}

void window_apply_visibility(comp_window *w)
{
    if (window_visible(w))
        lv_obj_remove_flag(w->frame, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(w->frame, LV_OBJ_FLAG_HIDDEN);
}

/* Glyph colour lives on the button (the label inherits it) so hover/pressed states can change it. */
static void style_button(lv_obj_t *b, bool close, bool active)
{
    const lumen_palette *p = lumen_theme_palette();
    lv_obj_set_style_text_color(b, lumen_c(active ? p->text2 : p->text3), 0);
    lv_obj_set_style_bg_color(b, lumen_c(close ? p->danger : p->hover), LV_STATE_HOVERED);
    lv_obj_set_style_bg_color(b, lumen_c(close ? lumen_mix(p->danger, p->dark ? 0xFFFFFF : 0, 16) : p->sunken),
                              LV_STATE_PRESSED);
    if (close) {
        lv_obj_set_style_text_color(b, lumen_c(p->on_danger), LV_STATE_HOVERED);
        lv_obj_set_style_text_color(b, lumen_c(p->on_danger), LV_STATE_PRESSED);
    }
}

static lv_obj_t *make_button(comp_window *w, const char *symbol, uint32_t action)
{
    lv_obj_t *b = lv_button_create(w->titlebar);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, BTN_SIZE, BTN_SIZE);
    lv_obj_set_style_radius(b, LD_RADIUS_SMALL, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_HOVERED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    style_button(b, action == BTN_CLOSE, false);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, symbol);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(l);
    if (action == BTN_MAX) { // a square glyph (smaller while maximized), drawn instead of a font symbol
        lv_obj_t *sq = lv_obj_create(b);
        lv_obj_remove_style_all(sq);
        lv_obj_remove_flag(sq, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(sq, 10, 10);
        lv_obj_set_style_border_width(sq, 2, 0);
        lv_obj_set_style_radius(sq, 2, 0);
        lv_obj_center(sq);
    }
    lv_obj_set_user_data(b, (void *)(uintptr_t)(((uint64_t)w->gid << 8) | action));
    lv_obj_add_event_cb(b, button_event, LV_EVENT_CLICKED, NULL);
    return b;
}

static void button_event(lv_event_t *e)
{
    uintptr_t ud = (uintptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    comp_window *w = window_by_gid((uint32_t)(ud >> 8));
    if (!w)
        return;
    switch (ud & 0xFF) {
    case BTN_CLOSE: wm_close(w); break;
    case BTN_MAX: wm_maximize(w, w->tile != TILE_MAXIMIZED); break;
    case BTN_MIN: wm_minimize(w); break;
    }
}

static lv_draw_buf_t *new_surface(uint32_t width, uint32_t height)
{
    lv_draw_buf_t *s = lv_draw_buf_create(width, height, LV_COLOR_FORMAT_ARGB8888, 0);
    if (s)
        memset(s->data, 0, (size_t)s->header.stride * height);
    return s;
}

static void free_surface(lv_draw_buf_t *s)
{
    if (!s)
        return;
    lv_image_cache_drop(s);
    lv_draw_buf_destroy(s);
}

void window_place_frame(comp_window *w)
{
    comp_output *o = w->output;
    bool deco = !w->fullscreen;
    int32_t top = deco ? TITLE_H : 0;
    lv_obj_set_pos(w->frame, w->x - o->info.x, w->y - top - o->info.y);
    lv_obj_set_size(w->frame, (int32_t)w->w, (int32_t)w->h + top);
    lv_obj_set_pos(w->content, 0, top);
    lv_obj_set_size(w->content, (int32_t)w->w, (int32_t)w->h);
    if (deco) {
        lv_obj_remove_flag(w->titlebar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(w->titlebar, (int32_t)w->w);
        lv_obj_set_width(w->title_label, (int32_t)w->w > 140 ? (int32_t)w->w - 140 : 20);
        lv_obj_align(w->title_label, LV_ALIGN_CENTER, 0, 0);
        lv_obj_align(w->btn_close, LV_ALIGN_RIGHT_MID, -6, 0);
        lv_obj_align(w->btn_max, LV_ALIGN_RIGHT_MID, -6 - (BTN_SIZE + BTN_GAP), 0);
        lv_obj_align(w->btn_min, LV_ALIGN_RIGHT_MID, -6 - 2 * (BTN_SIZE + BTN_GAP), 0);
        lv_obj_align(w->wick, LV_ALIGN_TOP_MID, 0, 0);
    } else {
        lv_obj_add_flag(w->titlebar, LV_OBJ_FLAG_HIDDEN);
    }
}

void window_update_decoration(comp_window *w)
{
    bool active = C.focused == w;
    bool deco = !w->fullscreen;
    bool tiled = w->tile != TILE_NONE;
    const lumen_palette *p = lumen_theme_palette();
    lv_obj_set_style_bg_color(w->frame, lumen_c(p->bg), 0);
    lv_obj_set_style_border_color(w->frame, lumen_c(active ? lumen_mix(p->border, p->text3, 25) : p->border), 0);
    lv_obj_set_style_border_width(w->frame, deco ? 1 : 0, 0);
    lv_obj_set_style_radius(w->frame, deco && !tiled ? FRAME_RADIUS : 0, 0);
    if (deco)
        lumen_style_elevation(w->frame, active ? 3 : 2, 0);
    else
        lv_obj_set_style_shadow_width(w->frame, 0, 0);
    lv_obj_set_style_bg_color(w->wick, lumen_c(p->accent), 0);
    if (active && deco)
        lv_obj_remove_flag(w->wick, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(w->wick, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(w->title_label, lumen_c(active ? p->text : p->text3), 0);
    lv_obj_set_style_text_font(w->title_label, lumen_fonts_get()->body_strong, 0);
    char text[300];
    snprintf(text, sizeof(text), "%s%s", w->title[0] ? w->title : (w->client->app_id[0] ? w->client->app_id : "Window"),
             w->client->unresponsive ? " (Not Responding)" : "");
    lv_label_set_text(w->title_label, text);
    lv_obj_set_style_image_opa(w->content, w->client->unresponsive ? LV_OPA_50 : LV_OPA_COVER, 0);
    lv_obj_t *sq = lv_obj_get_child(w->btn_max, 1);
    int32_t side = w->tile == TILE_MAXIMIZED ? 8 : 10;
    lv_obj_set_size(sq, side, side);
    lv_obj_center(sq);
    lv_obj_set_style_border_color(sq, lumen_c(active ? p->text2 : p->text3), 0);
    for (lv_obj_t *b = w->btn_min; b; b = b == w->btn_min ? w->btn_max : b == w->btn_max ? w->btn_close : NULL)
        style_button(b, b == w->btn_close, active);
}

void window_set_output(comp_window *w, comp_output *o)
{
    if (!o || w->output == o)
        return;
    w->output = o;
    lv_obj_set_parent(w->frame, w->keep_above ? o->above_layer : o->win_layer);
    window_place_frame(w);
}

comp_window *window_create(comp_client *c, const lwp_msg *m)
{
    comp_window *w = calloc(1, sizeof(*w));
    if (!w)
        return NULL;
    w->gid = ++C.next_gid;
    w->client = c;
    w->cid = m->num[0];
    w->role = m->num[3] >= LWP_ROLE_NORMAL && m->num[3] <= LWP_ROLE_POPUP ? m->num[3] : LWP_ROLE_NORMAL;
    w->parent = m->num[4] ? window_by_cid(c, m->num[4]) : NULL;
    w->desktop = C.desktop;
    snprintf(w->title, sizeof(w->title), "%s", m->str ? m->str : "");
    w->output = output_at(C.px, C.py);
    if (!w->output)
        w->output = output_primary();

    w->frame = lv_obj_create(w->output->win_layer);
    lv_obj_remove_flag(w->frame, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(w->frame, 0, 0);
    lv_obj_set_style_clip_corner(w->frame, true, 0);
    lv_obj_add_flag(w->frame, LV_OBJ_FLAG_HIDDEN); // shown on the first commit
    w->titlebar = lv_obj_create(w->frame);
    lv_obj_remove_style_all(w->titlebar);
    lv_obj_set_height(w->titlebar, TITLE_H);
    lv_obj_remove_flag(w->titlebar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    w->title_label = lv_label_create(w->titlebar);
    lv_label_set_long_mode(w->title_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(w->title_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_remove_flag(w->title_label, LV_OBJ_FLAG_CLICKABLE);
    w->wick = lv_obj_create(w->titlebar);
    lv_obj_remove_style_all(w->wick);
    lv_obj_remove_flag(w->wick, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(w->wick, LD_WICK_W, LD_WICK_H);
    lv_obj_set_style_bg_opa(w->wick, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(w->wick, 2, 0);
    w->btn_min = make_button(w, LV_SYMBOL_MINUS, BTN_MIN);
    w->btn_max = make_button(w, "", BTN_MAX);
    w->btn_close = make_button(w, LV_SYMBOL_CLOSE, BTN_CLOSE);
    w->content = lv_image_create(w->frame);
    lv_obj_remove_flag(w->content, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_inner_align(w->content, LV_IMAGE_ALIGN_TOP_LEFT);

    w->next = C.windows;
    C.windows = w;
    wm_stack_add(w);
    c->nwindows++;
    wm_place_new(w, m->num[1], m->num[2]);
    window_update_decoration(w);
    return w;
}

void window_destroy(comp_window *w)
{
    input_window_gone(w);
    wm_window_gone(w);
    wm_stack_remove(w);
    for (comp_window **pp = &C.windows; *pp; pp = &(*pp)->next) {
        if (*pp == w) {
            *pp = w->next;
            break;
        }
    }
    for (comp_window *o = C.windows; o; o = o->next)
        if (o->parent == w)
            o->parent = NULL;
    w->client->nwindows--;
    lv_obj_delete(w->frame);
    free_surface(w->surface);
    free(w);
    wm_focus_next_available();
    input_refresh_hover();
}

void window_set_title(comp_window *w, const char *title)
{
    snprintf(w->title, sizeof(w->title), "%s", title ? title : "");
    window_update_decoration(w);
}

void window_move_to(comp_window *w, int32_t x, int32_t y)
{
    w->x = w->want_x = x;
    w->y = w->want_y = y;
    comp_output *o = output_at(x + (int32_t)w->w / 2, y + (int32_t)w->h / 2);
    if (o && o != w->output)
        window_set_output(w, o);
    else
        window_place_frame(w);
}

static uint32_t current_states(const comp_window *w)
{
    static const uint32_t tile_bits[] = {
        [TILE_NONE] = 0,
        [TILE_LEFT] = LWP_STATE_TILED_LEFT | LWP_STATE_TILED_TOP | LWP_STATE_TILED_BOTTOM,
        [TILE_RIGHT] = LWP_STATE_TILED_RIGHT | LWP_STATE_TILED_TOP | LWP_STATE_TILED_BOTTOM,
        [TILE_TOP] = LWP_STATE_TILED_TOP | LWP_STATE_TILED_LEFT | LWP_STATE_TILED_RIGHT,
        [TILE_BOTTOM] = LWP_STATE_TILED_BOTTOM | LWP_STATE_TILED_LEFT | LWP_STATE_TILED_RIGHT,
        [TILE_TOP_LEFT] = LWP_STATE_TILED_TOP | LWP_STATE_TILED_LEFT,
        [TILE_TOP_RIGHT] = LWP_STATE_TILED_TOP | LWP_STATE_TILED_RIGHT,
        [TILE_BOTTOM_LEFT] = LWP_STATE_TILED_BOTTOM | LWP_STATE_TILED_LEFT,
        [TILE_BOTTOM_RIGHT] = LWP_STATE_TILED_BOTTOM | LWP_STATE_TILED_RIGHT,
        [TILE_MAXIMIZED] = LWP_STATE_MAXIMIZED,
    };
    uint32_t s = tile_bits[w->tile];
    if (C.focused == w)
        s |= LWP_STATE_ACTIVATED;
    if (w->fullscreen)
        s |= LWP_STATE_FULLSCREEN;
    if (C.grab == GRAB_RESIZE && C.grab_win == w)
        s |= LWP_STATE_RESIZING;
    if (w->minimized)
        s |= LWP_STATE_MINIMIZED;
    return s;
}

static void send_configure(comp_window *w)
{
    uint32_t serial = ++C.next_serial;
    if (w->npend == MAX_PENDING_CFG) { // client is not acking: forget the oldest
        memmove(w->pend, w->pend + 1, sizeof(pending_cfg) * (MAX_PENDING_CFG - 1));
        w->npend--;
    }
    w->pend[w->npend++] = (pending_cfg){ serial, w->want_w, w->want_h, w->want_x, w->want_y };
    w->states = current_states(w);
    w->cfg_dirty = false;
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_CONFIGURE, w->cid, serial, w->want_w, w->want_h, w->states, w->output->info.scale_x1000) == 0)
        client_send(w->client, &m);
}

void window_configure(comp_window *w, int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    if (width < MIN_W)
        width = MIN_W;
    if (height < MIN_H)
        height = MIN_H;
    if (w->min_w && width < w->min_w)
        width = w->min_w;
    if (w->min_h && height < w->min_h)
        height = w->min_h;
    if (w->max_w && width > w->max_w)
        width = w->max_w;
    if (w->max_h && height > w->max_h)
        height = w->max_h;
    if (width > LWP_MAX_DIM)
        width = LWP_MAX_DIM;
    if (height > LWP_MAX_DIM)
        height = LWP_MAX_DIM;
    w->want_x = x;
    w->want_y = y;
    w->want_w = width;
    w->want_h = height;
    // While resizing interactively, keep at most one configure in flight.
    if (C.grab == GRAB_RESIZE && C.grab_win == w && w->npend > 0) {
        w->cfg_dirty = true;
        return;
    }
    // Same size: the position can change right away.
    if (width == w->w && height == w->h && w->mapped) {
        w->x = x;
        w->y = y;
        window_place_frame(w);
    }
    send_configure(w);
}

void window_send_states(comp_window *w)
{
    if (current_states(w) != w->states)
        window_configure(w, w->want_x, w->want_y, w->want_w, w->want_h);
}

bool window_settled(const comp_window *w)
{
    return w->npend == 0 && (!w->has_ack || (w->ack_w == w->w && w->ack_h == w->h && w->surface));
}

static void apply_geometry(comp_window *w, int32_t x, int32_t y)
{
    w->x = x;
    w->y = y;
    comp_output *o = output_at(w->x + (int32_t)w->w / 2, w->y + (int32_t)w->h / 2);
    if (o && o != w->output)
        window_set_output(w, o);
    else
        window_place_frame(w);
}

void window_ack(comp_window *w, uint32_t serial)
{
    int i = 0;
    while (i < w->npend && w->pend[i].serial != serial)
        i++;
    if (i == w->npend)
        return; // stale or unknown: ignore
    pending_cfg p = w->pend[i];
    memmove(w->pend, w->pend + i + 1, sizeof(pending_cfg) * (size_t)(w->npend - i - 1));
    w->npend -= i + 1;
    w->has_ack = true;
    w->ack_x = p.x;
    w->ack_y = p.y;
    w->ack_w = p.w;
    w->ack_h = p.h;
    // Same size: nothing to wait for, the position applies now. A new size applies with the first
    // commit at that size, so the old content stays on screen until the new frame is ready.
    if (w->surface && p.w == w->w && p.h == w->h)
        apply_geometry(w, p.x, p.y);
    if (w->cfg_dirty && w->npend == 0)
        send_configure(w);
}

void window_commit(comp_window *w, comp_buffer *b, const lwp_rect *rects, uint32_t nrects)
{
    if (w->has_ack && b->w == w->ack_w && b->h == w->ack_h && (!w->surface || b->w != w->w || b->h != w->h)) {
        // First frame at the newly acknowledged size: switch the surface and geometry together.
        lv_draw_buf_t *s = new_surface(b->w, b->h);
        if (!s)
            return;
        lv_draw_buf_t *old = w->surface;
        w->surface = s;
        lv_image_set_src(w->content, s);
        free_surface(old);
        w->w = b->w;
        w->h = b->h;
        apply_geometry(w, w->ack_x, w->ack_y);
        lv_obj_update_layout(w->frame);
        nrects = 0; // copy the whole buffer into the new surface
    }
    if (!w->surface || b->w != w->w || b->h != w->h)
        return; // a frame drawn for a size that is no longer current (docs/lwp.md §4)
    uint32_t dst_stride = w->surface->header.stride;
    lwp_rect full = { 0, 0, (int32_t)b->w, (int32_t)b->h };
    if (nrects == 0) {
        rects = &full;
        nrects = 1;
    }
    lv_area_t abs;
    lv_obj_get_coords(w->content, &abs);
    bool many = nrects > 16;
    for (uint32_t i = 0; i < nrects; i++) {
        int32_t x0 = rects[i].x < 0 ? 0 : rects[i].x, y0 = rects[i].y < 0 ? 0 : rects[i].y;
        int64_t x1 = (int64_t)rects[i].x + rects[i].w, y1 = (int64_t)rects[i].y + rects[i].h;
        if (x1 > (int64_t)b->w)
            x1 = b->w;
        if (y1 > (int64_t)b->h)
            y1 = b->h;
        if (x1 <= x0 || y1 <= y0)
            continue;
        for (int32_t y = y0; y < (int32_t)y1; y++)
            memcpy(w->surface->data + (size_t)y * dst_stride + (size_t)x0 * 4, b->map + (size_t)y * b->stride + (size_t)x0 * 4,
                   (size_t)(x1 - x0) * 4);
        if (!many && w->mapped) {
            lv_area_t a = { abs.x1 + x0, abs.y1 + y0, abs.x1 + (int32_t)x1 - 1, abs.y1 + (int32_t)y1 - 1 };
            lv_obj_invalidate_area(w->content, &a);
        }
    }
    lv_image_cache_drop(w->surface);
    if (many || !w->mapped)
        lv_obj_invalidate(w->content);
    if (!w->mapped) {
        w->mapped = true;
        window_apply_visibility(w);
        window_place_frame(w);
        wm_focus(w);
        input_refresh_hover();
    }
}
