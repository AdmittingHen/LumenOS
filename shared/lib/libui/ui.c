// SPDX-License-Identifier: MIT
// libui: LVGL windows over LWP. See lumen/ui.h.
//
// Rendering: each window is an lv_display in DIRECT mode over two shared-memory buffers. When LVGL
// flushes the last area of a frame we COMMIT that buffer with the damage rectangles. LVGL then swaps to
// the other buffer; we hold back lv_display_flush_ready() until the compositor has released that buffer,
// so LVGL never draws into memory the compositor may still be reading (LVGL waits through our flush-wait
// callback, which keeps reading the socket).
//
// Re-entrancy: messages can be read inside LVGL's rendering (from the flush-wait callback). Handlers only
// record state there; anything that touches LVGL objects (resize, destroy) is applied in ui_iterate().
#define _GNU_SOURCE
#include <lumen/ui.h>
#include <lumen/keys.h>
#include <lumen/theme.h>

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAX_DAMAGE 64
#define KEY_QUEUE 64
#define PTR_QUEUE 64
#define RELEASE_WAIT_MS 2000

typedef struct ui_buffer {
    uint32_t id;
    int fd;
    uint8_t *map;
    size_t size;
    uint32_t w, h, stride;
    bool busy;               /* committed, not yet released by the compositor */
} ui_buffer;

typedef struct key_event {
    uint32_t key;
    bool pressed;
} key_event;

typedef struct ptr_event {
    int32_t x, y;
    bool pressed;
} ptr_event;

struct ui_window {
    struct ui_window *next;
    uint32_t id;
    lv_display_t *disp;
    lv_indev_t *pointer, *keypad;
    lv_group_t *group;
    ui_buffer buf[2];
    bool configured, destroy_pending, close_requested;
    bool flush_waiting;              /* holding flush_ready until the next buffer is released */
    int waiting_for;                 /* index of the buffer LVGL will draw into next */
    uint32_t pending_serial;         /* CONFIGURE to apply (0 = none) */
    uint32_t pending_w, pending_h;
    uint32_t states;
    lwp_rect damage[MAX_DAMAGE];
    uint32_t ndamage;
    bool damage_overflow;
    /* input */
    ptr_event ptrq[PTR_QUEUE];
    int ptr_head, ptr_count;
    int32_t ptr_x, ptr_y;
    bool ptr_pressed;
    key_event keyq[KEY_QUEUE];
    int key_head, key_count;
    uint32_t last_key;
    ui_close_cb on_close;
    void *on_close_ud;
    ui_resize_cb on_resize;
    void *on_resize_ud;
};

static struct {
    lwp_conn *conn;
    ui_window *windows;
    uint32_t next_window_id, next_buffer_id;
    uint32_t scale_x1000;
    bool quitting, quit_on_last, in_render, initialized;
    int exit_code;
} app = { .quit_on_last = true, .scale_x1000 = 1000 };

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000);
}

static ui_window *find_window(uint32_t id)
{
    for (ui_window *w = app.windows; w; w = w->next)
        if (w->id == id)
            return w;
    return NULL;
}

static void send_msg(lwp_msg *m)
{
    if (app.conn && lwp_conn_send(app.conn, m) < 0 && !app.quitting) {
        fprintf(stderr, "libui: lost the connection to the compositor\n");
        ui_quit(1);
    }
    lwp_msg_free(m);
}

/* ---------------- buffers ---------------- */

static void buffer_destroy(ui_buffer *b)
{
    if (b->map) {
        lwp_msg m;
        if (lwp_msg_build(&m, LWP_DESTROY_BUFFER, b->id) == 0)
            send_msg(&m);
        munmap(b->map, b->size);
    }
    if (b->fd >= 0)
        close(b->fd);
    memset(b, 0, sizeof(*b));
    b->fd = -1;
}

static int buffer_create(ui_buffer *b, uint32_t w, uint32_t h)
{
    memset(b, 0, sizeof(*b));
    b->fd = -1;
    b->w = w;
    b->h = h;
    b->stride = lv_draw_buf_width_to_stride(w, LV_COLOR_FORMAT_ARGB8888);
    b->size = (size_t)b->stride * h;
    b->fd = lwp_shm_create(b->size);
    if (b->fd < 0)
        return b->fd;
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
    if (b->map == MAP_FAILED) {
        b->map = NULL;
        close(b->fd);
        b->fd = -1;
        return -ENOMEM;
    }
    b->id = ++app.next_buffer_id;
    lwp_msg m;
    int rc = lwp_msg_build(&m, LWP_CREATE_BUFFER, b->id, w, h, b->stride, LWP_FORMAT_ARGB8888, b->fd);
    if (rc == 0) {
        rc = lwp_conn_send(app.conn, &m); // sends a duplicate of the fd
        m.fd = -1;                        // we keep our own fd
        lwp_msg_free(&m);
    }
    return rc;
}

static int window_alloc_buffers(ui_window *w, uint32_t width, uint32_t height)
{
    for (int i = 0; i < 2; i++)
        buffer_destroy(&w->buf[i]);
    for (int i = 0; i < 2; i++) {
        int rc = buffer_create(&w->buf[i], width, height);
        if (rc < 0)
            return rc;
    }
    lv_display_set_buffers_with_stride(w->disp, w->buf[0].map, w->buf[1].map, (uint32_t)w->buf[0].size,
                                       w->buf[0].stride, LV_DISPLAY_RENDER_MODE_DIRECT);
    w->flush_waiting = false;
    return 0;
}

static int buffer_index(ui_window *w, const uint8_t *p)
{
    for (int i = 0; i < 2; i++)
        if (w->buf[i].map && p >= w->buf[i].map && p < w->buf[i].map + w->buf[i].size)
            return i;
    return -1;
}

/* ---------------- LVGL display callbacks ---------------- */

static void add_damage(ui_window *w, const lv_area_t *a)
{
    if (w->ndamage >= MAX_DAMAGE) {
        w->damage_overflow = true;
        return;
    }
    w->damage[w->ndamage++] = (lwp_rect){ a->x1, a->y1, lv_area_get_width(a), lv_area_get_height(a) };
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    ui_window *w = lv_display_get_user_data(disp);
    add_damage(w, area);
    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }
    int idx = buffer_index(w, px_map);
    if (!w->configured || idx < 0 || app.quitting) {
        // Not on screen yet: nothing to commit. A full redraw follows the first CONFIGURE.
        w->ndamage = 0;
        w->damage_overflow = false;
        lv_display_flush_ready(disp);
        return;
    }
    lwp_msg m;
    if (w->damage_overflow) {
        lwp_rect full = { 0, 0, (int32_t)w->buf[idx].w, (int32_t)w->buf[idx].h };
        lwp_msg_build(&m, LWP_COMMIT, w->id, w->buf[idx].id, &full, 1u);
    } else {
        lwp_msg_build(&m, LWP_COMMIT, w->id, w->buf[idx].id, w->damage, w->ndamage);
    }
    send_msg(&m);
    w->buf[idx].busy = true;
    w->ndamage = 0;
    w->damage_overflow = false;
    // LVGL draws the next frame into the other buffer: wait for it to come back first.
    int other = 1 - idx;
    if (w->buf[other].busy) {
        w->flush_waiting = true;
        w->waiting_for = other;
    } else {
        lv_display_flush_ready(disp);
    }
}

static void process_messages(bool blocking_ms_allowed, int timeout_ms);

static void flush_wait_cb(lv_display_t *disp)
{
    ui_window *w = lv_display_get_user_data(disp);
    uint32_t start = now_ms();
    while (w->flush_waiting && !app.quitting) {
        process_messages(true, 20);
        if (now_ms() - start > RELEASE_WAIT_MS) {
            // The compositor did not give the buffer back: draw anyway rather than freeze.
            fprintf(stderr, "libui: window %u: buffer %u not released in time\n", w->id, w->buf[w->waiting_for].id);
            w->buf[w->waiting_for].busy = false;
            w->flush_waiting = false;
            lv_display_flush_ready(disp);
        }
    }
    if (w->flush_waiting) { // quitting: unblock LVGL
        w->flush_waiting = false;
        lv_display_flush_ready(disp);
    }
}

/* ---------------- input ---------------- */

static void pointer_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    ui_window *w = lv_indev_get_user_data(indev);
    if (w->ptr_count) {
        ptr_event e = w->ptrq[w->ptr_head];
        w->ptr_head = (w->ptr_head + 1) % PTR_QUEUE;
        w->ptr_count--;
        data->point.x = e.x;
        data->point.y = e.y;
        data->state = e.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        data->continue_reading = w->ptr_count > 0;
        return;
    }
    data->point.x = w->ptr_x;
    data->point.y = w->ptr_y;
    data->state = w->ptr_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void push_pointer(ui_window *w)
{
    if (w->ptr_count == PTR_QUEUE) { // drop the oldest motion rather than lose a button change
        w->ptr_head = (w->ptr_head + 1) % PTR_QUEUE;
        w->ptr_count--;
    }
    w->ptrq[(w->ptr_head + w->ptr_count) % PTR_QUEUE] = (ptr_event){ w->ptr_x, w->ptr_y, w->ptr_pressed };
    w->ptr_count++;
}

static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    ui_window *w = lv_indev_get_user_data(indev);
    if (w->key_count) {
        key_event e = w->keyq[w->key_head];
        w->key_head = (w->key_head + 1) % KEY_QUEUE;
        w->key_count--;
        data->key = e.key;
        data->state = e.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        w->last_key = e.key;
        data->continue_reading = w->key_count > 0;
        return;
    }
    data->key = w->last_key;
    data->state = LV_INDEV_STATE_RELEASED;
}

static uint32_t utf8_first(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!p || !*p)
        return 0;
    if (p[0] < 0x80)
        return p[0];
    if ((p[0] & 0xE0) == 0xC0)
        return (uint32_t)(p[0] & 0x1F) << 6 | (p[1] & 0x3F);
    if ((p[0] & 0xF0) == 0xE0)
        return (uint32_t)(p[0] & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3F);
    return (uint32_t)(p[0] & 0x07) << 18 | (uint32_t)(p[1] & 0x3F) << 12 | (uint32_t)(p[2] & 0x3F) << 6 | (p[3] & 0x3F);
}

static uint32_t lv_key_for(uint32_t keysym, uint32_t mods, const char *text)
{
    switch (keysym) {
    case LK_UP: return LV_KEY_UP;
    case LK_DOWN: return LV_KEY_DOWN;
    case LK_LEFT: return LV_KEY_LEFT;
    case LK_RIGHT: return LV_KEY_RIGHT;
    case LK_ESCAPE: return LV_KEY_ESC;
    case LK_DELETE: return LV_KEY_DEL;
    case LK_BACKSPACE: return LV_KEY_BACKSPACE;
    case LK_RETURN:
    case LK_KP_ENTER: return LV_KEY_ENTER;
    case LK_TAB: return (mods & LWP_MOD_SHIFT) ? LV_KEY_PREV : LV_KEY_NEXT;
    case LK_HOME: return LV_KEY_HOME;
    case LK_END: return LV_KEY_END;
    default: break;
    }
    if (mods & (LWP_MOD_CTRL | LWP_MOD_SUPER))
        return 0; // shortcuts are handled by the app, not typed into widgets
    uint32_t cp = utf8_first(text);
    if (cp >= 0x20 && cp != 0x7F)
        return cp;
    if (keysym >= 0x20 && keysym < 0x110000)
        return keysym;
    return 0;
}

static void push_key(ui_window *w, uint32_t key, bool pressed)
{
    if (!key || w->key_count == KEY_QUEUE)
        return;
    w->keyq[(w->key_head + w->key_count) % KEY_QUEUE] = (key_event){ key, pressed };
    w->key_count++;
}

static void scroll_under_pointer(ui_window *w, int32_t dx_px, int32_t dy_px)
{
    if (app.in_render)
        return; // rare: wheel events read during rendering are dropped rather than touch LVGL
    lv_point_t p = { w->ptr_x, w->ptr_y };
    lv_obj_t *obj = lv_indev_search_obj(lv_display_get_screen_active(w->disp), &p);
    while (obj && !(lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE) &&
                    (lv_obj_get_scroll_top(obj) > 0 || lv_obj_get_scroll_bottom(obj) > 0 ||
                     lv_obj_get_scroll_left(obj) > 0 || lv_obj_get_scroll_right(obj) > 0)))
        obj = lv_obj_get_parent(obj);
    if (obj)
        lv_obj_scroll_by(obj, -dx_px, -dy_px, LV_ANIM_OFF);
}

/* ---------------- protocol ---------------- */

static void handle(lwp_msg *m)
{
    ui_window *w = NULL;
    switch (m->op) {
    case LWP_WELCOME:
        app.scale_x1000 = m->num[1] ? m->num[1] : 1000;
        break;
    case LWP_CONFIGURE:
        if ((w = find_window(m->num[0]))) {
            w->pending_serial = m->num[1] ? m->num[1] : 1;
            w->pending_w = m->num[2];
            w->pending_h = m->num[3];
            w->states = m->num[4];
            if (m->num[5])
                app.scale_x1000 = m->num[5];
        }
        break;
    case LWP_CLOSE_REQUEST:
        if ((w = find_window(m->num[0])))
            w->close_requested = true;
        break;
    case LWP_BUFFER_RELEASE:
        for (w = app.windows; w; w = w->next) {
            for (int i = 0; i < 2; i++) {
                if (w->buf[i].id != m->num[0])
                    continue;
                w->buf[i].busy = false;
                if (w->flush_waiting && w->waiting_for == i) {
                    w->flush_waiting = false;
                    lv_display_flush_ready(w->disp);
                }
            }
        }
        break;
    case LWP_POINTER_ENTER:
    case LWP_POINTER_MOTION:
        if ((w = find_window(m->num[0]))) {
            int base = m->op == LWP_POINTER_ENTER ? 1 : 2;
            w->ptr_x = lwp_fixed_to_int((int32_t)m->num[base]);
            w->ptr_y = lwp_fixed_to_int((int32_t)m->num[base + 1]);
            push_pointer(w);
        }
        break;
    case LWP_POINTER_LEAVE:
        if ((w = find_window(m->num[0])) && w->ptr_pressed) {
            w->ptr_pressed = false;
            push_pointer(w);
        }
        break;
    case LWP_POINTER_BUTTON:
        if ((w = find_window(m->num[0])) && m->num[2] == LWP_BTN_LEFT) {
            w->ptr_pressed = m->num[3] != 0;
            push_pointer(w);
        }
        break;
    case LWP_POINTER_AXIS:
        if ((w = find_window(m->num[0]))) {
            int32_t dx = lwp_fixed_to_int((int32_t)m->num[2]), dy = lwp_fixed_to_int((int32_t)m->num[3]);
            if (m->num[4] == LWP_AXIS_WHEEL) { // 10 units per notch -> 40 px
                dx *= 4;
                dy *= 4;
            }
            scroll_under_pointer(w, dx, dy);
        }
        break;
    case LWP_KEY:
        if ((w = find_window(m->num[0]))) {
            uint32_t key = lv_key_for(m->num[3], m->num[4], m->str);
            if (m->num[5] == LWP_KEY_REPEAT) {
                push_key(w, key, false);
                push_key(w, key, true);
            } else {
                push_key(w, key, m->num[5] == LWP_KEY_PRESSED);
            }
        }
        break;
    case LWP_FOCUS:
        if ((w = find_window(m->num[0])) && !m->num[1] && w->ptr_pressed) {
            w->ptr_pressed = false;
            push_pointer(w);
        }
        break;
    case LWP_PING: {
        lwp_msg pong;
        if (lwp_msg_build(&pong, LWP_PONG, m->num[0]) == 0)
            send_msg(&pong);
        break;
    }
    case LWP_ERROR:
        fprintf(stderr, "libui: compositor error %u: %s\n", m->num[0], m->str ? m->str : "");
        ui_quit(1);
        break;
    default:
        break; // FRAME_DONE, TOUCH: not used yet
    }
}

static void process_messages(bool wait, int timeout_ms)
{
    if (!app.conn)
        return;
    lwp_conn_flush(app.conn);
    if (wait) {
        struct pollfd pfd = { lwp_conn_fd(app.conn), POLLIN | (lwp_conn_wants_write(app.conn) ? POLLOUT : 0), 0 };
        if (poll(&pfd, 1, timeout_ms) <= 0)
            return;
    }
    for (;;) {
        int rc = lwp_conn_read(app.conn);
        lwp_msg m;
        int t;
        while ((t = lwp_conn_next(app.conn, &m)) == 1) {
            handle(&m);
            lwp_msg_free(&m);
        }
        if (t < 0 || rc == -ECONNRESET || rc == -EPROTO) {
            if (!app.quitting)
                fprintf(stderr, "libui: compositor connection %s\n", t < 0 || rc == -EPROTO ? "sent bad data" : "closed");
            ui_quit(1);
            return;
        }
        if (rc == -EAGAIN || rc < 0)
            return;
    }
}

/* ---------------- windows ---------------- */

ui_window *ui_window_create(const char *title, int32_t width, int32_t height, uint32_t role, ui_window *parent)
{
    if (!app.initialized || width <= 0 || height <= 0 || width > (int32_t)LWP_MAX_DIM || height > (int32_t)LWP_MAX_DIM)
        return NULL;
    ui_window *w = calloc(1, sizeof(*w));
    if (!w)
        return NULL;
    w->id = ++app.next_window_id;
    w->buf[0].fd = w->buf[1].fd = -1;
    w->disp = lv_display_create(width, height);
    if (!w->disp) {
        free(w);
        return NULL;
    }
    lv_display_set_user_data(w->disp, w);
    lv_display_set_color_format(w->disp, LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_flush_cb(w->disp, flush_cb);
    lv_display_set_flush_wait_cb(w->disp, flush_wait_cb);
    lumen_theme_apply(w->disp);

    lwp_msg m;
    lwp_msg_build(&m, LWP_CREATE_WINDOW, w->id, (uint32_t)width, (uint32_t)height, role ? role : LWP_ROLE_NORMAL,
                  parent ? parent->id : 0u, (int32_t)0, (int32_t)0, title ? title : "");
    send_msg(&m);
    if (window_alloc_buffers(w, (uint32_t)width, (uint32_t)height) < 0) {
        lv_display_delete(w->disp);
        free(w);
        return NULL;
    }
    w->group = lv_group_create();
    w->pointer = lv_indev_create();
    lv_indev_set_type(w->pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(w->pointer, pointer_read);
    lv_indev_set_display(w->pointer, w->disp);
    lv_indev_set_user_data(w->pointer, w);
    w->keypad = lv_indev_create();
    lv_indev_set_type(w->keypad, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(w->keypad, keypad_read);
    lv_indev_set_display(w->keypad, w->disp);
    lv_indev_set_user_data(w->keypad, w);
    lv_indev_set_group(w->keypad, w->group);

    w->next = app.windows;
    app.windows = w;
    ui_window_make_current(w);
    return w;
}

static void window_free(ui_window *w)
{
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_DESTROY_WINDOW, w->id) == 0)
        send_msg(&m);
    lv_indev_delete(w->pointer);
    lv_indev_delete(w->keypad);
    if (lv_group_get_default() == w->group)
        lv_group_set_default(NULL);
    lv_group_delete(w->group);
    lv_display_delete(w->disp);
    for (int i = 0; i < 2; i++)
        buffer_destroy(&w->buf[i]);
    for (ui_window **pp = &app.windows; *pp; pp = &(*pp)->next) {
        if (*pp == w) {
            *pp = w->next;
            break;
        }
    }
    free(w);
}

void ui_window_destroy(ui_window *w)
{
    if (w)
        w->destroy_pending = true; // applied at a safe point in ui_iterate
}

lv_obj_t *ui_window_root(ui_window *w) { return lv_display_get_screen_active(w->disp); }
lv_display_t *ui_window_display(ui_window *w) { return w->disp; }
lv_group_t *ui_window_group(ui_window *w) { return w->group; }
uint32_t ui_window_id(const ui_window *w) { return w->id; }
uint32_t ui_window_states(const ui_window *w) { return w->states; }
bool ui_window_configured(const ui_window *w) { return w->configured; }

void ui_window_make_current(ui_window *w)
{
    lv_display_set_default(w->disp);
    lv_group_set_default(w->group);
}

void ui_window_set_title(ui_window *w, const char *title)
{
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_SET_TITLE, w->id, title ? title : "") == 0)
        send_msg(&m);
}

void ui_window_set_size_limits(ui_window *w, uint32_t min_w, uint32_t min_h, uint32_t max_w, uint32_t max_h)
{
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_SET_SIZE_LIMITS, w->id, min_w, min_h, max_w, max_h) == 0)
        send_msg(&m);
}

void ui_window_request(ui_window *w, uint32_t action, uint32_t arg)
{
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_REQUEST, w->id, action, arg) == 0)
        send_msg(&m);
}

void ui_window_set_cursor(ui_window *w, uint32_t shape)
{
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_SET_CURSOR, w->id, shape) == 0)
        send_msg(&m);
}

void ui_window_on_close(ui_window *w, ui_close_cb cb, void *ud)
{
    w->on_close = cb;
    w->on_close_ud = ud;
}

void ui_window_on_resize(ui_window *w, ui_resize_cb cb, void *ud)
{
    w->on_resize = cb;
    w->on_resize_ud = ud;
}

static void apply_pending(void)
{
    for (ui_window *w = app.windows, *next; w; w = next) {
        next = w->next;
        if (w->close_requested) {
            w->close_requested = false;
            if (!w->on_close || w->on_close(w, w->on_close_ud))
                w->destroy_pending = true;
        }
        if (w->destroy_pending) {
            window_free(w);
            continue;
        }
        if (!w->pending_serial)
            continue;
        uint32_t serial = w->pending_serial;
        w->pending_serial = 0;
        uint32_t nw = w->pending_w ? w->pending_w : w->buf[0].w;
        uint32_t nh = w->pending_h ? w->pending_h : w->buf[0].h;
        bool resized = nw != w->buf[0].w || nh != w->buf[0].h;
        if (resized && nw <= LWP_MAX_DIM && nh <= LWP_MAX_DIM) {
            lv_display_set_resolution(w->disp, (int32_t)nw, (int32_t)nh);
            if (window_alloc_buffers(w, nw, nh) < 0) {
                fprintf(stderr, "libui: cannot allocate %ux%u buffers\n", nw, nh);
                ui_quit(1);
                return;
            }
        }
        lwp_msg m;
        if (lwp_msg_build(&m, LWP_ACK_CONFIGURE, w->id, serial) == 0)
            send_msg(&m);
        bool first = !w->configured;
        w->configured = true;
        if (first || resized)
            lv_obj_invalidate(lv_display_get_screen_active(w->disp));
        if (resized && w->on_resize)
            w->on_resize(w, (int32_t)nw, (int32_t)nh, w->on_resize_ud);
    }
    if (app.quit_on_last && !app.windows && app.next_window_id)
        ui_quit(0);
}

/* ---------------- app ---------------- */

static uint32_t tick_cb(void) { return now_ms(); }

int ui_init(const char *app_id)
{
    if (app.initialized)
        return -EALREADY;
    app.conn = lwp_connect(NULL);
    if (!app.conn)
        return -errno;
    lv_init();
    lv_tick_set_cb(tick_cb);
    lumen_theme_init(NULL);
    app.initialized = true;
    lwp_msg m;
    lwp_msg_build(&m, LWP_HELLO, (uint32_t)LWP_VERSION, app_id ? app_id : "");
    send_msg(&m);
    // Wait briefly for WELCOME so the scale is known before the first window is laid out.
    uint32_t start = now_ms();
    while (app.scale_x1000 == 1000 && now_ms() - start < 200 && !app.quitting)
        process_messages(true, 20);
    return app.quitting ? -ECONNRESET : 0;
}

void ui_shutdown(void)
{
    if (!app.initialized)
        return;
    app.quitting = true;
    while (app.windows)
        window_free(app.windows);
    lv_deinit();
    if (app.conn) {
        lwp_conn_flush(app.conn);
        lwp_conn_free(app.conn);
        app.conn = NULL;
    }
    app.initialized = false;
}

void ui_quit(int code)
{
    if (!app.quitting)
        app.exit_code = code;
    app.quitting = true;
}

void ui_set_quit_on_last_window(bool on) { app.quit_on_last = on; }
lwp_conn *ui_connection(void) { return app.conn; }
uint32_t ui_scale_x1000(void) { return app.scale_x1000; }

int ui_iterate(int timeout_ms)
{
    if (app.quitting)
        return -1;
    apply_pending();
    if (app.quitting)
        return -1;
    app.in_render = true;
    uint32_t next = lv_timer_handler();
    app.in_render = false;
    apply_pending();
    if (app.quitting)
        return -1;
    int wait = (int)(next < (uint32_t)timeout_ms ? next : (uint32_t)timeout_ms);
    process_messages(true, wait < 1 ? 1 : wait);
    return app.quitting ? -1 : 0;
}

int ui_run(void)
{
    while (ui_iterate(33) == 0)
        ;
    int code = app.exit_code;
    ui_shutdown();
    return code;
}
