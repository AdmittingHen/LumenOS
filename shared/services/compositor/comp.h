/* SPDX-License-Identifier: MIT
 * lumen-compositor — shared state and internal interfaces (docs/compositor.md).
 *
 * The scene is LVGL: one lv_display per output rendering straight into the PAL framebuffer. Each window
 * is a frame object (decoration) holding an lv_image whose draw buffer is our copy of the client's
 * latest commit. Input is routed by the compositor itself; only the compositor's own widgets (decoration
 * buttons, the window menu) receive input through an LVGL pointer device.
 */
#ifndef LUMEN_COMP_H
#define LUMEN_COMP_H
#include <lumen/lwp.h>
#include <lumen/pal.h>
#include "lvgl.h"
#include <lumen/theme.h>
#include "lvgl.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#include <poll.h>
#include <stdbool.h>
#include <stdint.h>

/* Decoration metrics (docs/design-system.md). */
#define TITLE_H         LD_TITLEBAR_H
#define GRAB_OUT        6     /* resize zone outside the frame */
#define GRAB_IN         3     /* resize zone inside the frame */
#define FRAME_RADIUS    LD_RADIUS_WINDOW
#define MIN_W           160
#define MIN_H           80
#define SNAP_EDGE       3     /* pointer within this many px of an output edge snaps while dragging */
#define DRAG_THRESHOLD  4
#define DOUBLE_CLICK_MS 400
#define PING_INTERVAL_MS 5000
#define NDESKTOPS_DEFAULT 4
#define MAX_PENDING_CFG 8

#define CLIENT_MAX_WINDOWS 64
#define CLIENT_MAX_BUFFERS 128
#define CLIENT_MAX_BUFFER_BYTES (512ull * 1024 * 1024)

typedef struct comp_output comp_output;
typedef struct comp_client comp_client;
typedef struct comp_window comp_window;

struct comp_output {
    pal_output info;
    lv_display_t *disp;
    lv_obj_t *screen, *win_layer, *above_layer, *snap_preview, *cursor;
    lv_indev_t *indev;
    uint32_t *fb;
    uint32_t stride;
    pal_rect damage[64];
    int ndamage;
    bool damage_full;
};

typedef struct comp_buffer {
    struct comp_buffer *next;
    uint32_t id, w, h, stride;
    uint8_t *map;
    size_t size;
} comp_buffer;

struct comp_client {
    struct comp_client *next;
    lwp_conn *conn;
    uint32_t uid, pid;
    char app_id[128];
    bool hello, dead;
    comp_buffer *buffers;
    int nbuffers, nwindows;
    uint64_t buffer_bytes;
    uint32_t ping_serial;
    uint64_t ping_sent_ms;
    bool ping_outstanding, unresponsive;
};

enum tile_mode {
    TILE_NONE = 0, TILE_LEFT, TILE_RIGHT, TILE_TOP, TILE_BOTTOM,
    TILE_TOP_LEFT, TILE_TOP_RIGHT, TILE_BOTTOM_LEFT, TILE_BOTTOM_RIGHT, TILE_MAXIMIZED,
};

typedef struct pending_cfg {
    uint32_t serial, w, h;
    int32_t x, y;
} pending_cfg;

struct comp_window {
    struct comp_window *next;        /* all windows (creation order) */
    uint32_t gid;                    /* compositor-wide id (tests, shell) */
    comp_client *client;
    uint32_t cid;                    /* the client's id for it */
    char title[256];
    uint32_t role;
    comp_window *parent;
    comp_output *output;
    /* displayed geometry of the content area (global coordinates, size of the content we show) */
    int32_t x, y;
    uint32_t w, h;
    uint32_t min_w, min_h, max_w, max_h;
    /* the latest configure we sent (size/position the window is heading to) */
    int32_t want_x, want_y;
    uint32_t want_w, want_h, states;
    pending_cfg pend[MAX_PENDING_CFG];
    int npend;
    /* latest acknowledged configure: applied when the first commit at that size arrives */
    bool has_ack;
    int32_t ack_x, ack_y;
    uint32_t ack_w, ack_h;
    bool cfg_dirty;                  /* a configure is waiting for the previous one to be acked */
    /* restore geometry for maximize/tile */
    int32_t rx, ry;
    uint32_t rw, rh;
    bool has_restore;
    int tile;
    int desktop;                     /* -1 = all desktops */
    bool keep_above, minimized, mapped, fullscreen, attention;
    uint32_t cursor_shape;
    uint64_t mru;                    /* focus order */
    /* scene */
    lv_obj_t *frame, *titlebar, *wick, *title_label, *btn_min, *btn_max, *btn_close, *content;
    lv_draw_buf_t *surface;
};

enum grab_kind { GRAB_NONE = 0, GRAB_CLIENT, GRAB_MOVE, GRAB_RESIZE, GRAB_LVGL, GRAB_PENDING_MOVE };
enum zone { ZONE_NONE = 0, ZONE_CONTENT, ZONE_TITLE, ZONE_WIDGET, ZONE_BORDER, ZONE_MENU };

typedef struct comp_state {
    comp_output outputs[PAL_MAX_OUTPUTS];
    int noutputs;
    comp_client *clients;
    comp_window *windows;
    comp_window **stack;             /* bottom -> top */
    int nstack, stack_cap;
    comp_window *focused;
    comp_window *hovered;            /* window receiving pointer motion (content) */
    uint32_t next_gid, next_serial;
    uint64_t mru_counter;
    int desktop, ndesktops;
    /* pointer */
    int32_t px, py;
    uint32_t buttons;                /* bitmask: 1 left, 2 right, 4 middle */
    int grab;
    comp_window *grab_win;
    uint32_t grab_edges, grab_button;
    int32_t grab_px, grab_py, grab_wx, grab_wy;
    uint32_t grab_ww, grab_wh;
    int snap_tile;                   /* tile mode previewed while moving */
    bool lvgl_pressed;
    uint32_t last_click_ms;
    comp_window *last_click_win;
    uint32_t cursor_shape;
    /* keyboard */
    uint32_t mods, locks;
    uint8_t consumed[256];           /* keycodes whose press was a compositor shortcut */
    bool alt_tab_active;
    int alt_tab_index;
    /* window menu */
    lv_obj_t *menu;
    uint32_t menu_gid;
    /* sockets */
    int listen_fd;
    char socket_path[256];
    uint32_t session_uid;
    bool quit;
    bool verbose;
} comp_state;

extern comp_state C;

/* main.c */
uint32_t comp_now_ms(void);
void comp_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void comp_handle_pal_event(const pal_event *ev);

/* output.c */
int outputs_init(void);
comp_output *output_at(int32_t gx, int32_t gy);
comp_output *output_primary(void);
lv_area_t output_work_area(const comp_output *o);   /* global coordinates */

/* client.c */
void clients_accept(int listen_fd);
void client_read(comp_client *c);
void client_kill(comp_client *c, const char *why);
void clients_reap(void);
void clients_ping(void);
void client_send(comp_client *c, lwp_msg *m);     /* frees m */

/* window.c */
comp_window *window_create(comp_client *c, const lwp_msg *m);
void window_destroy(comp_window *w);
comp_window *window_by_gid(uint32_t gid);
comp_window *window_by_cid(comp_client *c, uint32_t cid);
void window_set_title(comp_window *w, const char *title);
void window_commit(comp_window *w, comp_buffer *b, const lwp_rect *rects, uint32_t nrects);
void window_ack(comp_window *w, uint32_t serial);
void window_configure(comp_window *w, int32_t x, int32_t y, uint32_t width, uint32_t height);
void window_send_states(comp_window *w);
void window_update_decoration(comp_window *w);
void comp_theme_changed(void *unused);  /* restyle chrome after lumen_theme_set */
void output_style(comp_output *o);
void window_move_to(comp_window *w, int32_t x, int32_t y);
void window_place_frame(comp_window *w);
bool window_visible(const comp_window *w);
bool window_settled(const comp_window *w);   /* no configure in flight, content at the acked size */
void window_apply_visibility(comp_window *w);
void window_set_output(comp_window *w, comp_output *o);

/* wm.c */
void wm_focus(comp_window *w);
void wm_focus_next_available(void);
void wm_raise(comp_window *w);
void wm_lower(comp_window *w);
void wm_stack_add(comp_window *w);
void wm_stack_remove(comp_window *w);
void wm_place_new(comp_window *w, uint32_t width, uint32_t height);
void wm_maximize(comp_window *w, bool on);
void wm_tile(comp_window *w, int mode);
void wm_restore(comp_window *w);
void wm_minimize(comp_window *w);
void wm_unminimize(comp_window *w);
void wm_close(comp_window *w);
void wm_set_fullscreen(comp_window *w, bool on);
void wm_set_keep_above(comp_window *w, bool on);
void wm_switch_desktop(int d);
void wm_send_to_desktop(comp_window *w, int d);
lv_area_t wm_tile_rect(comp_output *o, int mode);
bool wm_shortcut(uint32_t keysym, uint32_t mods, bool pressed);
void wm_alt_tab_step(int dir);
void wm_alt_tab_finish(void);
void wm_window_gone(comp_window *w);

/* input.c */
void input_pointer_motion(int32_t gx, int32_t gy);
void input_pointer_button(uint32_t button, bool pressed);
void input_pointer_axis(int32_t dx, int32_t dy, uint32_t source);
void input_key(uint32_t keycode, bool pressed, bool repeat);
int hit_test(int32_t gx, int32_t gy, comp_window **win, uint32_t *edges);
void input_refresh_hover(void);
void input_window_gone(comp_window *w);

/* menu.c */
void menu_open(comp_window *w, int32_t gx, int32_t gy);
void menu_close(void);
bool menu_contains(int32_t gx, int32_t gy);

/* cursor.c */
void cursor_init(void);
void cursor_set_shape(uint32_t shape);
void cursor_move(int32_t gx, int32_t gy);

/* control.c */
int control_open(const char *path);
void control_poll_fds(struct pollfd *pfds, int *n, int max);
void control_handle(struct pollfd *pfds, int n);
#endif
